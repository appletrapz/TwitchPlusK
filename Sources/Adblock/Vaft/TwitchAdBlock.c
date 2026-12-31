#include <objc/objc.h>
#include <objc/runtime.h>
#include <objc/message.h>

#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <math.h>

#include "TASDiagnostics.h"

extern BOOL TPKAdblockEnabledFast(void);
extern BOOL TPKAdblockUserIsAdExempt(id queryString);

typedef unsigned long NSUInteger;
typedef long NSInteger;
#define TAS_INTERNAL_HEADER "X-TAS-Internal"
#define TAS_SCHEME "tashttps"
#define TAS_CLIENT_ID "kimne78kx3ncx6brgo4mv6wki5h1ko"
#define TAS_TOKEN_HASH "ed230aa1e33e07eebb8928504583da78a5173989fadfb1ac94be06a04f3cdbe9"
#define TAS_PLAYER_TYPE_COUNT 7
#define TAS_MAX_AD_SEGMENTS 256
#define TAS_MAX_STREAMS 8
#define TAS_MAX_VARIANT_ROUTES 256
#define TAS_STREAM_TTL 1800
#define TAS_MANIFEST_CAPACITY 262144
#define TAS_URL_CAPACITY 8192

extern id objc_getAssociatedObject(id object, const void *key);
extern int objc_sync_enter(id object);
extern int objc_sync_exit(id object);
extern id objc_retain(id object);
extern id objc_autorelease(id object);
extern void objc_release(id object);
extern void objc_setAssociatedObject(id object, const void *key, id value, uintptr_t policy);
extern uint32_t arc4random_uniform(uint32_t upper_bound);

static id msg0(id object, const char *selector) {
    return ((id (*)(id, SEL))objc_msgSend)(object, sel_registerName(selector));
}

static id msg1(id object, const char *selector, id a) {
    return ((id (*)(id, SEL, id))objc_msgSend)(object, sel_registerName(selector), a);
}

static id msg2(id object, const char *selector, id a, id b) {
    return ((id (*)(id, SEL, id, id))objc_msgSend)(object, sel_registerName(selector), a, b);
}

static void vmsg1(id object, const char *selector, id a) {
    ((void (*)(id, SEL, id))objc_msgSend)(object, sel_registerName(selector), a);
}

static void vmsg2(id object, const char *selector, id a, id b) {
    ((void (*)(id, SEL, id, id))objc_msgSend)(object, sel_registerName(selector), a, b);
}

static void vmsg3(id object, const char *selector, id a, id b, NSInteger c) {
    ((void (*)(id, SEL, id, id, NSInteger))objc_msgSend)(object, sel_registerName(selector), a, b, c);
}

static BOOL bmsg1(id object, const char *selector, id a) {
    return ((BOOL (*)(id, SEL, id))objc_msgSend)(object, sel_registerName(selector), a);
}

static NSInteger imsg0(id object, const char *selector) {
    return ((NSInteger (*)(id, SEL))objc_msgSend)(object, sel_registerName(selector));
}

static id nsstr(const char *value) {
    if (!value) return nil;
    return msg1((id)objc_getClass("NSString"), "stringWithUTF8String:", (id)value);
}

static const char *utf8(id value) {
    if (!value) return NULL;
    return ((const char *(*)(id, SEL))objc_msgSend)(value, sel_registerName("UTF8String"));
}

static id nsurl(const char *value) {
    return msg1((id)objc_getClass("NSURL"), "URLWithString:", nsstr(value));
}

static id data_from_bytes(const void *bytes, size_t length) {
    return ((id (*)(id, SEL, const void *, NSUInteger))objc_msgSend)(
        (id)objc_getClass("NSData"), sel_registerName("dataWithBytes:length:"), bytes, (NSUInteger)length);
}

static const uint8_t *data_bytes(id data) {
    return ((const uint8_t *(*)(id, SEL))objc_msgSend)(data, sel_registerName("bytes"));
}

static size_t data_length(id data) {
    return (size_t)((NSUInteger (*)(id, SEL))objc_msgSend)(data, sel_registerName("length"));
}

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_backup_device_id[33];
// Candidate order and platform pairs from the maintained MIT VAFT v230.
// The old Android autoplay fallback is deliberately excluded: upstream
// reports that its rendition switches can strand the player buffering.
static const char *g_player_types[TAS_PLAYER_TYPE_COUNT] = {
    "site", "site-IOS", "channel_home_live", "dashboard", "popout", "mobile_web", "embed"
};
static const char *g_token_player_types[TAS_PLAYER_TYPE_COUNT] = {
    "site", "site", "channel_home_live", "dashboard", "popout", "mobile_web", "embed"
};
static const char *g_token_platforms[TAS_PLAYER_TYPE_COUNT] = {
    "web", "ios", "web", "web", "web", "web", "web"
};

typedef struct {
    bool active;
    bool ad_exempt;
    uint64_t generation;
    time_t last_seen;
    char channel[512];
    char *master_url;
    char *master_manifest;
    char *backup_variant_url;
    char *backup_playlist;
    double backup_playlist_at;
    uint64_t backup_job_ticket;
    char backup_job_route[TAS_URL_CAPACITY];
    char backup_route_url[TAS_URL_CAPACITY];
    size_t preferred_player_plus_one;
    char backup_player_type[64];
    time_t backup_created;
    char *backup_masters[TAS_PLAYER_TYPE_COUNT];
    char *backup_master_urls[TAS_PLAYER_TYPE_COUNT];
} TASStreamContext;

typedef struct TASContinuity TASContinuity;
static void continuity_free(TASContinuity *state);

typedef struct {
    char url[TAS_URL_CAPACITY];
    size_t stream_index;
    uint64_t generation;
    time_t last_seen;
    double next_backup_search;
    TASContinuity *continuity[2];
} TASVariantRoute;

typedef struct {
    size_t index;
    uint64_t generation;
    bool valid;
} TASStreamRef;

typedef struct {
    TASStreamRef ref;
    bool ad_exempt;
    char channel[512];
    char master_url[TAS_URL_CAPACITY];
    char backup_variant_url[TAS_URL_CAPACITY];
    time_t backup_created;
    char *master_manifest;
} TASStreamSnapshot;

static TASStreamContext g_streams[TAS_MAX_STREAMS];
static TASVariantRoute g_variant_routes[TAS_MAX_VARIANT_ROUTES];
static uint64_t g_next_stream_generation = 1;
static uint64_t g_next_backup_ticket = 1;

typedef struct {
    char url[4096];
    time_t created;
    TASStreamRef owner;
} TASAdSegment;

static TASAdSegment g_ad_segments[TAS_MAX_AD_SEGMENTS];
static size_t g_next_ad_segment;
static pthread_mutex_t g_ad_segment_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_long g_ad_segment_last_seen;

static char g_association_key;
static char g_protocol_task_key, g_protocol_stopped_key, g_protocol_completed_key;
static char g_loader_task_key, g_loader_cancelled_key, g_loader_finished_key, g_loader_processing_key;
static id g_protocol_session;
static IMP g_original_asset_init;
static IMP g_original_default_configuration;
static IMP g_original_ephemeral_configuration;
static IMP g_original_session_with_configuration;
static IMP g_original_session_with_configuration_delegate_queue;
static IMP g_original_data_task_request;
static IMP g_original_data_task_request_completion;
static Class g_protocol_class;
static Class g_loader_class;

static char *absolute_url(const char *base, const char *relative);
static void channel_from_master_url(const char *url, char *output, size_t capacity);
static TASStreamRef stream_for_variant_locked(const char *url);
static char *process_manifest(const char *url, const char *playlist, bool custom_scheme, id owner, const void *cancel_key);
static id protocol_session(void);
static id backup_session(void);
static id manifest_worker_queue(void);

static void copy_string(char *destination, size_t capacity, const char *source) {
    if (!destination || capacity == 0) return;
    if (!source) source = "";
    snprintf(destination, capacity, "%s", source);
}

static bool starts_with(const char *value, const char *prefix) {
    return value && prefix && strncmp(value, prefix, strlen(prefix)) == 0;
}

static bool contains(const char *value, const char *needle) {
    return value && needle && strstr(value, needle) != NULL;
}

static void replace_owned_string(char **destination, const char *source) {
    char *replacement = source ? strdup(source) : NULL;
    if (source && !replacement) return;
    free(*destination);
    *destination = replacement;
}

static bool stream_ref_matches_locked(TASStreamRef ref) {
    return ref.valid && ref.index < TAS_MAX_STREAMS &&
           g_streams[ref.index].active &&
           g_streams[ref.index].generation == ref.generation;
}

static void clear_routes_for_stream_locked(size_t stream_index) {
    for (size_t i = 0; i < TAS_MAX_VARIANT_ROUTES; i++) {
        if (g_variant_routes[i].url[0] && g_variant_routes[i].stream_index == stream_index) {
            continuity_free(g_variant_routes[i].continuity[0]);
            continuity_free(g_variant_routes[i].continuity[1]);
            memset(&g_variant_routes[i], 0, sizeof(g_variant_routes[i]));
        }
    }
}

static void clear_active_backup_locked(TASStreamContext *stream) {
    free(stream->backup_variant_url);
    stream->backup_variant_url = NULL;
    free(stream->backup_playlist);
    stream->backup_playlist = NULL;
    stream->backup_playlist_at = 0;
    stream->backup_route_url[0] = '\0';
    stream->backup_player_type[0] = '\0';
    stream->backup_created = 0;
}

static void clear_stream_context_locked(size_t stream_index) {
    TASStreamContext *stream = &g_streams[stream_index];
    // Retire synthetic segments belonging to this stream generation too.
    // Lock order: stream state first, segment cache second.
    pthread_mutex_lock(&g_ad_segment_lock);
    for (size_t i = 0; i < TAS_MAX_AD_SEGMENTS; i++) {
        TASAdSegment *segment = &g_ad_segments[i];
        if (segment->owner.valid && segment->owner.index == stream_index &&
            segment->owner.generation == stream->generation)
            memset(segment, 0, sizeof(*segment));
    }
    pthread_mutex_unlock(&g_ad_segment_lock);
    clear_routes_for_stream_locked(stream_index);
    free(stream->master_url);
    free(stream->master_manifest);
    free(stream->backup_variant_url);
    free(stream->backup_playlist);
    for (size_t i = 0; i < TAS_PLAYER_TYPE_COUNT; i++) {
        free(stream->backup_masters[i]);
        free(stream->backup_master_urls[i]);
    }
    memset(stream, 0, sizeof(*stream));
}

static void prune_streams_locked(time_t now) {
    for (size_t i = 0; i < TAS_MAX_STREAMS; i++) {
        if (g_streams[i].active && now - g_streams[i].last_seen > TAS_STREAM_TTL) {
            clear_stream_context_locked(i);
        }
    }
}

static TASStreamRef update_stream_master_locked(const char *channel, const char *url,
                                                const char *playlist, bool ad_exempt) {
    time_t now = time(NULL);
    prune_streams_locked(now);

    size_t stream_index = TAS_MAX_STREAMS;
    for (size_t i = 0; i < TAS_MAX_STREAMS; i++) {
        if (g_streams[i].active && strcmp(g_streams[i].channel, channel) == 0) {
            stream_index = i;
            break;
        }
    }
    if (stream_index == TAS_MAX_STREAMS) {
        for (size_t i = 0; i < TAS_MAX_STREAMS; i++) {
            if (!g_streams[i].active) {
                stream_index = i;
                break;
            }
        }
    }
    if (stream_index == TAS_MAX_STREAMS) {
        stream_index = 0;
        for (size_t i = 1; i < TAS_MAX_STREAMS; i++) {
            if (g_streams[i].last_seen < g_streams[stream_index].last_seen) stream_index = i;
        }
        clear_stream_context_locked(stream_index);
    }

    TASStreamContext *stream = &g_streams[stream_index];
    // Entitlement changed: discard previous routes, backups and continuity.
    if (stream->active && stream->ad_exempt != ad_exempt)
        clear_stream_context_locked(stream_index);
    if (!stream->active) {
        stream->active = true;
        stream->ad_exempt = ad_exempt;
        stream->generation = g_next_stream_generation++;
        if (!g_next_stream_generation) g_next_stream_generation = 1;
        copy_string(stream->channel, sizeof(stream->channel), channel);
    }
    replace_owned_string(&stream->master_url, url);
    replace_owned_string(&stream->master_manifest, playlist);
    stream->last_seen = now;

    TASStreamRef ref = {stream_index, stream->generation, true};
    return ref;
}

static void clear_active_backup(TASStreamRef ref, const char *route_url) {
    pthread_mutex_lock(&g_lock);
    if (stream_ref_matches_locked(ref)) {
        TASStreamContext *stream = &g_streams[ref.index];
        if (!strcmp(stream->backup_route_url, route_url)) clear_active_backup_locked(stream);
        if (!strcmp(stream->backup_job_route, route_url)) {
            stream->backup_job_ticket = 0;
            stream->backup_job_route[0] = '\0';
        }
    }
    pthread_mutex_unlock(&g_lock);
}

static bool is_twitch_hls_url(const char *url) {
    return url && contains(url, ".m3u8") &&
           (contains(url, "ttvnw.net") || contains(url, "twitch.tv"));
}

// The same token predicate is used by Proxy, Proxy + Local and Local VAFT.
static bool master_ad_exempt(const char *url) {
    if (!is_twitch_hls_url(url) || !contains(url, "/channel/hls/")) return false;
    return TPKAdblockUserIsAdExempt(msg0(nsurl(url), "query")) != NO;
}

// A native AVAsset can bypass interception entirely. Invalidate any older
// non-exempt VAFT state for that channel before handing the URL to the player.
static void forget_channel_for_exempt_master(const char *url) {
    char channel[512];
    channel_from_master_url(url, channel, sizeof(channel));
    if (!channel[0]) return;
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < TAS_MAX_STREAMS; i++) {
        if (g_streams[i].active && !g_streams[i].ad_exempt &&
            strcmp(g_streams[i].channel, channel) == 0)
            clear_stream_context_locked(i);
    }
    pthread_mutex_unlock(&g_lock);
}

static bool variant_needs_vaft(const char *url) {
    pthread_mutex_lock(&g_lock);
    TASStreamRef ref = stream_for_variant_locked(url);
    bool needed = stream_ref_matches_locked(ref) && !g_streams[ref.index].ad_exempt;
    pthread_mutex_unlock(&g_lock);
    return needed;
}

