#import "Adblock/Proxy/tpK-adblock-proxy.h"
#import "Adblock/Proxy/tpK-adblock-data.h"
#import "Adblock/Combo/tpK-adblock-combo.h"
#import "Adblock/tpK-adblock-settings.h"
#import <AVFoundation/AVFoundation.h>
#import <objc/message.h>
#import <objc/runtime.h>
#import <os/log.h>

static NSString *const TPKAdblockProxyDispatchGuard = @"tpk_adblock_proxy_dispatch";
static char TPKAdblockProxySessionAssociationKey;
static NSMutableDictionary<NSString *, NSDictionary *> *tpk_proxyLuminousCache;
static dispatch_semaphore_t tpk_proxyLuminousCacheLock;
static NSMutableDictionary<NSString *, NSDictionary *> *tpk_proxyPrefixCache;
static dispatch_semaphore_t tpk_proxyPrefixCacheLock;

static void TPKAdblockInitializeProxyLuminousCache(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        tpk_proxyLuminousCache = [NSMutableDictionary dictionary];
        tpk_proxyLuminousCacheLock = dispatch_semaphore_create(1);
        tpk_proxyPrefixCache = [NSMutableDictionary dictionary];
        tpk_proxyPrefixCacheLock = dispatch_semaphore_create(1);
    });
}

@interface TPKAdblockProxyAuthDelegate : NSObject <NSURLSessionDelegate, NSURLSessionTaskDelegate>
@property (nonatomic, weak) id<NSURLSessionDelegate> inner;
@property (nonatomic, copy) NSString *proxyUser;
@property (nonatomic, copy) NSString *proxyPassword;
@end

@implementation TPKAdblockProxyAuthDelegate

- (void)URLSession:(NSURLSession *)session
didReceiveChallenge:(NSURLAuthenticationChallenge *)challenge
 completionHandler:(void (^)(NSURLSessionAuthChallengeDisposition, NSURLCredential *))completion {
    if (challenge.protectionSpace.isProxy && self.proxyUser.length) {
        NSURLCredential *credential = [NSURLCredential credentialWithUser:self.proxyUser
            password:self.proxyPassword ?: @""
            persistence:NSURLCredentialPersistenceForSession];
        completion(NSURLSessionAuthChallengeUseCredential, credential);
        return;
    }
    if ([self.inner respondsToSelector:_cmd]) {
        [self.inner URLSession:session didReceiveChallenge:challenge completionHandler:completion];
    } else {
        completion(NSURLSessionAuthChallengePerformDefaultHandling, nil);
    }
}

- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task
didReceiveChallenge:(NSURLAuthenticationChallenge *)challenge
 completionHandler:(void (^)(NSURLSessionAuthChallengeDisposition, NSURLCredential *))completion {
    [self URLSession:session didReceiveChallenge:challenge completionHandler:completion];
}

- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error {
    id<NSURLSessionTaskDelegate> inner = (id<NSURLSessionTaskDelegate>)self.inner;
    @try {
        if ([inner respondsToSelector:_cmd]) [inner URLSession:session task:task didCompleteWithError:error];
    } @finally {
        // Only retire the dedicated session associated with this one-shot task.
        if (objc_getAssociatedObject(task, &TPKAdblockProxySessionAssociationKey) == session) {
            objc_setAssociatedObject(task, &TPKAdblockProxySessionAssociationKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
            [session finishTasksAndInvalidate];
        }
    }
}

- (BOOL)respondsToSelector:(SEL)selector {
    return [super respondsToSelector:selector] || [self.inner respondsToSelector:selector];
}

- (id)forwardingTargetForSelector:(SEL)selector {
    return [self.inner respondsToSelector:selector] ? self.inner : nil;
}

@end

BOOL TPKAdblockIsAdHost(NSString *host) {
    if (!host.length) return NO;
    static NSSet *exact;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        exact = [NSSet setWithObjects:@"edge.ads.twitch.tv",
            @"secure-sts-prod.imrworldwide.com", nil];
    });
    if ([exact containsObject:host]) return YES;
    return [host isEqualToString:@"amazon-adsystem.com"] ||
           [host hasSuffix:@".amazon-adsystem.com"];
}

