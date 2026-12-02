// Forces Twitch's React Native "Ultralight" experience (new stream page and
// chat) on iPad by rewriting one Eppo feature flag.
//
// Twitch 32.0 gates Ultralight on tablets with the Eppo flag
// "ios-ultralight-include-tablets": true only for staff and internal builds,
// false for everyone else. Eppo evaluates flags on device from a downloaded
// configuration (/flag-config/v1/config) that it also persists to disk. We
// patch both copies so that flag's catch-all allocation serves "true".

#import "System/tpK-system-tablet-ultralight.h"
#import "Core/tpK-core-manager.h"
#import <UIKit/UIKit.h>
#import <CommonCrypto/CommonDigest.h>
#import <objc/runtime.h>

NSString *const TPKForceTabletUltralightKey = @"tpk_force_tablet_ultralight";

static NSString *const kTPKTabletFlag = @"ios-ultralight-include-tablets";
static NSString *const kTPKConfigPath = @"/flag-config/v1/config";
static NSString *const kTPKHandledKey = @"TPKTabletUltralightHandled";

static void TPKTabletLog(NSString *message) {
    TPKManager *manager = TPKManager.sharedManager;
    if (manager.logsEnabled && manager.logChat)
        [manager log:@"[Chat] 🔎 Ultralight on iPad: %@", message];
}

static BOOL TPKTabletEnabled(void) {
    if (UIDevice.currentDevice.userInterfaceIdiom != UIUserInterfaceIdiomPad) return NO;
    NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
    return [defaults objectForKey:TPKForceTabletUltralightKey]
        ? [defaults boolForKey:TPKForceTabletUltralightKey] : YES;
}

#pragma mark - Config patching

// Obfuscated Eppo configs key flags by the MD5 hex of the flag name.
static NSString *TPKMD5Hex(NSString *text) {
    NSData *data = [text dataUsingEncoding:NSUTF8StringEncoding];
    unsigned char digest[CC_MD5_DIGEST_LENGTH];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    CC_MD5(data.bytes, (CC_LONG)data.length, digest);
#pragma clang diagnostic pop
    NSMutableString *hex = [NSMutableString stringWithCapacity:CC_MD5_DIGEST_LENGTH * 2];
    for (int i = 0; i < CC_MD5_DIGEST_LENGTH; i++) [hex appendFormat:@"%02x", digest[i]];
    return hex;
}

// A variation means "true" as a plain boolean or, obfuscated, base64("true").
static BOOL TPKVariationIsTrue(id value) {
    if ([value isKindOfClass:NSNumber.class]) return [value boolValue];
    if (![value isKindOfClass:NSString.class]) return NO;
    if ([value isEqualToString:@"true"]) return YES;
    NSData *decoded = [[NSData alloc] initWithBase64EncodedString:value options:0];
    NSString *text = decoded ? [[NSString alloc] initWithData:decoded encoding:NSUTF8StringEncoding] : nil;
    return [text isEqualToString:@"true"];
}

// Returns a patched copy of one flag, or nil if it is already forced / unusable.
static NSDictionary *TPKPatchedFlag(NSDictionary *flag) {
    if (![flag isKindOfClass:NSDictionary.class]) return nil;
    NSDictionary *variations = flag[@"variations"];
    if (![variations isKindOfClass:NSDictionary.class]) return nil;
    NSString *trueKey = nil;
    for (NSString *name in variations) {
        NSDictionary *variation = variations[name];
        if ([variation isKindOfClass:NSDictionary.class] && TPKVariationIsTrue(variation[@"value"])) {
            trueKey = [variation[@"key"] isKindOfClass:NSString.class] ? variation[@"key"] : name;
            break;
        }
    }
    NSArray *allocations = flag[@"allocations"];
    if (!trueKey || ![allocations isKindOfClass:NSArray.class] || !allocations.count) return nil;

    // Already patched: a single rule-less allocation serving everyone "true".
    NSDictionary *only = allocations.count == 1 ? allocations.firstObject : nil;
    NSDictionary *onlySplit = [only[@"splits"] isKindOfClass:NSArray.class] ? [only[@"splits"] firstObject] : nil;
    if (only && !only[@"rules"] && [onlySplit[@"variationKey"] isEqual:trueKey] &&
        [onlySplit[@"shards"] isKindOfClass:NSArray.class] && [onlySplit[@"shards"] count] == 0 &&
        [flag[@"enabled"] boolValue]) return nil;

    // Reuse the last (catch-all) allocation so its key/date encoding matches
    // the rest of the file, drop its rules, and send every subject to "true".
    // An empty shard list matches all subjects in Eppo's evaluator.
    NSMutableDictionary *allocation = [allocations.lastObject isKindOfClass:NSDictionary.class]
        ? [allocations.lastObject mutableCopy] : [NSMutableDictionary dictionary];
    [allocation removeObjectForKey:@"rules"];
    [allocation removeObjectForKey:@"endAt"];
    allocation[@"splits"] = @[@{@"variationKey": trueKey, @"shards": @[]}];
    allocation[@"doLog"] = @NO;
    if (!allocation[@"key"]) allocation[@"key"] = @"tpk-tablets";

    NSMutableDictionary *patched = [flag mutableCopy];
    patched[@"enabled"] = @YES;
    patched[@"allocations"] = @[allocation];
    return patched;
}