static bool is_cached_ad_segment(const char *url) {
    if (!url || !*url) return false;
    bool found = false;
    time_t now = time(NULL);
    time_t newest = (time_t)atomic_load_explicit(&g_ad_segment_last_seen, memory_order_acquire);
    // Ordinary requests must not contend with playlist/stream state when the cache is idle.
    if (!newest || now - newest > 120) return false;
    pthread_mutex_lock(&g_ad_segment_lock);
    for (size_t i = 0; i < TAS_MAX_AD_SEGMENTS; i++) {
        if (g_ad_segments[i].created && now - g_ad_segments[i].created > 120) {
            g_ad_segments[i].url[0] = '\0';
            g_ad_segments[i].created = 0;
        }
        if (g_ad_segments[i].url[0] && strcmp(g_ad_segments[i].url, url) == 0) {
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&g_ad_segment_lock);
    return found;
}

static void remember_ad_segment(const char *base_url, const char *segment_url, TASStreamRef owner) {
    if (!segment_url || !segment_url[0]) return;
    char cleaned[4096];
    copy_string(cleaned, sizeof(cleaned), segment_url);
    size_t cleaned_length = strlen(cleaned);
    while (cleaned_length && (cleaned[cleaned_length - 1] == '\r' || cleaned[cleaned_length - 1] == '\n')) {
        cleaned[--cleaned_length] = '\0';
    }
    char *absolute = absolute_url(base_url, cleaned);
    if (!absolute || strlen(absolute) >= sizeof(g_ad_segments[0].url)) {
        free(absolute);
        return;
    }
    pthread_mutex_lock(&g_lock);
    if (!stream_ref_matches_locked(owner) || g_streams[owner.index].ad_exempt) {
        pthread_mutex_unlock(&g_lock);
        free(absolute);
        return;
    }
    pthread_mutex_lock(&g_ad_segment_lock);
    size_t index = g_next_ad_segment++ % TAS_MAX_AD_SEGMENTS;
    copy_string(g_ad_segments[index].url, sizeof(g_ad_segments[index].url), absolute);
    g_ad_segments[index].created = time(NULL);
    g_ad_segments[index].owner = owner;
    atomic_store_explicit(&g_ad_segment_last_seen, (long)g_ad_segments[index].created, memory_order_release);
    pthread_mutex_unlock(&g_ad_segment_lock);
    pthread_mutex_unlock(&g_lock);
    free(absolute);
}

static char *copy_data_text(id data) {
    if (!data) return NULL;
    size_t length = data_length(data);
    char *result = calloc(length + 1, 1);
    if (!result) return NULL;
    memcpy(result, data_bytes(data), length);
    return result;
}

static char *remove_query_parameter(const char *url, const char *name) {
    const char *question = strchr(url, '?');
    if (!question) return strdup(url);
    size_t base_length = (size_t)(question - url);
    char *result = calloc(strlen(url) + 1, 1);
    memcpy(result, url, base_length);
    char *query = strdup(question + 1);
    char *save = NULL;
    bool first = true;
    size_t name_length = strlen(name);
    for (char *item = strtok_r(query, "&", &save); item; item = strtok_r(NULL, "&", &save)) {
        if (strncmp(item, name, name_length) == 0 && item[name_length] == '=') continue;
        strcat(result, first ? "?" : "&");
        strcat(result, item);
        first = false;
    }
    free(query);
    return result;
}

static id make_internal_request(const char *url, const char *method) {
    id request = msg1((id)objc_getClass("NSMutableURLRequest"), "requestWithURL:", nsurl(url));
    vmsg1(request, "setHTTPMethod:", nsstr(method));
    vmsg2(request, "setValue:forHTTPHeaderField:", nsstr("1"), nsstr(TAS_INTERNAL_HEADER));
    return request;
}

typedef struct {
    id owner;
    const void *cancel_key;
    double deadline;
    TASStreamRef backup_ref;
    uint64_t backup_ticket;
} TASFetchContext;

static _Thread_local TASFetchContext *g_fetch_context;

static double monotonic_seconds(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

static bool fetch_cancelled(void) {
    TASFetchContext *context = g_fetch_context;
    if (!TPKAdblockEnabledFast()) return true;
    if (context && context->owner && context->cancel_key &&
        objc_getAssociatedObject(context->owner, context->cancel_key)) return true;
    if (context && context->backup_ticket) {
        pthread_mutex_lock(&g_lock);
        bool valid = stream_ref_matches_locked(context->backup_ref) &&
            !g_streams[context->backup_ref.index].ad_exempt &&
            g_streams[context->backup_ref.index].backup_job_ticket == context->backup_ticket;
        pthread_mutex_unlock(&g_lock);
        return !valid;
    }
    return false;
}

static bool fetch_budget_available(void) {
    return !fetch_cancelled() &&
           (!g_fetch_context || monotonic_seconds() < g_fetch_context->deadline);
}

typedef struct {
    atomic_uint references;
    dispatch_semaphore_t finished;
    id data, response, error;
} TASFetchResult;

static void release_fetch_result(TASFetchResult *result) {
    if (atomic_fetch_sub_explicit(&result->references, 1, memory_order_acq_rel) != 1) return;
    objc_release(result->data);
    objc_release(result->response);
    objc_release(result->error);
    dispatch_release(result->finished);
    free(result);
}

// The callers run on the bounded manifest worker queue, never the UI or the
// URLSession delegate queue. Keep the existing ordered selection logic but
// make every network wait cancellable and subject to a total deadline.
static id fetch_on_worker(id request, id *response, id *error) {
    if (response) *response = nil;
    if (error) *error = nil;
    if (!request || !fetch_budget_available()) return nil;
    double deadline = monotonic_seconds() + 4.0;
    if (g_fetch_context && g_fetch_context->deadline < deadline)
        deadline = g_fetch_context->deadline;
    TASFetchResult *result = calloc(1, sizeof(*result));
    if (!result) return nil;
    atomic_init(&result->references, 2);
    result->finished = dispatch_semaphore_create(0);
    id task = objc_retain(((id (*)(id, SEL, id, id))objc_msgSend)(backup_session(),
        sel_registerName("dataTaskWithRequest:completionHandler:"), request,
        (id)^(id data, id reply, id failure) {
            result->data = objc_retain(data);
            result->response = objc_retain(reply);
            result->error = objc_retain(failure);
            dispatch_semaphore_signal(result->finished);
            release_fetch_result(result);
        }));
    if (!task) {
        release_fetch_result(result);
        release_fetch_result(result);
        return nil;
    }
    msg0(task, "resume");
    bool done = false;
    while (!fetch_cancelled() && monotonic_seconds() < deadline) {
        if (dispatch_semaphore_wait(result->finished,
                dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC)) == 0) {
            done = true;
            break;
        }
    }
    id data = nil;
    if (done && !fetch_cancelled()) {
        data = objc_autorelease(objc_retain(result->data));
        if (response) *response = objc_autorelease(objc_retain(result->response));
        if (error) *error = objc_autorelease(objc_retain(result->error));
    } else {
        msg0(task, "cancel");
        if (error) *error = ((id (*)(id, SEL, id, NSInteger, id))objc_msgSend)(
            (id)objc_getClass("NSError"), sel_registerName("errorWithDomain:code:userInfo:"),
            nsstr("NSURLErrorDomain"), fetch_cancelled() ? -999 : -1001, nil);
    }
    objc_release(task);
    release_fetch_result(result);
    return data;
}

static id blank_video_data(void) {
    static const char encoded[] =
        "AAAAKGZ0eXBtcDQyAAAAAWlzb21tcDQyZGFzaGF2YzFpc282aGxzZgAABEltb292AAAAbG12aGQAAAAAAAAAAAAAAAAAAYagAAAAAAABAAABAAAAAAAAAAAAAAAAAQAAAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAADAAABqHRyYWsAAABcdGtoZAAAAAMAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAAAAAAAAAEAAAAAAQAAAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAURtZGlhAAAAIG1kaGQAAAAAAAAAAAAAAAAAALuAAAAAAFXEAAAAAAAtaGRscgAAAAAAAAAAc291bgAAAAAAAAAAAAAAAFNvdW5kSGFuZGxlcgAAAADvbWluZgAAABBzbWhkAAAAAAAAAAAAAAAkZGluZgAAABxkcmVmAAAAAAAAAAEAAAAMdXJsIAAAAAEAAACzc3RibAAAAGdzdHNkAAAAAAAAAAEAAABXbXA0YQAAAAAAAAABAAAAAAAAAAAAAgAQAAAAALuAAAAAAAAzZXNkcwAAAAADgICAIgABAASAgIAUQBUAAAAAAAAAAAAAAAWAgIACEZAGgICAAQIAAAAQc3R0cwAAAAAAAAAAAAAAEHN0c2MAAAAAAAAAAAAAABRzdHN6AAAAAAAAAAAAAAAAAAAAEHN0Y28AAAAAAAAAAAAAAeV0cmFrAAAAXHRraGQAAAADAAAAAAAAAAAAAAACAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAABAAAAAAoAAAAFoAAAAAAGBbWRpYQAAACBtZGhkAAAAAAAAAAAAAAAAAA9CQAAAAABVxAAAAAAALWhkbHIAAAAAAAAAAHZpZGUAAAAAAAAAAAAAAABWaWRlb0hhbmRsZXIAAAABLG1pbmYAAAAUdm1oZAAAAAEAAAAAAAAAAAAAACRkaW5mAAAAHGRyZWYAAAAAAAAAAQAAAAx1cmwgAAAAAQAAAOxzdGJsAAAAoHN0c2QAAAAAAAAAAQAAAJBhdmMxAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAAAAoABaABIAAAASAAAAAAAAAABAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAGP//AAAAOmF2Y0MBTUAe/+EAI2dNQB6WUoFAX/LgLUBAQFAAAD6AAA6mDgAAHoQAA9CW7y4KAQAEaOuPIAAAABBzdHRzAAAAAAAAAAAAAAAQc3RzYwAAAAAAAAAAAAAAFHN0c3oAAAAAAAAAAAAAAAAAAAAQc3RjbwAAAAAAAAAAAAAASG12ZXgAAAAgdHJleAAAAAAAAAABAAAAAQAAAC4AAAAAAoAAAAAAACB0cmV4AAAAAAAAAAIAAAABAACCNQAAAAACQAAA";
    static id data;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        data = ((id (*)(id, SEL, id, NSUInteger))objc_msgSend)(
            msg0((id)objc_getClass("NSData"), "alloc"),
            sel_registerName("initWithBase64EncodedString:options:"),
            nsstr(encoded), 0);
    });
    return data;
}

static id http_response(const char *url, NSInteger status, const char *mime, size_t length, id original) {
    id original_headers = original ? msg0(original, "allHeaderFields") : nil;
    id headers = original_headers ? msg0(original_headers, "mutableCopy") :
                                   msg0((id)objc_getClass("NSMutableDictionary"), "dictionary");
    char length_string[64];
    snprintf(length_string, sizeof(length_string), "%zu", length);
    vmsg2(headers, "setObject:forKey:", nsstr(length_string), nsstr("Content-Length"));
    vmsg2(headers, "setObject:forKey:", nsstr(mime), nsstr("Content-Type"));
    id response = msg0((id)objc_getClass("NSHTTPURLResponse"), "alloc");
    response = ((id (*)(id, SEL, id, NSInteger, id, id))objc_msgSend)(
        response, sel_registerName("initWithURL:statusCode:HTTPVersion:headerFields:"),
        nsurl(url), status, nsstr("HTTP/1.1"), headers);
    if (original_headers) objc_release(headers);
    return response;
}

// Sérialiser les callbacks et l'annulation sur le même verrou récursif.
static void protocol_deliver(id self, id data, id response, id error) {
    objc_sync_enter(self);
    if (!objc_getAssociatedObject(self, &g_protocol_stopped_key)) {
        id client = msg0(self, "client");
        if (error || !response) {
            if (!error) error = ((id (*)(id, SEL, id, NSInteger, id))objc_msgSend)(
                (id)objc_getClass("NSError"), sel_registerName("errorWithDomain:code:userInfo:"),
                nsstr("NSURLErrorDomain"), -1, nil);
            vmsg2(client, "URLProtocol:didFailWithError:", self, error);
        } else {
            vmsg3(client, "URLProtocol:didReceiveResponse:cacheStoragePolicy:", self, response, 0);
            if (data && !objc_getAssociatedObject(self, &g_protocol_stopped_key))
                vmsg2(client, "URLProtocol:didLoadData:", self, data);
            if (!objc_getAssociatedObject(self, &g_protocol_stopped_key))
                vmsg1(client, "URLProtocolDidFinishLoading:", self);
        }
    }
    objc_setAssociatedObject(self, &g_protocol_task_key, nil, 1);
    objc_sync_exit(self);
}

static void protocol_complete(id self, id data, id response, id error) {
    id original = msg0(self, "request");
    const char *original_url = utf8(msg0(msg0(original, "URL"), "absoluteString"));
    objc_sync_enter(self);
    bool stopped = objc_getAssociatedObject(self, &g_protocol_stopped_key) != nil;
    objc_setAssociatedObject(self, &g_protocol_completed_key, nsstr("completed"), 1);
    objc_sync_exit(self);
    if (stopped) {
        if (original_url && is_twitch_hls_url(original_url)) {
            char detail[96];
            snprintf(detail, sizeof(detail), "route=%016llx delivery=cancelled",
                     (unsigned long long)tas_playback_url_id(original_url));
            tas_diag_log("HLS_CANCELLED", detail);
        }
        return;
    }

    id output_data = data, output_response = response, rewritten_response = nil;
    if (original_url && is_twitch_hls_url(original_url)) {
        char detail[256];
        snprintf(detail, sizeof(detail), "transport=NSURLProtocol status=%ld bytes=%zu error=%s",
                 response ? (long)imsg0(response, "statusCode") : 0L,
                 data ? data_length(data) : 0, error ? "yes" : "no");
        tas_diag_log_url("HLS_RESPONSE", original_url, detail);
        if (error || !data || !response || imsg0(response, "statusCode") < 200 ||
            imsg0(response, "statusCode") >= 300) tas_diag_metric(TAS_DIAG_HLS_FAILURE, 1);
    }
    if (TPKAdblockEnabledFast() && !error && data && response && original_url &&
        imsg0(response, "statusCode") >= 200 && imsg0(response, "statusCode") < 300 &&
        imsg0(response, "statusCode") != 206 && is_twitch_hls_url(original_url)) {
        char *text = copy_data_text(data);
        if (text && starts_with(text, "#EXTM3U")) {
            char *processed = process_manifest(original_url, text, false, self, &g_protocol_stopped_key);
            if (processed && strcmp(processed, text) != 0) {
                output_data = data_from_bytes(processed, strlen(processed));
                rewritten_response = http_response(original_url, imsg0(response, "statusCode"),
                                                   "application/vnd.apple.mpegurl",
                                                   data_length(output_data), response);
                output_response = rewritten_response;
            }
            free(processed);
        }
        free(text);
    }
    protocol_deliver(self, output_data, output_response, error);
    if (rewritten_response) objc_release(rewritten_response);
}

static id protocol_session(void) {
    static pthread_mutex_t session_lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&session_lock);
    id *slot = &g_protocol_session;
    if (!*slot) {
        id config = msg0((id)objc_getClass("NSURLSessionConfiguration"), "defaultSessionConfiguration");
        *slot = objc_retain(msg1((id)objc_getClass("NSURLSession"), "sessionWithConfiguration:", config));
    }
    id session = *slot;
    pthread_mutex_unlock(&session_lock);
    return session;
}

// Keep the primary authenticated player request unchanged. Only explicit
// VAFT backup requests use an isolated, credential-free ephemeral session.
static id backup_session(void) {
    static id session;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        id config = msg0((id)objc_getClass("NSURLSessionConfiguration"), "ephemeralSessionConfiguration");
        vmsg1(config, "setHTTPCookieStorage:", nil);
        vmsg1(config, "setURLCredentialStorage:", nil);
        vmsg1(config, "setURLCache:", nil);
        ((void (*)(id, SEL, BOOL))objc_msgSend)(config, sel_registerName("setHTTPShouldSetCookies:"), NO);
        session = objc_retain(msg1((id)objc_getClass("NSURLSession"), "sessionWithConfiguration:", config));
    });
    return session;
}