BOOL TPKAdblockIsPlaylistHost(NSString *host) {
    if (!host.length) return NO;
    return [host isEqualToString:@"usher.ttvnw.net"] ||
           [host isEqualToString:@"playlist.ttvnw.net"] ||
           [host hasSuffix:@".playlist.ttvnw.net"] ||
           [host hasSuffix:@".hls.ttvnw.net"];
}

BOOL TPKAdblockIsMasterPlaylistHost(NSString *host) {
    return [host isEqualToString:@"usher.ttvnw.net"];
}

static BOOL TPKAdblockIsActivelyCasting(void) {
    Class contextClass = objc_getClass("GCKCastContext");
    if (!contextClass) return NO;
    SEL initializedSelector = @selector(isSharedInstanceInitialized);
    if ([contextClass respondsToSelector:initializedSelector] &&
        !((BOOL (*)(id, SEL))objc_msgSend)(contextClass, initializedSelector)) return NO;
    if (![contextClass respondsToSelector:@selector(sharedInstance)]) return NO;
    id context = ((id (*)(id, SEL))objc_msgSend)(contextClass, @selector(sharedInstance));
    if (![context respondsToSelector:@selector(sessionManager)]) return NO;
    id manager = ((id (*)(id, SEL))objc_msgSend)(context, @selector(sessionManager));
    if (![manager respondsToSelector:@selector(currentCastSession)]) return NO;
    id castSession = ((id (*)(id, SEL))objc_msgSend)(manager, @selector(currentCastSession));
    if (![castSession respondsToSelector:@selector(remoteMediaClient)]) return NO;
    id client = ((id (*)(id, SEL))objc_msgSend)(castSession, @selector(remoteMediaClient));
    if (![client respondsToSelector:@selector(mediaStatus)]) return NO;
    id status = ((id (*)(id, SEL))objc_msgSend)(client, @selector(mediaStatus));
    if (!status) return NO;
    if (![status respondsToSelector:@selector(playerState)]) return YES;
    NSInteger state = ((NSInteger (*)(id, SEL))objc_msgSend)(status, @selector(playerState));
    return state != 0 && state != 1;
}

static BOOL TPKAdblockIsAirPlaying(void) {
    AVAudioSession *audioSession = AVAudioSession.sharedInstance;
    for (AVAudioSessionPortDescription *output in audioSession.currentRoute.outputs)
        if ([output.portType isEqualToString:AVAudioSessionPortAirPlay]) return YES;
    return NO;
}

BOOL TPKAdblockIsExternalPlayback(void) {
    BOOL cast = TPKAdblockIsActivelyCasting();
    BOOL airPlay = cast ? NO : TPKAdblockIsAirPlaying();
    if (cast || airPlay) {
        os_log(OS_LOG_DEFAULT,
            "[TPK-Adblock] external playback (cast=%d airplay=%d), proxy bypassed",
            cast, airPlay);
    }
    return cast || airPlay;
}

BOOL TPKAdblockIsInternalProxyDispatch(void) {
    return [[NSThread.currentThread.threadDictionary
             objectForKey:TPKAdblockProxyDispatchGuard] boolValue];
}

NSString *TPKAdblockBasicAuthHeader(NSURL *url) {
    if (!url.user.length) return nil;
    NSString *raw = [NSString stringWithFormat:@"%@:%@", url.user, url.password ?: @""];
    NSData *data = [raw dataUsingEncoding:NSUTF8StringEncoding];
    return [NSString stringWithFormat:@"Basic %@",
            [data base64EncodedStringWithOptions:0]];
}