// Finds {"flags": {...}} dictionaries anywhere in the JSON (the persisted
// store may wrap the server response) and patches the tablet flag.
static BOOL TPKPatchContainer(id node, NSUInteger depth) {
    if (depth > 6) return NO;
    BOOL changed = NO;
    if ([node isKindOfClass:NSMutableDictionary.class]) {
        NSMutableDictionary *dictionary = node;
        id flags = dictionary[@"flags"];
        if ([flags isKindOfClass:NSMutableDictionary.class]) {
            for (NSString *key in @[kTPKTabletFlag, TPKMD5Hex(kTPKTabletFlag)]) {
                NSDictionary *patched = TPKPatchedFlag(flags[key]);
                if (patched) { flags[key] = patched; changed = YES; }
            }
        }
        for (id value in dictionary.allValues)
            if (value != flags) changed |= TPKPatchContainer(value, depth + 1);
    } else if ([node isKindOfClass:NSMutableArray.class]) {
        for (id value in (NSArray *)node) changed |= TPKPatchContainer(value, depth + 1);
    }
    return changed;
}

NSData *TPKTabletUltralightPatchConfig(NSData *json) {
    if (!json.length) return nil;
    id root = [NSJSONSerialization JSONObjectWithData:json
                                              options:NSJSONReadingMutableContainers
                                                error:nil];
    if (!root || !TPKPatchContainer(root, 0)) return nil;
    return [NSJSONSerialization dataWithJSONObject:root options:0 error:nil];
}

#pragma mark - Persisted configuration

// Patch Eppo's saved copy before Twitch reads it at launch.
static void TPKPatchPersistedConfigs(void) {
    NSFileManager *files = NSFileManager.defaultManager;
    NSURL *library = [files URLsForDirectory:NSLibraryDirectory inDomains:NSUserDomainMask].firstObject;
    NSDirectoryEnumerator *enumerator = [files enumeratorAtURL:library
        includingPropertiesForKeys:nil options:NSDirectoryEnumerationSkipsHiddenFiles errorHandler:nil];
    NSUInteger visited = 0, patched = 0;
    for (NSURL *url in enumerator) {
        if (++visited > 20000) break;
        NSString *name = url.lastPathComponent;
        if (![name isEqualToString:@"eppo-configuration.json"] && ![name isEqualToString:@"eppo-config.json"]) continue;
        NSData *data = [NSData dataWithContentsOfURL:url];
        NSData *updated = TPKTabletUltralightPatchConfig(data);
        if (updated && [updated writeToURL:url options:NSDataWritingAtomic error:nil]) patched++;
    }
    if (patched) TPKTabletLog([NSString stringWithFormat:@"patched %lu saved flag file(s)", (unsigned long)patched]);
}

#pragma mark - Network interception

@interface TPKTabletUltralightProtocol : NSURLProtocol
@property (nonatomic, strong) NSURLSessionDataTask *task;
@end

@implementation TPKTabletUltralightProtocol

+ (BOOL)canInitWithRequest:(NSURLRequest *)request {
    return [request.URL.path hasSuffix:kTPKConfigPath] &&
        ![NSURLProtocol propertyForKey:kTPKHandledKey inRequest:request];
}

+ (NSURLRequest *)canonicalRequestForRequest:(NSURLRequest *)request {
    return request;
}

+ (NSURLSession *)innerSession {
    static NSURLSession *session;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSURLSessionConfiguration *configuration = NSURLSessionConfiguration.ephemeralSessionConfiguration;
        configuration.protocolClasses = @[];
        session = [NSURLSession sessionWithConfiguration:configuration];
    });
    return session;
}