static void protocol_start_loading(id self, SEL command) {
    (void)command;
    id original = msg0(self, "request");
    const char *original_url = utf8(msg0(msg0(original, "URL"), "absoluteString"));

    if (TPKAdblockEnabledFast() && original_url && is_cached_ad_segment(original_url)) {
        tas_diag_metric(TAS_DIAG_SYNTHETIC_SEGMENT, 1);
        tas_diag_log_url("SYNTHETIC_SEGMENT", original_url, "transport=NSURLProtocol");
        id data = blank_video_data();
        id response = http_response(original_url, 200, "video/mp4", data_length(data), nil);
        protocol_deliver(self, data, response, nil);
        objc_release(response);
        return;
    }

    id request = msg0(original, "mutableCopy");
    vmsg2(request, "setValue:forHTTPHeaderField:", nsstr("1"), nsstr(TAS_INTERNAL_HEADER));
    if (original_url && contains(original_url, "/channel/hls/") && !master_ad_exempt(original_url)) {
        char *network_url = remove_query_parameter(original_url, "parent_domains");
        vmsg1(request, "setURL:", nsurl(network_url));
        free(network_url);
    }

    if (original_url && is_twitch_hls_url(original_url)) {
        tas_diag_metric(TAS_DIAG_HLS_INTERCEPTED, 1);
        tas_diag_log_url("HLS_REQUEST", original_url, "transport=NSURLProtocol");
    }

    id session = protocol_session();
    objc_sync_enter(self);
    if (!objc_getAssociatedObject(self, &g_protocol_stopped_key)) {
        id held = objc_retain(self);
        id task = ((id (*)(id, SEL, id, id))objc_msgSend)(session,
            sel_registerName("dataTaskWithRequest:completionHandler:"), request,
            (id)^(id data, id response, id error) {
                // A backup lookup can block; never perform it on the shared session's delegate queue.
                const char *url = utf8(msg0(msg0(msg0(held, "request"), "URL"), "absoluteString"));
                if (!error && data && response && is_twitch_hls_url(url)) {
                    id held_data = objc_retain(data);
                    id held_response = objc_retain(response);
                    vmsg1(manifest_worker_queue(), "addOperationWithBlock:", (id)^{
                        protocol_complete(held, held_data, held_response, nil);
                        objc_release(held_data);
                        objc_release(held_response);
                        objc_release(held);
                    });
                } else {
                    protocol_complete(held, data, response, error);
                    objc_release(held);
                }
            });
        if (task) {
            objc_setAssociatedObject(self, &g_protocol_task_key, task, 1);
            msg0(task, "resume");
        } else {
            objc_release(held);
            protocol_deliver(self, nil, nil, nil);
        }
    }
    objc_sync_exit(self);
    objc_release(request);
}

static void protocol_stop_loading(id self, SEL command) {
    (void)command;
    objc_sync_enter(self);
    objc_setAssociatedObject(self, &g_protocol_stopped_key, nsstr("stopped"), 1);
    id task = objc_retain(objc_getAssociatedObject(self, &g_protocol_task_key));
    objc_setAssociatedObject(self, &g_protocol_task_key, nil, 1);
    msg0(task, "cancel");
    objc_release(task);
    objc_sync_exit(self);
}

static BOOL protocol_can_init(id self, SEL command, id request) {
    (void)self;
    (void)command;
    if (!TPKAdblockEnabledFast()) return NO;
    // Ignorer les requêtes internes pour éviter une interception récursive.
    if (msg1(request, "valueForHTTPHeaderField:", nsstr(TAS_INTERNAL_HEADER))) return NO;
    id url = msg0(request, "URL");
    const char *absolute = utf8(msg0(url, "absoluteString"));
    if (is_twitch_hls_url(absolute)) {
        // Observe master responses to associate variant URLs with their token;
        // never intercept an exempt or unmapped variant just to rewrite it.
        return contains(absolute, "/channel/hls/") || variant_needs_vaft(absolute);
    }
    return is_cached_ad_segment(absolute);
}

static id protocol_canonical_request(id self, SEL command, id request) {
    (void)self;
    (void)command;
    return request;
}

static void append_text(char **buffer, size_t *length, size_t *capacity, const char *text) {
    size_t incoming = strlen(text);
    if (*length + incoming + 1 > *capacity) {
        size_t next = *capacity ? *capacity : 4096;
        while (next < *length + incoming + 1) next *= 2;
        char *grown = realloc(*buffer, next);
        if (!grown) return;
        *buffer = grown;
        *capacity = next;
    }
    memcpy(*buffer + *length, text, incoming);
    *length += incoming;
    (*buffer)[*length] = '\0';
}

static char *absolute_url(const char *base, const char *relative) {
    if (starts_with(relative, "http://") || starts_with(relative, "https://")) return strdup(relative);
    id base_url = nsurl(base);
    id value = msg2((id)objc_getClass("NSURL"), "URLWithString:relativeToURL:", nsstr(relative), base_url);
    return strdup(utf8(msg0(value, "absoluteString")) ?: relative);
}

static char *custom_scheme_url(const char *value) {
    if (starts_with(value, "https://")) {
        size_t length = strlen(value) + strlen(TAS_SCHEME) + 1;
        char *result = malloc(length);
        snprintf(result, length, TAS_SCHEME "://%s", value + strlen("https://"));
        return result;
    }
    return strdup(value);
}

static char *https_scheme_url(const char *value) {
    if (starts_with(value, TAS_SCHEME "://")) {
        size_t length = strlen(value) + 1;
        char *result = malloc(length);
        snprintf(result, length, "https://%s", value + strlen(TAS_SCHEME "://"));
        return result;
    }
    return strdup(value);
}

// HLS attributes are comma-separated except inside quoted values (CODECS,
// URI, etc.). Match the complete attribute key rather than a substring.
static void parse_attribute(const char *line, const char *name, char *output, size_t capacity) {
    if (!capacity) return;
    output[0] = '\0';
    const char *cursor = strchr(line, ':');
    if (!cursor) return;
    size_t key_length = strlen(name);
    cursor++;
    while (*cursor && *cursor != '\r' && *cursor != '\n') {
        while (*cursor == ',' || *cursor == ' ' || *cursor == '\t') cursor++;
        if (!*cursor || *cursor == '\r' || *cursor == '\n') break;
        bool match = strncmp(cursor, name, key_length) == 0;
        const char *value = match ? cursor + key_length : NULL;
        const char *end = cursor;
        bool quoted = false;
        while (*end && *end != '\r' && *end != '\n') {
            if (*end == '"') quoted = !quoted;
            if (*end == ',' && !quoted) break;
            end++;
        }
        if (match && !quoted) {
            if (value < end && *value == '"') {
                value++;
                if (end > value && end[-1] == '"') end--;
            }
            size_t length = (size_t)(end - value);
            if (length >= capacity) return;
            memcpy(output, value, length);
            output[length] = '\0';
            return;
        }
        cursor = end;
    }
}

static void trim_manifest_line(char *line) {
    size_t length = strlen(line);
    while (length && (line[length - 1] == '\r' || line[length - 1] == '\n')) {
        line[--length] = '\0';
    }
}

static void channel_from_master_url(const char *url, char *output, size_t capacity) {
    output[0] = '\0';
    const char *marker = strstr(url, "/channel/hls/");
    if (!marker) return;
    marker += strlen("/channel/hls/");
    const char *end = strstr(marker, ".m3u8");
    if (!end) return;
    size_t length = (size_t)(end - marker);
    if (length >= capacity) length = capacity - 1;
    memcpy(output, marker, length);
    output[length] = '\0';
}

static size_t add_variant_route_locked(TASStreamRef ref, const char *url, time_t now) {
    if (!stream_ref_matches_locked(ref) || !url || !url[0] || strlen(url) >= TAS_URL_CAPACITY) return TAS_MAX_VARIANT_ROUTES;

    size_t route_index = TAS_MAX_VARIANT_ROUTES;
    for (size_t i = 0; i < TAS_MAX_VARIANT_ROUTES; i++) {
        if (g_variant_routes[i].url[0] && strcmp(g_variant_routes[i].url, url) == 0) {
            route_index = i;
            break;
        }
        if (route_index == TAS_MAX_VARIANT_ROUTES && !g_variant_routes[i].url[0]) route_index = i;
    }
    if (route_index == TAS_MAX_VARIANT_ROUTES) {
        route_index = 0;
        for (size_t i = 1; i < TAS_MAX_VARIANT_ROUTES; i++) {
            if (g_variant_routes[i].last_seen < g_variant_routes[route_index].last_seen) route_index = i;
        }
    }

    TASVariantRoute *route = &g_variant_routes[route_index];
    if (strcmp(route->url, url) || route->generation != ref.generation) {
        continuity_free(route->continuity[0]);
        continuity_free(route->continuity[1]);
        route->continuity[0] = route->continuity[1] = NULL;
        route->next_backup_search = 0;
    }
    copy_string(route->url, sizeof(route->url), url);
    route->stream_index = ref.index;
    route->generation = ref.generation;
    route->last_seen = now;
    return route_index;
}

static void register_variant_routes_locked(TASStreamRef ref, const char *master_url,
                                           const char *master) {
    if (!stream_ref_matches_locked(ref)) return;
    // Retain continuity and cooldowns for unchanged variant URLs across master refreshes.
    bool seen[TAS_MAX_VARIANT_ROUTES] = {false};
    bool any = false;
    char *copy = strdup(master);
    if (!copy) return;
    time_t now = time(NULL);
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        trim_manifest_line(line);
        if (line[0] != '#' && contains(line, ".m3u8")) {
            char *absolute = absolute_url(master_url, line);
            size_t index = add_variant_route_locked(ref, absolute, now);
            if (index < TAS_MAX_VARIANT_ROUTES) { seen[index] = true; any = true; }
            free(absolute);
        }
    }
    free(copy);
    // A malformed or empty master should not retire every known route.
    if (!any) return;
    TASStreamContext *stream = &g_streams[ref.index];
    bool backup_seen = false, job_seen = false;
    for (size_t i = 0; i < TAS_MAX_VARIANT_ROUTES; i++) {
        TASVariantRoute *route = &g_variant_routes[i];
        if (!route->url[0] || route->stream_index != ref.index || route->generation != ref.generation) continue;
        if (seen[i]) {
            if (!strcmp(stream->backup_route_url, route->url)) backup_seen = true;
            if (!strcmp(stream->backup_job_route, route->url)) job_seen = true;
            continue;
        }
        continuity_free(route->continuity[0]);
        continuity_free(route->continuity[1]);
        memset(route, 0, sizeof(*route));
    }
    if (!backup_seen) clear_active_backup_locked(stream);
    if (!job_seen) { stream->backup_job_ticket = 0; stream->backup_job_route[0] = '\0'; }
}

static TASStreamRef stream_for_variant_locked(const char *url) {
    TASStreamRef invalid = {0, 0, false};
    time_t now = time(NULL);
    for (size_t i = 0; i < TAS_MAX_VARIANT_ROUTES; i++) {
        TASVariantRoute *route = &g_variant_routes[i];
        if (!route->url[0] || strcmp(route->url, url) != 0) continue;
        TASStreamRef ref = {route->stream_index, route->generation, true};
        if (!stream_ref_matches_locked(ref)) {
            continuity_free(route->continuity[0]);
            continuity_free(route->continuity[1]);
            memset(route, 0, sizeof(*route));
            continue;
        }
        route->last_seen = now;
        g_streams[ref.index].last_seen = now;
        return ref;
    }
    return invalid;
}

static bool snapshot_stream_for_variant(const char *url, TASStreamSnapshot *snapshot) {
    memset(snapshot, 0, sizeof(*snapshot));
    pthread_mutex_lock(&g_lock);
    TASStreamRef ref = stream_for_variant_locked(url);
    if (!stream_ref_matches_locked(ref)) {
        pthread_mutex_unlock(&g_lock);
        return false;
    }
    TASStreamContext *stream = &g_streams[ref.index];
    snapshot->ref = ref;
    snapshot->ad_exempt = stream->ad_exempt;
    copy_string(snapshot->channel, sizeof(snapshot->channel), stream->channel);
    copy_string(snapshot->master_url, sizeof(snapshot->master_url), stream->master_url);
    if (!strcmp(stream->backup_route_url, url)) {
        copy_string(snapshot->backup_variant_url, sizeof(snapshot->backup_variant_url), stream->backup_variant_url);
        snapshot->backup_created = stream->backup_created;
    }
    snapshot->master_manifest = stream->master_manifest ? strdup(stream->master_manifest) : NULL;
    pthread_mutex_unlock(&g_lock);
    return snapshot->master_manifest != NULL;
}

static long long variant_resolution_area(const char *resolution) {
    if (!resolution || resolution[0] < '0' || resolution[0] > '9') return 0;
    char *end = NULL;
    errno = 0;
    unsigned long long width = strtoull(resolution, &end, 10);
    if (errno || !width || *end != 'x' || end[1] < '0' || end[1] > '9') return 0;
    const char *height_start = end + 1;
    errno = 0;
    unsigned long long height = strtoull(height_start, &end, 10);
    if (errno || *end || !height || width > INT64_MAX / height) return 0;
    return (long long)(width * height);
}

static bool variant_is_audio_only(const char *attributes, bool *video_codec) {
    char video[128], name[128];
    parse_attribute(attributes, "VIDEO=", video, sizeof(video));
    parse_attribute(attributes, "NAME=", name, sizeof(name));
    bool audio_codec = false;
    *video_codec = false;
    const char *codecs = strstr(attributes, "CODECS=");
    if (codecs) {
        codecs += strlen("CODECS=");
        bool quoted = *codecs == '"';
        if (quoted) codecs++;
        const char *end = codecs;
        while (*end && *end != '"' && *end != '\r' && *end != '\n' && (quoted || *end != ',')) end++;
        while (codecs < end) {
            while (codecs < end && (*codecs == ',' || *codecs == ' ')) codecs++;
            size_t length = (size_t)(end - codecs);
            const char *video_prefixes[] = {"avc1", "avc3", "hvc1", "hev1", "av01", "vp09", "vp08", "dvh1", "dvhe", "mp4v"};
            const char *audio_prefixes[] = {"mp4a", "ac-3", "ec-3", "opus", "flac", "alac"};
            for (size_t i = 0; i < sizeof(video_prefixes) / sizeof(video_prefixes[0]); i++)
                if (length >= 4 && !strncmp(codecs, video_prefixes[i], 4) && (length == 4 || codecs[4] == '.' || codecs[4] == ',' || codecs[4] == ' ')) *video_codec = true;
            for (size_t i = 0; i < sizeof(audio_prefixes) / sizeof(audio_prefixes[0]); i++)
                if (length >= 4 && !strncmp(codecs, audio_prefixes[i], 4) && (length == 4 || codecs[4] == '.' || codecs[4] == ',' || codecs[4] == ' ')) audio_codec = true;
            while (codecs < end && *codecs != ',') codecs++;
        }
    }
    return !strcmp(video, "audio_only") || !strcmp(name, "audio_only") || (audio_codec && !*video_codec);
}

// Scan all CODECS entries, including audio-first lists. Native IVS has no
// verified browser-style decoder-reset contract; refuse known cross-family swaps.
static int variant_codec_family(const char *attributes) {
    char codecs[512];
    parse_attribute(attributes, "CODECS=", codecs, sizeof(codecs));
    char *save = NULL;
    for (char *codec = strtok_r(codecs, ",", &save); codec; codec = strtok_r(NULL, ",", &save)) {
        while (*codec == ' ' || *codec == '\t') codec++;
        if (starts_with(codec, "avc1") || starts_with(codec, "avc3")) return 1;
        if (starts_with(codec, "hvc1") || starts_with(codec, "hev1")) return 2;
        if (starts_with(codec, "av01")) return 3;
        if (starts_with(codec, "vp09")) return 4;
        if (starts_with(codec, "vp08")) return 5;
        if (starts_with(codec, "dvh1") || starts_with(codec, "dvhe")) return 6;
        if (starts_with(codec, "mp4v")) return 7;
    }
    return 0;
}