void TPKAdblockInvalidateProxyDetectionCache(void) {
    TPKAdblockInitializeProxyLuminousCache();
    dispatch_semaphore_wait(tpk_proxyLuminousCacheLock, DISPATCH_TIME_FOREVER);
    [tpk_proxyLuminousCache removeAllObjects];
    dispatch_semaphore_signal(tpk_proxyLuminousCacheLock);
    dispatch_semaphore_wait(tpk_proxyPrefixCacheLock, DISPATCH_TIME_FOREVER);
    [tpk_proxyPrefixCache removeAllObjects];
    dispatch_semaphore_signal(tpk_proxyPrefixCacheLock);
}

static NSString *TPKAdblockProxyCacheKey(NSURL *url) {
    return url.absoluteString ?: @"";
}

// Negative and failed detections expire; requests never wait for a probe.
static const NSTimeInterval kTPKProxyNegativeCacheTTL = 60.0;

static BOOL TPKAdblockProbeCapability(NSURL *proxyURL, BOOL prefix) {
    if (!proxyURL.host.length) return NO;
    TPKAdblockInitializeProxyLuminousCache();
    NSMutableDictionary *cache = prefix ? tpk_proxyPrefixCache : tpk_proxyLuminousCache;
    dispatch_semaphore_t lock = prefix ? tpk_proxyPrefixCacheLock : tpk_proxyLuminousCacheLock;
    NSString *key = TPKAdblockProxyCacheKey(proxyURL);
    NSString *host = proxyURL.host.lowercaseString;
    // Built-in endpoints have a known protocol. Custom endpoints retain the
    // existing CONNECT/direct fallback while their first probe is pending.
    BOOL assumed = prefix
        ? [@[@"proxy4.rte.net.ru", @"proxy5.rte.net.ru", @"proxy6.rte.net.ru", @"proxy7.rte.net.ru"] containsObject:host]
        : [@[@"eu.luminous.dev", @"eu2.luminous.dev"] containsObject:host];
    dispatch_semaphore_wait(lock, DISPATCH_TIME_FOREVER);
    NSDictionary *entry = cache[key];
    if (entry) {
        BOOL pending = [entry[@"pending"] boolValue];
        BOOL value = [entry[@"v"] boolValue];
        if (pending || value || CFAbsoluteTimeGetCurrent() - [entry[@"t"] doubleValue] < kTPKProxyNegativeCacheTTL) {
            dispatch_semaphore_signal(lock);
            return value;
        }
    }
    // Use entry identity so a late completion cannot restore an invalidated cache.
    NSDictionary *ticket = @{@"pending": @YES, @"v": @(assumed), @"t": @(CFAbsoluteTimeGetCurrent())};
    cache[key] = ticket;
    dispatch_semaphore_signal(lock);

    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        NSURL *probeURL;
        if (prefix) {
            NSString *base = proxyURL.absoluteString ?: @"";
            if (![base hasSuffix:@"/"]) base = [base stringByAppendingString:@"/"];
            probeURL = [NSURL URLWithString:[base stringByAppendingString:@"https://google.com"]];
        } else {
            probeURL = [proxyURL URLByAppendingPathComponent:@"ping"];
        }
        void (^finish)(BOOL) = ^(BOOL value) {
            dispatch_semaphore_wait(lock, DISPATCH_TIME_FOREVER);
            if (cache[key] == ticket)
                cache[key] = @{@"v": @(value), @"t": @(CFAbsoluteTimeGetCurrent())};
            dispatch_semaphore_signal(lock);
        };
        if (!probeURL) { finish(NO); return; }
        NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:probeURL];
        request.timeoutInterval = 3.0;
        request.cachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
        NSString *authorization = TPKAdblockBasicAuthHeader(proxyURL);
        if (authorization) [request setValue:authorization forHTTPHeaderField:@"Authorization"];
        NSURLSessionConfiguration *config = NSURLSessionConfiguration.ephemeralSessionConfiguration;
        config.timeoutIntervalForRequest = 3.0;
        config.timeoutIntervalForResource = 4.0;
        config.URLCredentialStorage = nil;
        NSURLSession *session = [NSURLSession sessionWithConfiguration:config];
        NSURLSessionDataTask *task = [session dataTaskWithRequest:request
            completionHandler:^(__unused NSData *data, NSURLResponse *response, NSError *error) {
                NSInteger status = [response isKindOfClass:NSHTTPURLResponse.class]
                    ? ((NSHTTPURLResponse *)response).statusCode : -1;
                finish(!error && (prefix ? status >= 200 && status < 300 : status == 200));
                [session finishTasksAndInvalidate];
            }];
        if (task) [task resume];
        else { finish(NO); [session invalidateAndCancel]; }
    });
    return assumed;
}