- (void)startLoading {
    NSMutableURLRequest *request = [self.request mutableCopy];
    [NSURLProtocol setProperty:@YES forKey:kTPKHandledKey inRequest:request];
    // Always fetch a full body: a 304 would leave nothing to patch.
    [request setValue:nil forHTTPHeaderField:@"If-None-Match"];
    [request setValue:nil forHTTPHeaderField:@"If-Modified-Since"];
    request.cachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
    __weak TPKTabletUltralightProtocol *weakSelf = self;
    self.task = [TPKTabletUltralightProtocol.innerSession dataTaskWithRequest:request
        completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
            TPKTabletUltralightProtocol *strongSelf = weakSelf;
            if (!strongSelf) return;
            id<NSURLProtocolClient> client = strongSelf.client;
            if (error || !response) {
                [client URLProtocol:strongSelf didFailWithError:error ?: [NSError errorWithDomain:NSURLErrorDomain
                    code:NSURLErrorBadServerResponse userInfo:nil]];
                return;
            }
            NSData *body = data ?: [NSData data];
            NSURLResponse *outgoing = response;
            NSHTTPURLResponse *http = [response isKindOfClass:NSHTTPURLResponse.class] ? (NSHTTPURLResponse *)response : nil;
            if (http.statusCode == 200) {
                NSData *patched = TPKTabletUltralightPatchConfig(body);
                if (patched) {
                    body = patched;
                    // The body is already decoded and now has a new length.
                    NSMutableDictionary *headers = [http.allHeaderFields mutableCopy];
                    for (NSString *name in http.allHeaderFields.allKeys) {
                        NSString *lower = name.lowercaseString;
                        if ([lower isEqualToString:@"content-length"] || [lower isEqualToString:@"content-encoding"])
                            [headers removeObjectForKey:name];
                    }
                    headers[@"Content-Length"] = [NSString stringWithFormat:@"%lu", (unsigned long)body.length];
                    outgoing = [[NSHTTPURLResponse alloc] initWithURL:http.URL statusCode:200
                                                          HTTPVersion:@"HTTP/1.1" headerFields:headers] ?: response;
                    TPKTabletLog(@"tablet flag forced in downloaded flag file — restart Twitch to apply");
                } else {
                    TPKTabletLog(@"downloaded flag file had nothing to patch");
                }
            }
            [client URLProtocol:strongSelf didReceiveResponse:outgoing cacheStoragePolicy:NSURLCacheStorageNotAllowed];
            if (body.length) [client URLProtocol:strongSelf didLoadData:body];
            [client URLProtocolDidFinishLoading:strongSelf];
        }];
    [self.task resume];
}

- (void)stopLoading {
    [self.task cancel];
    self.task = nil;
}

@end

// Sessions copy their configuration at creation, so add our protocol to
// every configuration handed to +sessionWithConfiguration:(delegate:...).
static id (*TPKOriginalSession)(id, SEL, NSURLSessionConfiguration *);
static id (*TPKOriginalSessionDelegate)(id, SEL, NSURLSessionConfiguration *, id, NSOperationQueue *);

static NSURLSessionConfiguration *TPKWithProtocol(NSURLSessionConfiguration *configuration) {
    if (!configuration || configuration.identifier ||
        [configuration.protocolClasses containsObject:TPKTabletUltralightProtocol.class]) return configuration;
    NSURLSessionConfiguration *copy = [configuration copy];
    copy.protocolClasses = [@[TPKTabletUltralightProtocol.class] arrayByAddingObjectsFromArray:copy.protocolClasses ?: @[]];
    return copy;
}

static id TPKSession(id cls, SEL selector, NSURLSessionConfiguration *configuration) {
    return TPKOriginalSession(cls, selector, TPKWithProtocol(configuration));
}

static id TPKSessionDelegate(id cls, SEL selector, NSURLSessionConfiguration *configuration,
                             id delegate, NSOperationQueue *queue) {
    return TPKOriginalSessionDelegate(cls, selector, TPKWithProtocol(configuration), delegate, queue);
}

void TPKTabletUltralightSetup(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        if (!TPKTabletEnabled()) return;
        TPKPatchPersistedConfigs();
        // Covers +[NSURLSession sharedSession] and NSURLConnection.
        [NSURLProtocol registerClass:TPKTabletUltralightProtocol.class];
        Method plain = class_getClassMethod(NSURLSession.class, @selector(sessionWithConfiguration:));
        Method withDelegate = class_getClassMethod(NSURLSession.class,
            @selector(sessionWithConfiguration:delegate:delegateQueue:));
        if (plain) TPKOriginalSession = (void *)method_setImplementation(plain, (IMP)TPKSession);
        if (withDelegate) TPKOriginalSessionDelegate = (void *)method_setImplementation(withDelegate, (IMP)TPKSessionDelegate);
    });
}