static bool variant_metadata(const char *master, const char *master_url, const char *variant_url,
                             char *resolution, size_t resolution_capacity,
                             char *framerate, size_t framerate_capacity, bool *audio_only,
                             int *codec_family, char *video_group, size_t group_capacity) {
    char *copy = strdup(master);
    char *save = NULL;
    char *previous = NULL;
    bool found = false;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        trim_manifest_line(line);
        if (line[0] != '#' && contains(line, ".m3u8")) {
            char *absolute = absolute_url(master_url, line);
            if (strcmp(absolute, variant_url) == 0 && previous && starts_with(previous, "#EXT-X-STREAM-INF")) {
                parse_attribute(previous, "RESOLUTION=", resolution, resolution_capacity);
                parse_attribute(previous, "FRAME-RATE=", framerate, framerate_capacity);
                bool video_codec;
                *audio_only = variant_is_audio_only(previous, &video_codec);
                *codec_family = variant_codec_family(previous);
                parse_attribute(previous, "VIDEO=", video_group, group_capacity);
                found = true;
                free(absolute);
                break;
            }
            free(absolute);
        }
        previous = line;
    }
    free(copy);
    return found;
}

static char *variant_for_resolution(const char *master, const char *master_url,
                                    const char *resolution, const char *framerate, bool require_video,
                                    int target_family, const char *video_group) {
    char *copy = strdup(master);
    char *save = NULL;
    char *previous = NULL;
    char *best = NULL;
    int best_tier = INT_MAX, best_rank = INT_MAX;
    long long best_difference = INT64_MAX;
    long long target_area = variant_resolution_area(resolution);
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        trim_manifest_line(line);
        if (line[0] != '#' && contains(line, ".m3u8") && previous && starts_with(previous, "#EXT-X-STREAM-INF")) {
            char line_resolution[128];
            char line_framerate[64];
            parse_attribute(previous, "RESOLUTION=", line_resolution, sizeof(line_resolution));
            parse_attribute(previous, "FRAME-RATE=", line_framerate, sizeof(line_framerate));
            long long area = variant_resolution_area(line_resolution);
            bool video_codec;
            bool audio_only = variant_is_audio_only(previous, &video_codec);
            if (!require_video && !audio_only) {
                previous = line;
                continue;
            }
            if (require_video && (audio_only || (!area && !video_codec))) {
                tas_diag_log("VAFT_VARIANT_REJECTED", audio_only ? "reason=audio_only" : "reason=video_unconfirmed");
                previous = line;
                continue;
            }
            int family = variant_codec_family(previous);
            if (target_family && family && family != target_family) {
                previous = line;
                continue;
            }
            int tier = target_family && !family ? 1 : 0;
            char group[128];
            parse_attribute(previous, "VIDEO=", group, sizeof(group));
            bool exact_resolution = resolution[0] && !strcmp(line_resolution, resolution);
            int rank = exact_resolution ? ((!framerate[0] || !strcmp(line_framerate, framerate)) ? 0 : 1)
                : (video_group[0] && !strcmp(group, video_group) ? 2 : 3);
            long long difference = require_video && !area ? INT64_MAX :
                                   (target_area && area ? llabs(area - target_area) : 0);
            if (!best || tier < best_tier || (tier == best_tier &&
                (rank < best_rank || (rank == best_rank && difference < best_difference)))) {
                char *absolute = absolute_url(master_url, line);
                if (absolute) {
                    free(best);
                    best = absolute;
                    best_tier = tier;
                    best_rank = rank;
                    best_difference = difference;
                }
            }
        }
        previous = line;
    }
    free(copy);
    return best;
}

static char *url_encode(const char *value) {
    static const char hex[] = "0123456789ABCDEF";
    size_t length = strlen(value);
    char *result = malloc(length * 3 + 1);
    char *out = result;
    for (const unsigned char *in = (const unsigned char *)value; *in; in++) {
        if ((*in >= 'a' && *in <= 'z') || (*in >= 'A' && *in <= 'Z') ||
            (*in >= '0' && *in <= '9') || strchr("-._~", *in)) {
            *out++ = (char)*in;
        } else {
            *out++ = '%';
            *out++ = hex[*in >> 4];
            *out++ = hex[*in & 15];
        }
    }
    *out = '\0';
    return result;
}

static char *usher_with_token(const char *original, const char *signature, const char *token) {
    char *sig = url_encode(signature);
    char *tok = url_encode(token);
    const char *question = strchr(original, '?');
    size_t base_length = question ? (size_t)(question - original) : strlen(original);
    size_t capacity = strlen(original) + strlen(sig) + strlen(tok) + 64;
    char *result = calloc(capacity, 1);
    memcpy(result, original, base_length);
    result[base_length] = '\0';
    strcat(result, "?");
    if (question) {
        char *query = strdup(question + 1);
        char *save = NULL;
        for (char *item = strtok_r(query, "&", &save); item; item = strtok_r(NULL, "&", &save)) {
            if (starts_with(item, "sig=") || starts_with(item, "token=") || starts_with(item, "parent_domains=")) continue;
            strcat(result, item);
            strcat(result, "&");
        }
        free(query);
    }
    strcat(result, "sig=");
    strcat(result, sig);
    strcat(result, "&token=");
    strcat(result, tok);
    free(sig);
    free(tok);
    return result;
}

static id json_value(id object, const char *key) {
    return msg1(object, "objectForKeyedSubscript:", nsstr(key));
}

static bool fetch_bytes(const char *url, id *data, id *response) {
    *data = nil;
    *response = nil;
    if (!url || !fetch_budget_available()) return false;
    id request = make_internal_request(url, "GET");
    id error = nil;
    *data = fetch_on_worker(request, response, &error);
    bool success = *data && *response && !error && imsg0(*response, "statusCode") >= 200 && imsg0(*response, "statusCode") < 300;
    if (!success) {
        char detail[192];
        snprintf(detail, sizeof(detail), "source=%016llx status=%ld data=%s error=%s error_code=%ld",
                 (unsigned long long)tas_playback_url_id(url),
                 *response ? (long)imsg0(*response, "statusCode") : 0L,
                 *data ? "yes" : "no", error ? "yes" : "no",
                 error ? (long)imsg0(error, "code") : 0L);
        tas_diag_log("BACKUP_FETCH_FAILURE", detail);
    }
    return success;
}

static bool request_access_token(const char *channel, size_t candidate,
                                 char *signature, size_t signature_capacity,
                                 char *token, size_t token_capacity) {
    if (candidate >= TAS_PLAYER_TYPE_COUNT) return false;
    const char *player_type = g_token_player_types[candidate];
    const char *platform = g_token_platforms[candidate];
    char json[8192];
    snprintf(json, sizeof(json),
        "{\"operationName\":\"PlaybackAccessToken\",\"variables\":{\"isLive\":true,"
        "\"login\":\"%s\",\"isVod\":false,\"vodID\":\"\",\"playerType\":\"%s\","
        "\"platform\":\"%s\"},\"extensions\":{\"persistedQuery\":{\"version\":1,"
        "\"sha256Hash\":\"%s\"}}}", channel, player_type, platform, TAS_TOKEN_HASH);

    id request = make_internal_request("https://gql.twitch.tv/gql", "POST");
    vmsg2(request, "setValue:forHTTPHeaderField:", nsstr("application/json"), nsstr("Content-Type"));
    pthread_mutex_lock(&g_lock);
    if (!g_backup_device_id[0]) {
        static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
        for (size_t i = 0; i < 32; i++) g_backup_device_id[i] = alphabet[arc4random_uniform(36)];
        g_backup_device_id[32] = '\0';
    }
    vmsg2(request, "setValue:forHTTPHeaderField:", nsstr(TAS_CLIENT_ID), nsstr("Client-Id"));
    vmsg2(request, "setValue:forHTTPHeaderField:", nsstr(g_backup_device_id), nsstr("X-Device-Id"));
    pthread_mutex_unlock(&g_lock);
    vmsg1(request, "setHTTPBody:", data_from_bytes(json, strlen(json)));

    id response = nil;
    id error = nil;
    id data = fetch_on_worker(request, &response, &error);
    if (!data || error || !response || imsg0(response, "statusCode") != 200) {
        char detail[256];
        snprintf(detail, sizeof(detail), "player=%s status=%ld data=%s error=%s",
                 player_type, response ? (long)imsg0(response, "statusCode") : 0L,
                 data ? "yes" : "no", error ? "yes" : "no");
        tas_diag_metric(TAS_DIAG_TOKEN_FAILURE, 1);
        tas_diag_log("TOKEN_FAILURE", detail);
        return false;
    }
    id json_error = nil;
    id root = ((id (*)(id, SEL, id, NSUInteger, id *))objc_msgSend)(
        (id)objc_getClass("NSJSONSerialization"), sel_registerName("JSONObjectWithData:options:error:"),
        data, 0, &json_error);
    if (!root || json_error) {
        tas_diag_metric(TAS_DIAG_TOKEN_FAILURE, 1);
        tas_diag_log("TOKEN_FAILURE", "PlaybackAccessToken response was not valid JSON");
        return false;
    }
    id access = json_value(json_value(root, "data"), "streamPlaybackAccessToken");
    const char *sig = utf8(json_value(access, "signature"));
    const char *tok = utf8(json_value(access, "value"));
    if (!sig || !tok) {
        char detail[160];
        snprintf(detail, sizeof(detail), "player=%s response missing signature or token", player_type);
        tas_diag_metric(TAS_DIAG_TOKEN_FAILURE, 1);
        tas_diag_log("TOKEN_FAILURE", detail);
        return false;
    }
    copy_string(signature, signature_capacity, sig);
    copy_string(token, token_capacity, tok);
    char detail[96];
    snprintf(detail, sizeof(detail), "player=%s", player_type);
    tas_diag_log("TOKEN_SUCCESS", detail);
    return true;
}

// Adapted from ryanbr/TwitchAdSolutions VAFT v230 (MIT). Match actual
// playlist tags, not arbitrary "stitched" substrings in signed media URLs.
static bool has_ad_markers(const char *playlist) {
    if (!playlist) return false;
    for (const char *line = playlist; *line;) {
        const char *end = strchr(line, '\n');
        if (!end) end = line + strlen(line);
        size_t length = (size_t)(end - line);
        if (starts_with(line, "#EXT-X-CUE-OUT") &&
            (line[sizeof("#EXT-X-CUE-OUT") - 1] == ':' || line[sizeof("#EXT-X-CUE-OUT") - 1] == '\r' || line[sizeof("#EXT-X-CUE-OUT") - 1] == '\n' || line[sizeof("#EXT-X-CUE-OUT") - 1] == '\0' ||
             line[sizeof("#EXT-X-CUE-OUT") - 1] == '-')) return true;
        if (length && line[0] == '#' && starts_with(line, "#EXT-X-DATERANGE:")) {
            const char *marker = strstr(line, "twitch-stitched");
            if (marker && marker < end) return true;
            marker = strstr(line, "stitched-ad");
            if (marker && marker < end) return true;
        }
        line = *end ? end + 1 : end;
    }
    return false;
}

typedef struct {
    size_t extinf;
    size_t live_segments;
    size_t non_live_segments;
    size_t variants;
    size_t dateranges;
    size_t discontinuities;
    size_t prefetches;
    size_t scte_markers;
    bool stitched;
    bool midroll;
    bool twitch_ad_url;
} TASManifestStats;

static TASManifestStats manifest_stats(const char *playlist) {
    TASManifestStats stats = {0};
    if (!playlist) return stats;
    stats.stitched = contains(playlist, "stitched");
    stats.midroll = contains(playlist, "\"MIDROLL\"") || contains(playlist, "\"midroll\"");
    stats.twitch_ad_url = contains(playlist, "X-TV-TWITCH-AD-URL") ||
                          contains(playlist, "X-TV-TWITCH-AD-CLICK-TRACKING-URL");
    char *copy = strdup(playlist);
    if (!copy) return stats;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        trim_manifest_line(line);
        if (starts_with(line, "#EXTINF")) {
            stats.extinf++;
            if (contains(line, ",live")) stats.live_segments++;
            else stats.non_live_segments++;
        } else if (starts_with(line, "#EXT-X-STREAM-INF")) {
            stats.variants++;
        } else if (starts_with(line, "#EXT-X-DATERANGE")) {
            stats.dateranges++;
        } else if (starts_with(line, "#EXT-X-DISCONTINUITY")) {
            stats.discontinuities++;
        } else if (starts_with(line, "#EXT-X-TWITCH-PREFETCH")) {
            stats.prefetches++;
        }
        if (contains(line, "SCTE")) stats.scte_markers++;
    }
    free(copy);
    return stats;
}

static void format_manifest_stats(char *output, size_t capacity, const TASManifestStats *stats,
                                  size_t bytes, bool mapped) {
    snprintf(output, capacity,
             "bytes=%zu mapped=%s variants=%zu extinf=%zu live=%zu non_live=%zu "
             "stitched=%s midroll=%s ad_url_tag=%s daterange=%zu discontinuity=%zu "
             "prefetch=%zu scte=%zu",
             bytes, mapped ? "yes" : "no", stats->variants, stats->extinf,
             stats->live_segments, stats->non_live_segments,
             stats->stitched ? "yes" : "no", stats->midroll ? "yes" : "no",
             stats->twitch_ad_url ? "yes" : "no", stats->dateranges,
             stats->discontinuities, stats->prefetches, stats->scte_markers);
}

typedef struct {
    bool valid;
    uint64_t generation;
    uint64_t route;
    uint64_t source;
    int kind;
    time_t progress_at;
    TASPlaybackManifest output;
} TASPlaybackTraceState;

static pthread_mutex_t g_playback_trace_lock = PTHREAD_MUTEX_INITIALIZER;
static TASPlaybackTraceState g_playback_traces[64];
static size_t g_next_playback_trace;