static BOOL TPKAdblockProxyIsLuminousV1(NSURL *proxyURL) {
    return TPKAdblockProbeCapability(proxyURL, NO);
}

BOOL TPKAdblockProxyIsPrefixStyle(NSURL *proxyURL) {
    return TPKAdblockProbeCapability(proxyURL, YES);
}

static NSURL *TPKAdblockRewriteURLThroughPrefixProxy(NSURL *URL, NSURL *proxyURL) {
    NSString *original = URL.absoluteString;
    if (!original.length) return URL;
    NSString *base = proxyURL.absoluteString ?: @"";
    if (!base.length) return URL;
    if (![base hasSuffix:@"/"]) base = [base stringByAppendingString:@"/"];

    if ([original hasPrefix:base]) return URL;
    NSString *result = [base stringByAppendingString:original];
    // Never forward a reusable Twitch account credential to an external proxy.
    return [NSURL URLWithString:result] ?: URL;
}

NSURL *TPKAdblockRewriteURLThroughProxy(NSURL *URL, NSURL *proxyURL) {
    if (TPKAdblockProxyIsLuminousV1(proxyURL)) {
        NSArray<NSString *> *path = URL.path.pathComponents;
        if (path.count < 2) return URL;
        BOOL vod = [path[1] isEqualToString:@"vod"];
        NSString *playlistID = URL.lastPathComponent.stringByDeletingPathExtension;
        NSString *query = URL.query ?: @"";
        if (!vod && query.length) {
            NSURLComponents *components = [NSURLComponents new];
            components.percentEncodedQuery = query;
            NSMutableArray<NSURLQueryItem *> *items = components.queryItems.mutableCopy
                ?: [NSMutableArray array];
            [items filterUsingPredicate:[NSPredicate predicateWithBlock:
                ^BOOL(NSURLQueryItem *item, __unused NSDictionary *bindings) {
                    return ![item.name isEqualToString:@"token"] &&
                           ![item.name isEqualToString:@"sig"];
                }]];
            components.queryItems = items.count ? items : nil;
            query = components.percentEncodedQuery ?: @"";
        }
        NSString *fragment = query.length
            ? [NSString stringWithFormat:@"%@.m3u8?%@", playlistID, query]
            : [NSString stringWithFormat:@"%@.m3u8", playlistID];
        NSMutableCharacterSet *allowed = NSCharacterSet.alphanumericCharacterSet.mutableCopy;
        [allowed addCharactersInString:@"-_.~"];
        NSString *encoded = [fragment stringByAddingPercentEncodingWithAllowedCharacters:allowed];
        NSString *base = proxyURL.absoluteString;
        if (![base hasSuffix:@"/"]) base = [base stringByAppendingString:@"/"];
        NSString *result = [NSString stringWithFormat:@"%@%@/%@", base,
                            vod ? @"vod" : @"playlist", encoded];
        return [NSURL URLWithString:result] ?: URL;
    }

    if (TPKAdblockProxyIsPrefixStyle(proxyURL)) {
        return TPKAdblockRewriteURLThroughPrefixProxy(URL, proxyURL);
    }
    return URL;
}

static NSDictionary *TPKAdblockParseProxyAddress(NSString *address) {
    NSURL *url = TPKAdblockNormalizedProxyURL(address);
    if (!url) return nil;
    return @{
        @"host": url.host,
        @"port": url.port ?: @8080,
        @"user": url.user ?: @"",
        @"password": url.password ?: @"",
    };
}