static void trace_playback_output(TASStreamRef ref, const char *master_url,
                                  const char *original_url, const char *original,
                                  const char *selected_url, const char *selected,
                                  bool filtered) {
    if (!tas_diagnostics_logging_enabled() || !selected) return;
    uint64_t route = tas_playback_url_id(original_url);
    uint64_t source = tas_playback_url_id(selected_url);
    tas_diag_trace_resources(ref.generation, route, source, selected);
    int kind = selected_url && strcmp(selected_url, original_url) ? 1 : (filtered ? 2 : 0);
    const char *kinds[] = {"original", "alternate", "filtered"};
    TASPlaybackManifest input = tas_playback_parse(original);
    TASPlaybackManifest output = tas_playback_parse(selected);
    time_t now = time(NULL);
    pthread_mutex_lock(&g_playback_trace_lock);
    size_t slot = 64;
    for (size_t i = 0; i < 64; i++) {
        if (g_playback_traces[i].valid && g_playback_traces[i].generation == ref.generation &&
            g_playback_traces[i].route == route) {
            slot = i;
            break;
        }
    }
    bool initial = slot == 64;
    if (initial) slot = g_next_playback_trace++ % 64;
    TASPlaybackTraceState previous = initial ? (TASPlaybackTraceState){0} : g_playback_traces[slot];
    bool changed = initial || previous.kind != kind || previous.source != source;
    bool progressed = changed || previous.output.media_sequence != output.media_sequence ||
                      previous.output.last_segment != output.last_segment;
    time_t progress_at = progressed ? now : previous.progress_at;
    g_playback_traces[slot] = (TASPlaybackTraceState){
        .valid = true, .generation = ref.generation, .route = route, .source = source,
        .kind = kind, .progress_at = progress_at, .output = output
    };
    pthread_mutex_unlock(&g_playback_trace_lock);
    char input_detail[448], output_detail[448], previous_detail[448], detail[1536];
    tas_playback_format(input_detail, sizeof(input_detail), &input);
    tas_playback_format(output_detail, sizeof(output_detail), &output);
    if (changed) {
        tas_playback_format(previous_detail, sizeof(previous_detail), &previous.output);
        snprintf(detail, sizeof(detail),
                 "generation=%llu route=%016llx from=%s to=%s filtered=%d old_source=%016llx new_source=%016llx "
                 "previous={%s} output={%s}",
                 (unsigned long long)ref.generation, (unsigned long long)route,
                 initial ? "start" : kinds[previous.kind], kinds[kind], filtered,
                 (unsigned long long)previous.source, (unsigned long long)source,
                 initial ? "unknown" : previous_detail, output_detail);
        tas_diag_metric(TAS_DIAG_PLAYBACK_SWITCH, 1);
        tas_diag_log("PLAYBACK_SWITCH", detail);
        const char *phase = !initial && previous.kind == 1 && kind == 0 ? "return-original" :
                            (kind == 1 ? "alternate" : (kind == 2 ? "filtered" : "original"));
        tas_diag_player_snapshots(ref.generation, route, tas_playback_url_id(master_url), phase);
    }
    snprintf(detail, sizeof(detail),
             "generation=%llu route=%016llx source=%s filtered=%d source_id=%016llx unchanged_for=%lld "
             "input={%s} output={%s}",
             (unsigned long long)ref.generation, (unsigned long long)route, kinds[kind], filtered,
             (unsigned long long)source, (long long)(now >= progress_at ? now - progress_at : 0),
             input_detail, output_detail);
    tas_diag_log("PLAYBACK_HLS", detail);
}

static void clear_backup_master(TASStreamRef stream_ref, size_t index) {
    pthread_mutex_lock(&g_lock);
    if (stream_ref_matches_locked(stream_ref)) {
        TASStreamContext *stream = &g_streams[stream_ref.index];
        free(stream->backup_masters[index]);
        free(stream->backup_master_urls[index]);
        stream->backup_masters[index] = NULL;
        stream->backup_master_urls[index] = NULL;
    }
    pthread_mutex_unlock(&g_lock);
}

static char *load_backup_master(const char *original_master, const char *channel,
                                TASStreamRef stream_ref, size_t index,
                                bool *was_cached, char **master_url_out) {
    *was_cached = false;
    *master_url_out = NULL;
    pthread_mutex_lock(&g_lock);
    if (stream_ref_matches_locked(stream_ref) &&
        g_streams[stream_ref.index].backup_masters[index] &&
        g_streams[stream_ref.index].backup_master_urls[index]) {
        *was_cached = true;
        char *master = strdup(g_streams[stream_ref.index].backup_masters[index]);
        *master_url_out = strdup(g_streams[stream_ref.index].backup_master_urls[index]);
        pthread_mutex_unlock(&g_lock);
        if (!master || !*master_url_out) {
            free(master);
            free(*master_url_out);
            *master_url_out = NULL;
            return NULL;
        }
        return master;
    }
    pthread_mutex_unlock(&g_lock);

    char signature[4096];
    char token[16384];
    if (!request_access_token(channel, index, signature, sizeof(signature), token, sizeof(token))) {
        return NULL;
    }
    char *master_url = usher_with_token(original_master, signature, token);
    id master_data = nil;
    id master_response = nil;
    if (!fetch_bytes(master_url, &master_data, &master_response)) {
        char detail[192];
        snprintf(detail, sizeof(detail), "player=%s status=%ld",
                 g_player_types[index], master_response ? (long)imsg0(master_response, "statusCode") : 0L);
        tas_diag_log_url("BACKUP_MASTER_FAILURE", master_url, detail);
        free(master_url);
        return NULL;
    }
    char *master = copy_data_text(master_data);
    if (!master || !starts_with(master, "#EXTM3U") || !contains(master, "#EXT-X-STREAM-INF:")) {
        free(master);
        char detail[128];
        snprintf(detail, sizeof(detail), "player=%s invalid master playlist", g_player_types[index]);
        tas_diag_log("BACKUP_MASTER_FAILURE", detail);
        free(master_url);
        return NULL;
    }
    char detail[192];
    snprintf(detail, sizeof(detail), "player=%s bytes=%zu cached=no",
             g_player_types[index], strlen(master));
    tas_diag_log_url("BACKUP_MASTER", master_url, detail);
    if (strlen(master) < TAS_MANIFEST_CAPACITY && strlen(master_url) < TAS_URL_CAPACITY) {
        pthread_mutex_lock(&g_lock);
        if (stream_ref_matches_locked(stream_ref)) {
            replace_owned_string(&g_streams[stream_ref.index].backup_masters[index], master);
            replace_owned_string(&g_streams[stream_ref.index].backup_master_urls[index], master_url);
        }
        pthread_mutex_unlock(&g_lock);
    }
    *master_url_out = master_url;
    return master;
}

// Upstream avoids repeated searches after exhausting alternatives. Bound the
// iOS retry window per rendition so independent quality switches do not race.
static void reset_backup_search(TASStreamRef ref, const char *url) {
    pthread_mutex_lock(&g_lock);
    if (stream_ref_matches_locked(ref)) {
        for (size_t i = 0; i < TAS_MAX_VARIANT_ROUTES; i++) {
            TASVariantRoute *route = &g_variant_routes[i];
            if (route->generation == ref.generation && !strcmp(route->url, url)) {
                route->next_backup_search = 0;
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
}

static char *fetch_vaft_variant(const char *original_master, const char *channel,
                                const char *resolution, const char *framerate,
                                TASStreamRef stream_ref, bool require_video,
                                int codec_family, const char *video_group,
                                char **selected_base_out, size_t *player_out) {
    char *fallback = NULL;
    char *fallback_url = NULL;
    const char *fallback_type = NULL;
    *selected_base_out = NULL;
    *player_out = TAS_PLAYER_TYPE_COUNT;

    // Keep the last successful player type for this channel generation, even
    // after returning to the main playlist. No extra probe on clean polls.
    size_t preferred = TAS_PLAYER_TYPE_COUNT;
    pthread_mutex_lock(&g_lock);
    if (stream_ref_matches_locked(stream_ref) && g_streams[stream_ref.index].preferred_player_plus_one)
        preferred = g_streams[stream_ref.index].preferred_player_plus_one - 1;
    pthread_mutex_unlock(&g_lock);
    for (size_t order = 0; order < TAS_PLAYER_TYPE_COUNT && fetch_budget_available(); order++) {
        size_t player_index = preferred < TAS_PLAYER_TYPE_COUNT
            ? (order == 0 ? preferred : (order <= preferred ? order - 1 : order)) : order;
        for (size_t attempt = 0; attempt < 2 && fetch_budget_available(); attempt++) {
            bool was_cached = false;
            char *master_url = NULL;
            char *master = load_backup_master(original_master, channel, stream_ref, player_index,
                                              &was_cached, &master_url);
            if (!master || !master_url) {
                free(master);
                free(master_url);
                break;
            }
            char *variant_url = variant_for_resolution(master, master_url, resolution, framerate, require_video, codec_family, video_group);
            if (!variant_url) tas_diag_log("VAFT_VARIANT_UNAVAILABLE", "reason=no_eligible_variant action=try_next_existing_candidate");
            free(master);
            free(master_url);

            id variant_data = nil;
            id variant_response = nil;
            bool loaded = variant_url && fetch_bytes(variant_url, &variant_data, &variant_response);
            char *variant = loaded ? copy_data_text(variant_data) : NULL;
            if (variant && (!starts_with(variant, "#EXTM3U") || !contains(variant, "#EXTINF:"))) {
                free(variant);
                variant = NULL;
            }
            bool has_ads = !variant || has_ad_markers(variant);
            char candidate_detail[256];
            snprintf(candidate_detail, sizeof(candidate_detail),
                     "player=%s cached_master=%s loaded=%s status=%ld bytes=%zu known_ad=%s",
                     g_player_types[player_index], was_cached ? "yes" : "no",
                     loaded ? "yes" : "no",
                     variant_response ? (long)imsg0(variant_response, "statusCode") : 0L,
                     variant ? strlen(variant) : 0,
                     has_ads ? "yes" : "no");
            tas_diag_log_url("VAFT_CANDIDATE", variant_url, candidate_detail);

            if (variant && !fallback) {
                fallback = strdup(variant);
                fallback_url = strdup(variant_url);
                fallback_type = g_player_types[player_index];
            }

            if (!has_ads) {
                *player_out = player_index;
                fprintf(stderr, "[TAS] VAFT switched %s to clean %s HLS\n", channel, g_player_types[player_index]);
                tas_diag_metric(TAS_DIAG_CLEAN_ALTERNATE, 1);
                char detail[128];
                snprintf(detail, sizeof(detail), "player=%s", g_player_types[player_index]);
                tas_diag_log_url("VAFT_CLEAN_SWAP", variant_url, detail);
                free(fallback);
                free(fallback_url);
                *selected_base_out = variant_url;
                return variant;
            }

            free(variant);
            free(variant_url);
            if (!fetch_budget_available()) break;
            clear_backup_master(stream_ref, player_index);
            if (!was_cached) break;
        }
    }

    if (fallback) {
        fprintf(stderr, "[TAS] VAFT using %s fallback with stitched segments suppressed\n",
                fallback_type ?: "last-resort");
        char detail[160];
        snprintf(detail, sizeof(detail), "player=%s known_ad=yes action=strip",
                 fallback_type ?: "last-resort");
        tas_diag_log_url("VAFT_FALLBACK", fallback_url, detail);
        *selected_base_out = fallback_url;
        return fallback;
    }
    free(fallback_url);
    return NULL;
}

// Backup network work must never occupy a manifest-delivery worker. Two
// utility jobs globally, at most one per stream, with no queued backlog.
static dispatch_semaphore_t backup_slots(void) {
    static dispatch_semaphore_t slots;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ slots = dispatch_semaphore_create(2); });
    return slots;
}

typedef struct {
    TASStreamRef ref;
    uint64_t ticket;
    char route[TAS_URL_CAPACITY];
    char master[TAS_URL_CAPACITY];
    char channel[512];
    char variant[TAS_URL_CAPACITY];
    char resolution[128], framerate[64], group[128];
    bool require_video;
    int codec;
} TASBackupJob;

static bool clean_backup_playlist(const char *text) {
    return text && strlen(text) < TAS_MANIFEST_CAPACITY &&
           starts_with(text, "#EXTM3U") && contains(text, "#EXTINF:") && !has_ad_markers(text);
}

static void schedule_backup(const TASStreamSnapshot *snapshot, const char *url,
                            const char *resolution, const char *framerate,
                            bool require_video, int codec, const char *group) {
    if (!snapshot->master_url[0] || !snapshot->channel[0] || strlen(url) >= TAS_URL_CAPACITY) return;
    if (dispatch_semaphore_wait(backup_slots(), DISPATCH_TIME_NOW) != 0) return;
    TASBackupJob *job = calloc(1, sizeof(*job));
    if (!job) { dispatch_semaphore_signal(backup_slots()); return; }
    double now = monotonic_seconds();
    pthread_mutex_lock(&g_lock);
    if (stream_ref_matches_locked(snapshot->ref)) {
        TASStreamContext *stream = &g_streams[snapshot->ref.index];
        if (!stream->ad_exempt && !stream->backup_job_ticket) {
            for (size_t i = 0; i < TAS_MAX_VARIANT_ROUTES; i++) {
                TASVariantRoute *route = &g_variant_routes[i];
                if (route->generation != snapshot->ref.generation || strcmp(route->url, url)) continue;
                if (now >= route->next_backup_search) {
                    job->ticket = g_next_backup_ticket++;
                    if (!g_next_backup_ticket) g_next_backup_ticket = 1;
                    stream->backup_job_ticket = job->ticket;
                    copy_string(stream->backup_job_route, sizeof(stream->backup_job_route), url);
                    route->next_backup_search = now + 20.0;
                    if (!strcmp(stream->backup_route_url, url) && time(NULL) - stream->backup_created < 600)
                        copy_string(job->variant, sizeof(job->variant), stream->backup_variant_url);
                }
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (!job->ticket) { free(job); dispatch_semaphore_signal(backup_slots()); return; }
    job->ref = snapshot->ref;
    copy_string(job->route, sizeof(job->route), url);
    copy_string(job->master, sizeof(job->master), snapshot->master_url);
    copy_string(job->channel, sizeof(job->channel), snapshot->channel);
    copy_string(job->resolution, sizeof(job->resolution), resolution);
    copy_string(job->framerate, sizeof(job->framerate), framerate);
    copy_string(job->group, sizeof(job->group), group);
    job->require_video = require_video;
    job->codec = codec;
    dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW, 0), ^{
        TASFetchContext context = { .deadline = monotonic_seconds() + 10.0,
                                    .backup_ref = job->ref, .backup_ticket = job->ticket };
        TASFetchContext *previous = g_fetch_context;
        g_fetch_context = &context;
        char *playlist = NULL, *base = NULL;
        size_t player = TAS_PLAYER_TYPE_COUNT;
        if (job->variant[0] && fetch_budget_available()) {
            id data = nil, response = nil;
            if (fetch_bytes(job->variant, &data, &response)) playlist = copy_data_text(data);
            if (clean_backup_playlist(playlist)) base = strdup(job->variant);
            else { free(playlist); playlist = NULL; }
        }
        if (!playlist && fetch_budget_available()) {
            playlist = fetch_vaft_variant(job->master, job->channel, job->resolution, job->framerate,
                                          job->ref, job->require_video, job->codec, job->group, &base, &player);
        }
        bool usable = !fetch_cancelled() && clean_backup_playlist(playlist) && base &&
                      strlen(base) < TAS_URL_CAPACITY;
        pthread_mutex_lock(&g_lock);
        if (stream_ref_matches_locked(job->ref)) {
            TASStreamContext *stream = &g_streams[job->ref.index];
            if (!stream->ad_exempt && stream->backup_job_ticket == job->ticket) {
                stream->backup_job_ticket = 0;
                stream->backup_job_route[0] = '\0';
                for (size_t i = 0; i < TAS_MAX_VARIANT_ROUTES; i++) {
                    TASVariantRoute *route = &g_variant_routes[i];
                    if (route->generation != job->ref.generation || strcmp(route->url, job->route)) continue;
                    route->next_backup_search = monotonic_seconds() + (usable ? 0.5 : 20.0);
                    if (usable) {
                        replace_owned_string(&stream->backup_variant_url, base);
                        replace_owned_string(&stream->backup_playlist, playlist);
                        copy_string(stream->backup_route_url, sizeof(stream->backup_route_url), job->route);
                        stream->backup_playlist_at = monotonic_seconds();
                        if (player < TAS_PLAYER_TYPE_COUNT) {
                            stream->preferred_player_plus_one = player + 1;
                            copy_string(stream->backup_player_type, sizeof(stream->backup_player_type), g_player_types[player]);
                            stream->backup_created = time(NULL);
                        }
                    } else if (!strcmp(stream->backup_route_url, job->route)) {
                        clear_active_backup_locked(stream);
                    }
                    break;
                }
            }
        }
        pthread_mutex_unlock(&g_lock);
        g_fetch_context = previous;
        free(playlist); free(base); free(job);
        dispatch_semaphore_signal(backup_slots());
    });
}

static double backup_freshness_window(const char *playlist) {
    const char *tag = strstr(playlist, "#EXT-X-TARGETDURATION:");
    if (!tag) return 2.0;
    double duration = strtod(tag + sizeof("#EXT-X-TARGETDURATION:") - 1, NULL);
    if (!isfinite(duration) || duration <= 0) return 2.0;
    // Allow one complete advertised polling interval, with a bounded margin.
    return fmin(6.0, fmax(2.0, duration * 1.5));
}

static char *fresh_backup(TASStreamRef ref, const char *route_url, char **base) {
    char *playlist = NULL;
    *base = NULL;
    pthread_mutex_lock(&g_lock);
    if (stream_ref_matches_locked(ref)) {
        TASStreamContext *stream = &g_streams[ref.index];
        if (!stream->ad_exempt && !strcmp(stream->backup_route_url, route_url) &&
            stream->backup_playlist && stream->backup_variant_url &&
            monotonic_seconds() - stream->backup_playlist_at <= backup_freshness_window(stream->backup_playlist)) {
            playlist = strdup(stream->backup_playlist);
            *base = strdup(stream->backup_variant_url);
            if (!playlist || !*base) { free(playlist); free(*base); playlist = *base = NULL; }
        }
    }
    pthread_mutex_unlock(&g_lock);
    return playlist;
}

static char *strip_ad_segments(const char *playlist, const char *base_url, TASStreamRef owner) {
    char *copy = strdup(playlist);
    char *result = NULL;
    size_t length = 0;
    size_t capacity = 0;
    char *save = NULL;
    bool cache_next_uri = false;
    size_t stripped_segments = 0;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        trim_manifest_line(line);
        if (cache_next_uri && line[0] != '#') {
            remember_ad_segment(base_url, line, owner);
            stripped_segments++;
            cache_next_uri = false;
        }
        if (starts_with(line, "#EXTINF") && !contains(line, ",live")) {
            cache_next_uri = true;
        }
        // The maintained upstream suppresses both hint forms during an ad
        // fallback. Leave actual PART entries alone until native LL-HLS
        // continuity is verified; a partial segment cannot use the full
        // synthetic-segment response safely.
        if (starts_with(line, "#EXT-X-TWITCH-PREFETCH:") ||
            starts_with(line, "#EXT-X-PRELOAD-HINT:")) continue;
        append_text(&result, &length, &capacity, line);
        append_text(&result, &length, &capacity, "\n");
    }
    free(copy);
    if (stripped_segments) {
        tas_diag_metric(TAS_DIAG_STRIPPED_SEGMENT, stripped_segments);
        char detail[128];
        snprintf(detail, sizeof(detail), "segments=%zu", stripped_segments);
        tas_diag_log_url("SEGMENTS_SUPPRESSED", base_url, detail);
    }
    return result ?: strdup("#EXTM3U\n");
}

static char *playback_url(const char *absolute, bool custom_scheme) {
    return custom_scheme ? custom_scheme_url(absolute) : strdup(absolute);
}

static char *rewrite_manifest_urls(const char *playlist, const char *base_url, bool custom_scheme) {
    char *copy = strdup(playlist);
    char *result = NULL;
    size_t length = 0;
    size_t capacity = 0;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        trim_manifest_line(line);
        if (line[0] != '#' && line[0]) {
            char *absolute = absolute_url(base_url, line);
            char *playable = playback_url(absolute, custom_scheme);
            append_text(&result, &length, &capacity, playable);
            free(playable);
            free(absolute);
        } else if (starts_with(line, "#EXT-X-TWITCH-PREFETCH:")) {
            const char *value = line + strlen("#EXT-X-TWITCH-PREFETCH:");
            char *absolute = absolute_url(base_url, value);
            char *playable = playback_url(absolute, custom_scheme);
            append_text(&result, &length, &capacity, "#EXT-X-TWITCH-PREFETCH:");
            append_text(&result, &length, &capacity, playable);
            free(playable);
            free(absolute);
        } else {
            char *uri = strstr(line, "URI=\"");
            if (uri) {
                const char *value = uri + strlen("URI=\"");
                const char *end = strchr(value, '"');
                if (end) {
                    char relative[8192];
                    size_t size = (size_t)(end - value);
                    if (size >= sizeof(relative)) size = sizeof(relative) - 1;
                    memcpy(relative, value, size);
                    relative[size] = '\0';
                    char *absolute = absolute_url(base_url, relative);
                    char *playable = playback_url(absolute, custom_scheme);
                    char prefix[16384];
                    size_t prefix_length = (size_t)(value - line);
                    if (prefix_length >= sizeof(prefix)) prefix_length = sizeof(prefix) - 1;
                    memcpy(prefix, line, prefix_length);
                    prefix[prefix_length] = '\0';
                    append_text(&result, &length, &capacity, prefix);
                    append_text(&result, &length, &capacity, playable);
                    append_text(&result, &length, &capacity, end);
                    free(playable);
                    free(absolute);
                } else {
                    append_text(&result, &length, &capacity, line);
                }
            } else {
                append_text(&result, &length, &capacity, line);
            }
        }
        append_text(&result, &length, &capacity, "\n");
    }
    free(copy);
    return result ?: strdup(playlist);
}

#define TAS_CONTINUITY_SEGMENTS 128

typedef struct {
    char *body;
    char *map;
    double date;
    double duration;
    uint64_t discontinuity;
} TASContinuitySegment;

typedef struct {
    TASContinuitySegment segments[TAS_CONTINUITY_SEGMENTS];
    size_t count;
    uint64_t sequence;
    unsigned target;
    unsigned version;
    char *prefetch;
} TASContinuityPlaylist;

struct TASContinuity {
    TASContinuityPlaylist output;
    uint64_t source;
    uint64_t source_discontinuity;
    bool rewriting;
};

static void continuity_playlist_clear(TASContinuityPlaylist *playlist) {
    for (size_t i = 0; i < playlist->count; i++) {
        free(playlist->segments[i].body);
        free(playlist->segments[i].map);
    }
    free(playlist->prefetch);
    memset(playlist, 0, sizeof(*playlist));
}

static void continuity_free(TASContinuity *state) {
    if (!state) return;
    continuity_playlist_clear(&state->output);
    free(state);
}

static double continuity_date(const char *value) {
    struct tm date = {0};
    char *end = strptime(value, "%Y-%m-%dT%H:%M:%S", &date);
    if (!end) return NAN;
    double fraction = 0;
    if (*end == '.') {
        const char *start = end;
        fraction = strtod(start, &end);
        if (end == start || !isfinite(fraction)) return NAN;
    }
    int zone = 0;
    if (*end == 'Z' && !end[1]) {}
    else if ((*end == '+' || *end == '-') && strlen(end) == 6 && end[3] == ':' &&
             end[1] >= '0' && end[1] <= '9' && end[2] >= '0' && end[2] <= '9' &&
             end[4] >= '0' && end[4] <= '9' && end[5] >= '0' && end[5] <= '9') {
        int hours = (end[1] - '0') * 10 + end[2] - '0';
        int minutes = (end[4] - '0') * 10 + end[5] - '0';
        if (hours > 23 || minutes > 59) return NAN;
        zone = (hours * 3600 + minutes * 60) * (*end == '+' ? 1 : -1);
    } else return NAN;
    return (double)timegm(&date) + fraction - zone;
}

// Port the upstream live-source marker gate, not its browser reload logic.
// The dated source transition must follow every declared stitched ad, and
// the tail must contain at least two complete live segments. Keep the HLS
// window and its counters intact: older ad segments still use the existing
// suppression path until they age out.
static bool live_marker_ad_over(const char *playlist) {
    if (!playlist || strlen(playlist) >= TAS_MANIFEST_CAPACITY) return false;
    char *copy = strdup(playlist);
    if (!copy) return false;
    double latest_ad = -INFINITY, latest_live = -INFINITY;
    bool invalid = false, cue_out = false, pending = false, pending_live = false;
    size_t trailing_live = 0;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        trim_manifest_line(line);
        if (starts_with(line, "#EXT-X-DATERANGE:")) {
            char cls[128], start[128], source[128];
            parse_attribute(line, "CLASS=", cls, sizeof(cls));
            bool ad = starts_with(cls, "twitch-stitched") || !strcmp(cls, "stitched-ad");
            bool live = !strcmp(cls, "twitch-stream-source");
            if (live) {
                parse_attribute(line, "STREAM-SOURCE=", source, sizeof(source));
                live = !strcmp(source, "live");
            }
            if (ad || live) {
                parse_attribute(line, "START-DATE=", start, sizeof(start));
                double date = continuity_date(start);
                if (!isfinite(date)) { invalid = true; break; }
                if (ad && date > latest_ad) latest_ad = date;
                if (live && date > latest_live) latest_live = date;
            }
        } else if (starts_with(line, "#EXT-X-CUE-OUT")) {
            cue_out = true;
        } else if (starts_with(line, "#EXT-X-CUE-IN")) {
            cue_out = false;
        } else if (starts_with(line, "#EXTINF:")) {
            const char *title = strchr(line, ',');
            pending = true;
            pending_live = title && !strcmp(title + 1, "live");
        } else if (line[0] && line[0] != '#' && pending) {
            trailing_live = pending_live ? trailing_live + 1 : 0;
            pending = false;
        }
    }
    free(copy);
    return !invalid && !cue_out && isfinite(latest_ad) &&
           isfinite(latest_live) && latest_live > latest_ad && trailing_live >= 2;
}

static bool continuity_parse(const char *text, TASContinuityPlaylist *result) {
    memset(result, 0, sizeof(*result));
    if (!text || strlen(text) >= TAS_MANIFEST_CAPACITY) return false;
    char *copy = strdup(text), *map = NULL, *pending = NULL;
    size_t length = 0, capacity = 0, tail_length = 0, tail_capacity = 0;
    double date = NAN, duration = NAN;
    uint64_t discontinuity = 0;
    bool ok = copy != NULL;
    bool has_sequence = false;
    char *save = NULL;
    for (char *line = ok ? strtok_r(copy, "\n", &save) : NULL; line && ok; line = strtok_r(NULL, "\n", &save)) {
        trim_manifest_line(line);
        if (starts_with(line, "#EXT-X-MEDIA-SEQUENCE:")) {
            const char *number = line + sizeof("#EXT-X-MEDIA-SEQUENCE:") - 1;
            char *end = NULL;
            errno = 0;
            uint64_t sequence = strtoull(number, &end, 10);
            if (has_sequence || *number < '0' || *number > '9' || errno || !end || *end) ok = false;
            else { result->sequence = sequence; has_sequence = true; }
        }
        else if (starts_with(line, "#EXT-X-DISCONTINUITY-SEQUENCE:")) discontinuity = strtoull(line + 30, NULL, 10);
        else if (starts_with(line, "#EXT-X-TARGETDURATION:")) result->target = (unsigned)strtoul(line + 22, NULL, 10);
        else if (starts_with(line, "#EXT-X-VERSION:")) result->version = (unsigned)strtoul(line + 15, NULL, 10);
        else if (starts_with(line, "#EXT-X-PROGRAM-DATE-TIME:")) {
            date = continuity_date(line + 25);
            append_text(&pending, &length, &capacity, line);
            append_text(&pending, &length, &capacity, "\n");
        } else if (starts_with(line, "#EXT-X-MAP:")) replace_owned_string(&map, line);
        else if (!strcmp(line, "#EXT-X-DISCONTINUITY")) {
            if (discontinuity == UINT64_MAX) ok = false;
            else discontinuity++;
        } else if (starts_with(line, "#EXTINF:")) {
            duration = strtod(line + 8, NULL);
            append_text(&pending, &length, &capacity, line);
            append_text(&pending, &length, &capacity, "\n");
        } else if (starts_with(line, "#EXT-X-TWITCH-PREFETCH:")) {
            append_text(&result->prefetch, &tail_length, &tail_capacity, line);
            append_text(&result->prefetch, &tail_length, &tail_capacity, "\n");
        } else if (starts_with(line, "#EXT-X-KEY:") && !contains(line, "METHOD=NONE")) ok = false;
        else if (starts_with(line, "#EXT-X-BYTERANGE:") || starts_with(line, "#EXT-X-PART") ||
                 starts_with(line, "#EXT-X-SKIP:") || !strcmp(line, "#EXT-X-ENDLIST")) ok = false;
        else if (line[0] && line[0] != '#') {
            if (!isfinite(date) || !isfinite(duration) || duration <= 0 || result->count == TAS_CONTINUITY_SEGMENTS) { ok = false; break; }
            append_text(&pending, &length, &capacity, line);
            append_text(&pending, &length, &capacity, "\n");
            TASContinuitySegment *segment = &result->segments[result->count++];
            *segment = (TASContinuitySegment){pending, map ? strdup(map) : NULL, date, duration, discontinuity};
            if (map && !segment->map) ok = false;
            pending = NULL; length = 0; capacity = 0;
            date += duration; duration = NAN;
        }
    }
    free(copy); free(map); free(pending);
    if (!ok || !has_sequence || !result->count || !result->target || result->sequence > UINT64_MAX - result->count) {
        continuity_playlist_clear(result);
        return false;
    }
    return true;
}

static char *continuity_render(const TASContinuityPlaylist *playlist) {
    char header[256];
    snprintf(header, sizeof(header), "#EXTM3U\n#EXT-X-VERSION:%u\n#EXT-X-TARGETDURATION:%u\n"
             "#EXT-X-MEDIA-SEQUENCE:%llu\n#EXT-X-DISCONTINUITY-SEQUENCE:%llu\n",
             playlist->version < 6 ? 6 : playlist->version, playlist->target,
             (unsigned long long)playlist->sequence,
             (unsigned long long)playlist->segments[0].discontinuity);
    char *text = NULL;
    size_t length = 0, capacity = 0;
    append_text(&text, &length, &capacity, header);
    const char *map = NULL;
    uint64_t discontinuity = playlist->segments[0].discontinuity;
    for (size_t i = 0; i < playlist->count; i++) {
        const TASContinuitySegment *segment = &playlist->segments[i];
        while (discontinuity < segment->discontinuity) {
            append_text(&text, &length, &capacity, "#EXT-X-DISCONTINUITY\n");
            discontinuity++;
        }
        if (segment->map && (!map || strcmp(map, segment->map))) {
            append_text(&text, &length, &capacity, segment->map);
            append_text(&text, &length, &capacity, "\n");
            map = segment->map;
        }
        if (!contains(segment->body, "#EXT-X-PROGRAM-DATE-TIME:")) {
            time_t seconds = (time_t)floor(segment->date);
            unsigned fraction = (unsigned)((segment->date - floor(segment->date)) * 1000000 + 0.5);
            if (fraction == 1000000) { seconds++; fraction = 0; }
            struct tm utc;
            char date[48], tag[96];
            if (gmtime_r(&seconds, &utc) && strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &utc)) {
                snprintf(tag, sizeof(tag), "#EXT-X-PROGRAM-DATE-TIME:%s.%06uZ\n", date, fraction);
                append_text(&text, &length, &capacity, tag);
            }
        }
        append_text(&text, &length, &capacity, segment->body);
    }
    if (playlist->prefetch) append_text(&text, &length, &capacity, playlist->prefetch);
    return text;
}