NSURLSession *TPKAdblockProxySession(NSURLSession *session, NSString *address) {
    NSDictionary *proxy = TPKAdblockParseProxyAddress(address);
    NSURLSessionConfiguration *configuration = session.configuration.copy
        ?: NSURLSessionConfiguration.ephemeralSessionConfiguration;
    if (proxy) {
        configuration.connectionProxyDictionary = @{
            @"HTTPEnable": @YES, @"HTTPProxy": proxy[@"host"],
            @"HTTPPort": proxy[@"port"], @"HTTPSEnable": @YES,
            @"HTTPSProxy": proxy[@"host"], @"HTTPSPort": proxy[@"port"],
        };
    }
    TPKAdblockProxyAuthDelegate *delegate = [TPKAdblockProxyAuthDelegate new];
    delegate.inner = session.delegate;
    delegate.proxyUser = proxy[@"user"];
    delegate.proxyPassword = proxy[@"password"];
    return [NSURLSession sessionWithConfiguration:configuration delegate:delegate
        delegateQueue:session.delegateQueue ?: [NSOperationQueue new]];
}

static NSArray<NSString *> *TPKAdblockProxyEffectiveAddressesForMethod(void) {
    if (TPKAdblockActiveMethod() == TPKAdblockMethodProxyPlusLocal) {
        return TPKAdblockComboProxyEffectiveAddresses();
    }
    return TPKAdblockEffectiveProxyAddresses();
}

NSURLRequest *TPKAdblockPrepareRequest(NSURLRequest *request, BOOL *blocked) {
    if (blocked) *blocked = NO;

    if (!request || !TPKAdblockIsEnabled() || TPKAdblockIsInternalProxyDispatch())
        return request;
    if (TPKAdblockIsAdHost(request.URL.host)) {
        if (blocked) *blocked = YES;
        return request;
    }

    NSString *host = request.URL.host.lowercaseString;
    BOOL isGQLRequest = [host isEqualToString:@"gql.twitch.tv"];
    BOOL isMasterPlaylistRequest = TPKAdblockIsMasterPlaylistHost(host);
    // Limiter le proxy à GraphQL et aux manifestes maîtres.
    if (!isGQLRequest && !isMasterPlaylistRequest) return request;

    NSMutableURLRequest *prepared = request.mutableCopy;
    NSData *body = TPKAdblockTransformRequestData(request.HTTPBody, request);
    if (body != request.HTTPBody) prepared.HTTPBody = body;
    if (!TPKAdblockProxyIsEnabled() ||
        TPKAdblockActiveMethod() == TPKAdblockMethodLocalVaft ||
        !TPKAdblockIsMasterPlaylistHost(prepared.URL.host) ||
        TPKAdblockUserIsAdExempt(prepared.URL.query) ||
        TPKAdblockIsExternalPlayback()) return prepared;
    for (NSString *address in TPKAdblockProxyEffectiveAddressesForMethod()) {
        NSURL *proxyURL = TPKAdblockNormalizedProxyURL(address);
        if (!proxyURL) continue;
        NSURL *rewritten = TPKAdblockRewriteURLThroughProxy(prepared.URL, proxyURL);
        if (![rewritten isEqual:prepared.URL]) {
            // A different origin must not inherit the Twitch account's
            // credentials. Proxy Basic authentication is configured separately.
            if ([prepared.URL.host caseInsensitiveCompare:rewritten.host] != NSOrderedSame ||
                ![prepared.URL.scheme isEqualToString:rewritten.scheme] ||
                ![(prepared.URL.port ?: ([prepared.URL.scheme isEqualToString:@"https"] ? @443 : @80))
                   isEqual:(rewritten.port ?: ([rewritten.scheme isEqualToString:@"https"] ? @443 : @80))]) {
                [prepared setValue:nil forHTTPHeaderField:@"Authorization"];
                [prepared setValue:nil forHTTPHeaderField:@"Cookie"];
                prepared.HTTPShouldHandleCookies = NO;
            }
            prepared.URL = rewritten;
            NSString *authorization = TPKAdblockBasicAuthHeader(proxyURL);
            if (authorization)
                [prepared setValue:authorization forHTTPHeaderField:@"Authorization"];
            os_log(OS_LOG_DEFAULT,
                "[TPK-Adblock] master playlist rewritten through %{public}@",
                proxyURL.host ?: @"?");
            break;
        }
    }
    return prepared;
}