static void continuity_drop_first(TASContinuityPlaylist *playlist) {
    free(playlist->segments[0].body); free(playlist->segments[0].map);
    memmove(playlist->segments, playlist->segments + 1, (--playlist->count) * sizeof(playlist->segments[0]));
    playlist->sequence++;
}

static char *continuity_update(TASContinuity *state, const char *text, uint64_t source) {
    TASContinuityPlaylist incoming;
    if (!continuity_parse(text, &incoming)) {
        tas_diag_log("HLS_CONTINUITY_UNSUPPORTED", "reason=unsupported_or_missing_timeline unchanged=yes");
        return strdup(text);
    }
    TASContinuityPlaylist *output = &state->output;
    if (output->count && !state->rewriting && state->source == source) {
        // A late response can have the same starting sequence but fewer
        // segments, or an older timeline. Never move an active window backward.
        TASContinuitySegment *old_last = &output->segments[output->count - 1];
        TASContinuitySegment *new_last = &incoming.segments[incoming.count - 1];
        if (incoming.sequence < output->sequence ||
            incoming.sequence + incoming.count < output->sequence + output->count ||
            new_last->date + new_last->duration < old_last->date + old_last->duration - 0.001) {
            tas_diag_log("HLS_CONTINUITY_STALE", "reason=regressing_same_source_window");
            continuity_playlist_clear(&incoming);
            return continuity_render(output);
        }
    }
    if (!output->count || (!state->rewriting && state->source == source && incoming.sequence >= output->sequence)) {
        continuity_playlist_clear(output);
        *output = incoming;
        state->source = source;
        state->source_discontinuity = incoming.segments[incoming.count - 1].discontinuity;
        return strdup(text);
    }
    size_t first = incoming.count;
    TASContinuitySegment *last = &output->segments[output->count - 1];
    double end = last->date + last->duration;
    for (size_t i = 0; i < incoming.count; i++) {
        if (incoming.segments[i].date >= end - 0.001) { first = i; break; }
    }
    bool switched = state->source != source;
    uint64_t previous_disc = first < incoming.count ? incoming.segments[first].discontinuity : 0;
    uint64_t next_disc = last->discontinuity;
    if (switched && first < incoming.count && next_disc != UINT64_MAX) next_disc++;
    uint64_t boundary = !switched && first < incoming.count ?
        (previous_disc >= state->source_discontinuity ? previous_disc - state->source_discontinuity : 1) : 0;
    bool boundary_valid = boundary <= 128 && next_disc <= UINT64_MAX - boundary;
    if (boundary_valid) next_disc += boundary;
    uint64_t checked_disc = next_disc, checked_previous = previous_disc;
    bool valid = boundary_valid && !(switched && first < incoming.count && last->discontinuity == UINT64_MAX);
    for (size_t i = first; valid && i < incoming.count; i++) {
        TASContinuitySegment *segment = &incoming.segments[i];
        valid = round(segment->duration) <= output->target && segment->discontinuity >= checked_previous &&
                segment->discontinuity - checked_previous <= 128 &&
                checked_disc <= UINT64_MAX - (segment->discontinuity - checked_previous);
        if (valid) checked_disc += segment->discontinuity - checked_previous;
        checked_previous = segment->discontinuity;
    }
    if (!valid || output->sequence > UINT64_MAX - output->count - (incoming.count - first)) {
        tas_diag_log("HLS_CONTINUITY_REJECTED", "reason=incompatible_duration_or_counter unchanged_previous_window=yes");
        continuity_playlist_clear(&incoming);
        return continuity_render(output);
    }
    double wanted = 3.0 * output->target, total = 0, window = 0;
    for (size_t i = 0; i < incoming.count; i++) window += incoming.segments[i].duration;
    if (window > wanted) wanted = window;
    for (size_t i = 0; i < output->count; i++) total += output->segments[i].duration;
    for (size_t i = first; i < incoming.count; i++) {
        TASContinuitySegment *segment = &incoming.segments[i];
        next_disc += segment->discontinuity - previous_disc;
        previous_disc = segment->discontinuity;
        if (output->count == TAS_CONTINUITY_SEGMENTS) {
            total -= output->segments[0].duration;
            continuity_drop_first(output);
        }
        segment->discontinuity = next_disc;
        output->segments[output->count++] = *segment;
        total += segment->duration;
        memset(segment, 0, sizeof(*segment));
    }
    while (output->count > 1 && total - output->segments[0].duration >= wanted) {
        total -= output->segments[0].duration;
        continuity_drop_first(output);
    }
    if (first < incoming.count && incoming.segments[first].body == NULL) {
        state->source = source;
        state->source_discontinuity = previous_disc;
    }
    state->rewriting = true;
    if (incoming.version > output->version) output->version = incoming.version;
    replace_owned_string(&output->prefetch, first < incoming.count ? incoming.prefetch : NULL);
    char *result = continuity_render(output);
    char detail[256];
    snprintf(detail, sizeof(detail), "source=%016llx input_seq=%llu output_seq=%llu segments=%zu switch=%d pending=%d",
             (unsigned long long)source, (unsigned long long)incoming.sequence,
             (unsigned long long)output->sequence, output->count, switched, first == incoming.count);
    tas_diag_log("HLS_CONTINUITY", detail);
    continuity_playlist_clear(&incoming);
    return result;
}

// Do not start a new source unless its complete segments can extend the
// already delivered timeline. Incompatible/lagging alternatives are not
// worth a decoder discontinuity or an indefinitely frozen playlist window.
static bool backup_can_extend(const TASContinuityPlaylist *output,
                              const TASContinuityPlaylist *candidate) {
    if (!output->count || !candidate->count || !output->target) return false;
    const TASContinuitySegment *last = &output->segments[output->count - 1];
    double end = last->date + last->duration;
    bool extends = false;
    for (size_t i = 0; i < candidate->count; i++) {
        const TASContinuitySegment *segment = &candidate->segments[i];
        if (segment->date < end - 0.001) continue;
        if (!extends && segment->date > end + output->target) return false;
        if (round(segment->duration) > output->target) return false;
        extends = true;
    }
    return extends;
}