static NSURLSession *TPKAdblockConnectProxySessionIfNeeded(
    NSURLSession *session, NSURLRequest *request) {
    if (!TPKAdblockIsEnabled() || !TPKAdblockProxyIsEnabled() ||
        TPKAdblockActiveMethod() == TPKAdblockMethodLocalVaft ||
        !TPKAdblockIsMasterPlaylistHost(request.URL.host) ||
        TPKAdblockUserIsAdExempt(request.URL.query) ||
        TPKAdblockIsExternalPlayback()) return nil;
    NSString *address = nil;
    for (NSString *candidate in TPKAdblockProxyEffectiveAddressesForMethod()) {
        if (TPKAdblockNormalizedProxyURL(candidate)) {
            address = candidate;
            break;
        }
    }
    return address ? TPKAdblockProxySession(session, address) : nil;
}

NSURLSessionDataTask *TPKAdblockCreateConnectTaskIfNeeded(
    NSURLSession *session, NSURLRequest *request) {
    NSURLSession *proxySession = TPKAdblockConnectProxySessionIfNeeded(session, request);
    if (!proxySession) return nil;
    NSMutableDictionary *threadDictionary = NSThread.currentThread.threadDictionary;
    threadDictionary[TPKAdblockProxyDispatchGuard] = @YES;

    NSMutableURLRequest *tunneled = request.mutableCopy;
    // Empêcher VAFT de réintercepter la requête et de contourner le proxy.
    [tunneled setValue:@"1" forHTTPHeaderField:@"X-TAS-Internal"];
    NSURLSessionDataTask *task = [proxySession dataTaskWithRequest:tunneled];
    [threadDictionary removeObjectForKey:TPKAdblockProxyDispatchGuard];
    if (task) {
        objc_setAssociatedObject(task, &TPKAdblockProxySessionAssociationKey,
            proxySession, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        os_log(OS_LOG_DEFAULT, "[TPK-Adblock] master playlist routed via HTTP CONNECT");
    }
    if (!task) [proxySession invalidateAndCancel];
    return task;
}

NSURLSessionDataTask *TPKAdblockCreateConnectTaskWithCompletionIfNeeded(
    NSURLSession *session, NSURLRequest *request,
    void (^completion)(NSData *, NSURLResponse *, NSError *)) {
    NSURLSession *proxySession = TPKAdblockConnectProxySessionIfNeeded(session, request);
    if (!proxySession) return nil;
    NSMutableDictionary *threadDictionary = NSThread.currentThread.threadDictionary;
    threadDictionary[TPKAdblockProxyDispatchGuard] = @YES;
    NSMutableURLRequest *tunneled = request.mutableCopy;
    // Empêcher VAFT de réintercepter la requête et de contourner le proxy.
    [tunneled setValue:@"1" forHTTPHeaderField:@"X-TAS-Internal"];
    void (^handler)(NSData *, NSURLResponse *, NSError *) = nil;
    if (completion) {
        handler = ^(NSData *data, NSURLResponse *response, NSError *error) {
            @try { completion(data, response, error); }
            @finally { [proxySession finishTasksAndInvalidate]; }
        };
    }
    NSURLSessionDataTask *task = [proxySession dataTaskWithRequest:tunneled completionHandler:handler];
    [threadDictionary removeObjectForKey:TPKAdblockProxyDispatchGuard];
    if (task) {
        objc_setAssociatedObject(task, &TPKAdblockProxySessionAssociationKey,
            proxySession, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        os_log(OS_LOG_DEFAULT,
            "[TPK-Adblock] master playlist routed via HTTP CONNECT (completion)");
    }
    if (!task) [proxySession invalidateAndCancel];
    return task;
}