static bool backup_switch_ready(TASStreamRef ref, const char *route_url,
                                const char *source_url, const char *candidate,
                                bool custom_scheme) {
    TASContinuityPlaylist parsed;
    if (!continuity_parse(candidate, &parsed)) return false;
    bool ready = false;
    uint64_t source = tas_playback_url_id(source_url);
    pthread_mutex_lock(&g_lock);
    if (stream_ref_matches_locked(ref) && !g_streams[ref.index].ad_exempt) {
        for (size_t i = 0; i < TAS_MAX_VARIANT_ROUTES; i++) {
            TASVariantRoute *route = &g_variant_routes[i];
            if (route->generation != ref.generation || strcmp(route->url, route_url)) continue;
            TASContinuity *state = route->continuity[custom_scheme ? 1 : 0];
            ready = state && state->output.count &&
                    (state->source == source || backup_can_extend(&state->output, &parsed));
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    continuity_playlist_clear(&parsed);
    return ready;
}

static char *continuous_manifest(TASStreamRef ref, const char *route_url, const char *source_url, const char *text, bool custom_scheme) {
    char *result = NULL;
    pthread_mutex_lock(&g_lock);
    if (stream_ref_matches_locked(ref)) {
        for (size_t i = 0; i < TAS_MAX_VARIANT_ROUTES; i++) {
            TASVariantRoute *route = &g_variant_routes[i];
            if (route->generation != ref.generation || strcmp(route->url, route_url)) continue;
            TASContinuity **state = &route->continuity[custom_scheme ? 1 : 0];
            if (!*state) *state = calloc(1, sizeof(**state));
            if (*state) result = continuity_update(*state, text, tas_playback_url_id(source_url));
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return result ?: strdup(text);
}

static char *process_manifest_impl(const char *url, const char *playlist, bool custom_scheme) {
    char channel[512];
    channel_from_master_url(url, channel, sizeof(channel));
    if (channel[0]) {
        if (!starts_with(playlist, "#EXTM3U") || !contains(playlist, "#EXT-X-STREAM-INF:"))
            return custom_scheme ? rewrite_manifest_urls(playlist, url, false) : strdup(playlist);
        bool exempt = master_ad_exempt(url);
        tas_diag_metric(TAS_DIAG_MASTER_MANIFEST, 1);
        if (tas_diagnostics_logging_enabled()) {
            TASManifestStats stats = manifest_stats(playlist);
            char detail[768];
            format_manifest_stats(detail, sizeof(detail), &stats, strlen(playlist), true);
            tas_diag_log_url("MASTER_MANIFEST", url, detail);
        }
        pthread_mutex_lock(&g_lock);
        TASStreamRef stream_ref = update_stream_master_locked(channel, url, playlist, exempt);
        register_variant_routes_locked(stream_ref, url, playlist);
        pthread_mutex_unlock(&g_lock);
        if (exempt) {
            tas_diag_log_url("AD_EXEMPT_BYPASS", url, "subscriber_or_turbo");
            return custom_scheme ? rewrite_manifest_urls(playlist, url, false) : strdup(playlist);
        }
        return rewrite_manifest_urls(playlist, url, custom_scheme);
    }

    char resolution[128] = "";
    char framerate[64] = "";
    TASStreamSnapshot stream;
    if (!snapshot_stream_for_variant(url, &stream)) {
        tas_diag_metric(TAS_DIAG_VARIANT_MANIFEST, 1);
        tas_diag_metric(TAS_DIAG_UNMAPPED_VARIANT, 1);
        if (has_ad_markers(playlist)) tas_diag_metric(TAS_DIAG_AD_MANIFEST, 1);
        if (tas_diagnostics_logging_enabled()) {
            TASManifestStats stats = manifest_stats(playlist);
            char detail[768];
            format_manifest_stats(detail, sizeof(detail), &stats, strlen(playlist), false);
            tas_diag_log_url("VARIANT_UNMAPPED", url, detail);
        }
        return rewrite_manifest_urls(playlist, url, custom_scheme);
    }
    if (stream.ad_exempt) {
        free(stream.master_manifest);
        return custom_scheme ? rewrite_manifest_urls(playlist, url, false) : strdup(playlist);
    }
    bool has_ads = has_ad_markers(playlist);
    bool live_resumed = has_ads && live_marker_ad_over(playlist);
    tas_diag_metric(TAS_DIAG_VARIANT_MANIFEST, 1);
    if (has_ads) tas_diag_metric(TAS_DIAG_AD_MANIFEST, 1);
    if (tas_diagnostics_logging_enabled()) {
        TASManifestStats stats = manifest_stats(playlist);
        char manifest_detail[768];
        format_manifest_stats(manifest_detail, sizeof(manifest_detail), &stats, strlen(playlist), true);
        tas_diag_log_url(has_ads ? "VARIANT_AD_MARKED" : "VARIANT_MANIFEST",
                         url, manifest_detail);
    }
    bool original_audio_only = false;
    int codec_family = 0;
    char video_group[128] = "";
    variant_metadata(stream.master_manifest, stream.master_url, url,
                     resolution, sizeof(resolution), framerate, sizeof(framerate), &original_audio_only,
                     &codec_family, video_group, sizeof(video_group));

    char *selected = NULL;
    char *selected_base = NULL;
    bool filtered = false;
    if (live_resumed) {
        clear_active_backup(stream.ref, url);
        selected = strip_ad_segments(playlist, url, stream.ref);
        selected_base = strdup(url);
        filtered = true;
        tas_diag_log_url("VAFT_LIVE_RESUMED", url, "source_marker=confirmed action=return_to_main");
    } else if (has_ads) {
        selected = fresh_backup(stream.ref, url, &selected_base);
        if (selected && !backup_switch_ready(stream.ref, url, selected_base, selected, custom_scheme)) {
            free(selected); free(selected_base);
            selected = selected_base = NULL;
            tas_diag_log_url("VAFT_BACKUP_NOT_ALIGNED", url, "action=retain_primary");
        }
        schedule_backup(&stream, url, resolution, framerate, !original_audio_only, codec_family, video_group);
        if (!selected) {
            // Playback-first fallback: never hold a playlist waiting for an
            // alternate, or inject a blank segment that may stall its decoder.
            selected = strdup(playlist);
            selected_base = strdup(url);
            tas_diag_log_url("VAFT_BACKUP_PENDING", url, "action=deliver_original_without_wait");
        }
    } else {
        clear_active_backup(stream.ref, url);
        reset_backup_search(stream.ref, url);
        selected = strdup(playlist);
        selected_base = strdup(url);
    }
    char *rewritten = rewrite_manifest_urls(selected, selected_base, custom_scheme);
    char *continuous = continuous_manifest(stream.ref, url, selected_base, rewritten, custom_scheme);
    free(rewritten);
    rewritten = continuous;
    trace_playback_output(stream.ref, stream.master_url, url, playlist,
                          selected_base, rewritten, filtered);
    free(selected);
    free(selected_base);
    free(stream.master_manifest);
    return rewritten;
}

static char *process_manifest(const char *url, const char *playlist, bool custom_scheme, id owner, const void *cancel_key) {
    TASFetchContext context = { .owner = owner, .cancel_key = cancel_key, .deadline = monotonic_seconds() + 10.0 };
    TASFetchContext *previous = g_fetch_context;
    g_fetch_context = &context;
    char *result = fetch_cancelled() ? (custom_scheme ? rewrite_manifest_urls(playlist, url, false) : strdup(playlist)) : process_manifest_impl(url, playlist, custom_scheme);
    g_fetch_context = previous;
    return result;
}

// Bound playlist processing separately from the URLSession callback queue.
static id manifest_worker_queue(void) {
    static id queue;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        queue = msg0((id)objc_getClass("NSOperationQueue"), "new");
        ((void (*)(id, SEL, NSInteger))objc_msgSend)(
            queue, sel_registerName("setMaxConcurrentOperationCount:"), 2);
        vmsg1(queue, "setName:", nsstr("dev.tas.manifest-processing"));
    });
    return queue;
}

static bool loader_stopped(id loading_request) {
    return objc_getAssociatedObject(loading_request, &g_loader_cancelled_key) ||
           objc_getAssociatedObject(loading_request, &g_loader_finished_key);
}

static void loader_complete(id loading_request, const char *url, id data, id response, id error) {
    objc_sync_enter(loading_request);
    bool stopped = loader_stopped(loading_request) || objc_getAssociatedObject(loading_request, &g_loader_processing_key);
    if (!stopped) {
        // Keep the request reserved during manifest processing and delivery.
        objc_setAssociatedObject(loading_request, &g_loader_processing_key, nsstr("processing"), 1);
        objc_setAssociatedObject(loading_request, &g_loader_task_key, nil, 1);
    }
    objc_sync_exit(loading_request);
    if (stopped) return;

    NSInteger status = imsg0(response, "statusCode");
    if (error || !data || !response || status < 200 || status >= 300 || status == 206) {
        tas_diag_metric(TAS_DIAG_HLS_FAILURE, 1);
        char detail[192];
        snprintf(detail, sizeof(detail), "transport=AVAssetResourceLoader status=%ld data=%s error=%s",
                 response ? (long)imsg0(response, "statusCode") : 0L,
                 data ? "yes" : "no", error ? "yes" : "no");
        tas_diag_log_url("HLS_FAILURE", url, detail);
        if (!error) error = ((id (*)(id, SEL, id, NSInteger, id))objc_msgSend)(
            (id)objc_getClass("NSError"), sel_registerName("errorWithDomain:code:userInfo:"),
            nsstr("NSURLErrorDomain"), -1, nil);
        objc_sync_enter(loading_request);
        if (!loader_stopped(loading_request)) {
            objc_setAssociatedObject(loading_request, &g_loader_finished_key, nsstr("finished"), 1);
            vmsg1(loading_request, "finishLoadingWithError:", error);
        }
        objc_sync_exit(loading_request);
        return;
    }

    const char *mime = utf8(msg0(response, "MIMEType"));
    if (is_twitch_hls_url(url)) {
        char detail[224];
        snprintf(detail, sizeof(detail), "transport=AVAssetResourceLoader status=%ld bytes=%zu",
                 (long)imsg0(response, "statusCode"), data_length(data));
        tas_diag_log_url("HLS_RESPONSE", url, detail);
        if (imsg0(response, "statusCode") < 200 || imsg0(response, "statusCode") >= 300) {
            tas_diag_metric(TAS_DIAG_HLS_FAILURE, 1);
        }
    }
    char *text = NULL;
    id output_data = data;
    if (contains(url, ".m3u8") || (mime && contains(mime, "mpegurl"))) {
        text = copy_data_text(data);
        if (text && starts_with(text, "#EXTM3U")) {
            char *processed = process_manifest(url, text, true, loading_request, &g_loader_cancelled_key);
            output_data = data_from_bytes(processed, strlen(processed));
            free(processed);
        }
        free(text);
    }

    // Cancellation may have arrived during playlist processing.
    objc_sync_enter(loading_request);
    if (!loader_stopped(loading_request)) {
        objc_setAssociatedObject(loading_request, &g_loader_finished_key, nsstr("finished"), 1);
        id content = msg0(loading_request, "contentInformationRequest");
        if (content) {
            const char *type = contains(url, ".m3u8") ? "public.m3u-playlist" :
                               (contains(url, ".ts") ? "public.mpeg-2-transport-stream" : "public.mpeg-4");
            vmsg1(content, "setContentType:", nsstr(type));
            ((void (*)(id, SEL, long long))objc_msgSend)(content, sel_registerName("setContentLength:"), (long long)data_length(output_data));
            ((void (*)(id, SEL, BOOL))objc_msgSend)(content, sel_registerName("setByteRangeAccessSupported:"), YES);
        }
        id data_request = msg0(loading_request, "dataRequest");
        if (data_request) {
            long long requested = ((long long (*)(id, SEL))objc_msgSend)(data_request, sel_registerName("requestedOffset"));
            long long current = ((long long (*)(id, SEL))objc_msgSend)(data_request, sel_registerName("currentOffset"));
            long long offset = current > requested ? current : requested;
            NSUInteger length = data_length(output_data);
            NSInteger requested_length = imsg0(data_request, "requestedLength");
            BOOL all_to_end = ((BOOL (*)(id, SEL))objc_msgSend)(data_request, sel_registerName("requestsAllDataToEndOfResource"));
            if (offset < 0 || requested < 0 || (uint64_t)offset > length || requested_length < 0) {
                id range_error = ((id (*)(id, SEL, id, NSInteger, id))objc_msgSend)(
                    (id)objc_getClass("NSError"), sel_registerName("errorWithDomain:code:userInfo:"),
                    nsstr("NSURLErrorDomain"), -1103, nil);
                vmsg1(loading_request, "finishLoadingWithError:", range_error);
                objc_sync_exit(loading_request);
                return;
            }
            NSUInteger available = length - (NSUInteger)offset;
            NSUInteger count = available;
            if (!all_to_end) {
                uint64_t consumed = (uint64_t)(offset - requested);
                uint64_t remaining = consumed < (uint64_t)requested_length ? (uint64_t)requested_length - consumed : 0;
                if (remaining < count) count = (NSUInteger)remaining;
            }
            if (count) {
                id slice = offset == 0 && count == length ? output_data :
                    data_from_bytes(data_bytes(output_data) + (NSUInteger)offset, count);
                vmsg1(data_request, "respondWithData:", slice);
            }
        }
        msg0(loading_request, "finishLoading");
    }
    objc_sync_exit(loading_request);
}

static BOOL loader_wait(id self, SEL command, id resource_loader, id loading_request) {
    (void)self;
    (void)command;
    (void)resource_loader;
    id request = msg0(loading_request, "request");
    const char *custom_url = utf8(msg0(msg0(request, "URL"), "absoluteString"));
    if (!custom_url) return NO;
    char *url = https_scheme_url(custom_url);
    if (!url) return NO;
    if (is_twitch_hls_url(url)) {
        tas_diag_metric(TAS_DIAG_HLS_INTERCEPTED, 1);
        tas_diag_log_url("HLS_REQUEST", url, "transport=AVAssetResourceLoader");
    }

    objc_sync_enter(loading_request);
    bool already_handled = loader_stopped(loading_request) || objc_getAssociatedObject(loading_request, &g_loader_task_key) ||
        objc_getAssociatedObject(loading_request, &g_loader_processing_key);
    objc_sync_exit(loading_request);
    if (already_handled) { free(url); return YES; }

    if (TPKAdblockEnabledFast() && is_cached_ad_segment(url)) {
        tas_diag_metric(TAS_DIAG_SYNTHETIC_SEGMENT, 1);
        tas_diag_log_url("SYNTHETIC_SEGMENT", url, "transport=AVAssetResourceLoader");
        id data = blank_video_data();
        id response = http_response(url, 200, "video/mp4", data_length(data), nil);
        loader_complete(loading_request, url, data, response, nil);
        objc_release(response);
        free(url);
        return YES;
    }

    id network_request = msg0(request, "mutableCopy");
    vmsg1(network_request, "setURL:", nsurl(url));
    // Fetch the complete representation; requested offsets refer to the rewritten output.
    vmsg2(network_request, "setValue:forHTTPHeaderField:", nil, nsstr("Range"));
    vmsg2(network_request, "setValue:forHTTPHeaderField:", nsstr("1"), nsstr(TAS_INTERNAL_HEADER));

    objc_sync_enter(loading_request);
    if (loader_stopped(loading_request) || objc_getAssociatedObject(loading_request, &g_loader_task_key) ||
        objc_getAssociatedObject(loading_request, &g_loader_processing_key)) {
        objc_sync_exit(loading_request);
        objc_release(network_request);
        free(url);
        return YES;
    }
    id held = objc_retain(loading_request);
    id task = ((id (*)(id, SEL, id, id))objc_msgSend)(protocol_session(),
        sel_registerName("dataTaskWithRequest:completionHandler:"), network_request,
        (id)^(id data, id response, id error) {
            const char *mime = utf8(msg0(response, "MIMEType"));
            bool playlist = contains(url, ".m3u8") || (mime && contains(mime, "mpegurl"));
            if (playlist && !error && data && response) {
                id held_data = objc_retain(data);
                id held_response = objc_retain(response);
                vmsg1(manifest_worker_queue(), "addOperationWithBlock:", (id)^{
                    loader_complete(held, url, held_data, held_response, nil);
                    objc_release(held_data);
                    objc_release(held_response);
                    objc_release(held);
                    free(url);
                });
            } else {
                loader_complete(held, url, data, response, error);
                objc_release(held);
                free(url);
            }
        });
    if (task) {
        objc_setAssociatedObject(loading_request, &g_loader_task_key, task, 1);
        msg0(task, "resume");
    }
    objc_sync_exit(loading_request);
    objc_release(network_request);
    if (!task) {
        loader_complete(loading_request, url, nil, nil, nil);
        objc_release(held);
        free(url);
    }
    return YES;
}

static void loader_cancel(id self, SEL command, id resource_loader, id loading_request) {
    (void)self;
    (void)command;
    (void)resource_loader;
    objc_sync_enter(loading_request);
    objc_setAssociatedObject(loading_request, &g_loader_cancelled_key, nsstr("cancelled"), 1);
    id task = objc_retain(objc_getAssociatedObject(loading_request, &g_loader_task_key));
    objc_setAssociatedObject(loading_request, &g_loader_task_key, nil, 1);
    objc_sync_exit(loading_request);
    msg0(task, "cancel");
    objc_release(task);
}

static id asset_init(id self, SEL command, id url, id options) {
    const char *absolute = utf8(msg0(url, "absoluteString"));
    if (!absolute || !starts_with(absolute, "https://") || !contains(absolute, ".m3u8") ||
        !(contains(absolute, "ttvnw.net") || contains(absolute, "twitch.tv"))) {
        return ((id (*)(id, SEL, id, id))g_original_asset_init)(self, command, url, options);
    }
    if (!TPKAdblockEnabledFast()) {
        return ((id (*)(id, SEL, id, id))g_original_asset_init)(self, command, url, options);
    }
    if (master_ad_exempt(absolute)) {
        forget_channel_for_exempt_master(absolute);
        tas_diag_log_url("AD_EXEMPT_BYPASS", absolute, "subscriber_or_turbo native_asset");
        return ((id (*)(id, SEL, id, id))g_original_asset_init)(self, command, url, options);
    }
    if (!contains(absolute, "/channel/hls/") && !variant_needs_vaft(absolute))
        return ((id (*)(id, SEL, id, id))g_original_asset_init)(self, command, url, options);
    tas_diag_log_url("ASSET_INTERCEPT", absolute, "transport=AVURLAsset");
    char *custom = custom_scheme_url(absolute);
    id asset = ((id (*)(id, SEL, id, id))g_original_asset_init)(self, command, nsurl(custom), options);
    free(custom);
    if (!asset) return asset;
    id delegate = msg0((id)g_loader_class, "new");
    id loader = msg0(asset, "resourceLoader");
    dispatch_queue_t queue = dispatch_queue_create("dev.tas.hls-loader", DISPATCH_QUEUE_SERIAL);
    ((void (*)(id, SEL, id, dispatch_queue_t))objc_msgSend)(
        loader, sel_registerName("setDelegate:queue:"), delegate, queue);
    dispatch_release(queue);
    objc_setAssociatedObject(asset, &g_association_key, delegate, 1);
    objc_release(delegate);
    return asset;
}

static void add_protocol_to_configuration(id configuration) {
    if (!configuration || !g_protocol_class) return;
    id classes = msg0(configuration, "protocolClasses");
    id mutable = classes ? msg0(classes, "mutableCopy") : msg0((id)objc_getClass("NSMutableArray"), "array");
    if (!bmsg1(mutable, "containsObject:", (id)g_protocol_class)) {
        ((void (*)(id, SEL, id, NSUInteger))objc_msgSend)(
            mutable, sel_registerName("insertObject:atIndex:"), (id)g_protocol_class, 0);
    }
    vmsg1(configuration, "setProtocolClasses:", mutable);
    if (classes) objc_release(mutable);
}

static id default_configuration(id self, SEL command) {
    id result = ((id (*)(id, SEL))g_original_default_configuration)(self, command);
    add_protocol_to_configuration(result);
    return result;
}

static id ephemeral_configuration(id self, SEL command) {
    id result = ((id (*)(id, SEL))g_original_ephemeral_configuration)(self, command);
    add_protocol_to_configuration(result);
    return result;
}

static id session_with_configuration(id self, SEL command, id configuration) {
    add_protocol_to_configuration(configuration);
    return ((id (*)(id, SEL, id))g_original_session_with_configuration)(self, command, configuration);
}

static id session_with_configuration_delegate_queue(id self, SEL command, id configuration,
                                                     id delegate, id queue) {
    add_protocol_to_configuration(configuration);
    tas_diag_observe_delegate(delegate);
    return ((id (*)(id, SEL, id, id, id))g_original_session_with_configuration_delegate_queue)(
        self, command, configuration, delegate, queue);
}

static id data_task_with_request(id self, SEL command, id original) {
    id task = ((id (*)(id, SEL, id))g_original_data_task_request)(self, command, original);
    tas_diag_observe_task(task);
    return task;
}

static id data_task_with_request_completion(id self, SEL command, id original, id completion) {
    id task = ((id (*)(id, SEL, id, id))g_original_data_task_request_completion)(
        self, command, original, tas_diag_segment_completion(original, completion));
    tas_diag_observe_task(task);
    return task;
}

static void swizzle_method(Class cls, const char *selector, IMP replacement, IMP *original, bool class_method) {
    Method method = class_method ? class_getClassMethod(cls, sel_registerName(selector)) :
                                   class_getInstanceMethod(cls, sel_registerName(selector));
    if (!method) return;
    if (original) *original = method_getImplementation(method);
    method_setImplementation(method, replacement);
}

void vaft_initialize(void) {
    Class url_protocol = objc_getClass("NSURLProtocol");
    g_protocol_class = objc_allocateClassPair(url_protocol, "TASURLProtocol", 0);
    if (g_protocol_class) {
        class_addMethod(object_getClass((id)g_protocol_class), sel_registerName("canInitWithRequest:"), (IMP)protocol_can_init, "B@:@");
        class_addMethod(object_getClass((id)g_protocol_class), sel_registerName("canonicalRequestForRequest:"), (IMP)protocol_canonical_request, "@@:@");
        class_addMethod(g_protocol_class, sel_registerName("startLoading"), (IMP)protocol_start_loading, "v@:");
        class_addMethod(g_protocol_class, sel_registerName("stopLoading"), (IMP)protocol_stop_loading, "v@:");
        objc_registerClassPair(g_protocol_class);
        ((BOOL (*)(id, SEL, Class))objc_msgSend)((id)url_protocol, sel_registerName("registerClass:"), g_protocol_class);
    }

    g_loader_class = objc_allocateClassPair(objc_getClass("NSObject"), "TASAssetResourceLoaderDelegate", 0);
    if (g_loader_class) {
        class_addMethod(g_loader_class, sel_registerName("resourceLoader:shouldWaitForLoadingOfRequestedResource:"),
                        (IMP)loader_wait, "B@:@@");
        class_addMethod(g_loader_class, sel_registerName("resourceLoader:shouldWaitForRenewalOfRequestedResource:"),
                        (IMP)loader_wait, "B@:@@");
        class_addMethod(g_loader_class, sel_registerName("resourceLoader:didCancelLoadingRequest:"),
                        (IMP)loader_cancel, "v@:@@");
        objc_registerClassPair(g_loader_class);
    }

    Class asset = objc_getClass("AVURLAsset");
    swizzle_method(asset, "initWithURL:options:", (IMP)asset_init, &g_original_asset_init, false);

    Class configuration = objc_getClass("NSURLSessionConfiguration");
    swizzle_method(configuration, "defaultSessionConfiguration", (IMP)default_configuration,
                   &g_original_default_configuration, true);
    swizzle_method(configuration, "ephemeralSessionConfiguration", (IMP)ephemeral_configuration,
                   &g_original_ephemeral_configuration, true);

    Class session = objc_getClass("NSURLSession");
    swizzle_method(session, "sessionWithConfiguration:", (IMP)session_with_configuration,
                   &g_original_session_with_configuration, true);
    swizzle_method(session, "sessionWithConfiguration:delegate:delegateQueue:",
                   (IMP)session_with_configuration_delegate_queue,
                   &g_original_session_with_configuration_delegate_queue, true);
    swizzle_method(session, "dataTaskWithRequest:", (IMP)data_task_with_request,
                   &g_original_data_task_request, false);
    swizzle_method(session, "dataTaskWithRequest:completionHandler:",
                   (IMP)data_task_with_request_completion,
                   &g_original_data_task_request_completion, false);
    tas_diagnostics_initialize();
    fprintf(stderr, "[TAS] TwitchAdSolutions VAFT v24 iOS port loaded\n");
}
