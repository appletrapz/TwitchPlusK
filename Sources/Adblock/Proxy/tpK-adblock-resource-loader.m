#import "Adblock/Proxy/tpK-adblock-resource-loader.h"
#import "Adblock/Proxy/tpK-adblock-proxy.h"
#import "Adblock/tpK-adblock-settings.h"
#import <objc/runtime.h>

static char loadingTaskKey, loadingFinishedKey;

@interface TPKAdblockResourceLoader ()
@property (nonatomic, strong) NSURLSession *proxySession;
@property (nonatomic, copy) NSString *sessionAddress;
@end

@implementation TPKAdblockResourceLoader

+ (instancetype)sharedLoader {
    static TPKAdblockResourceLoader *loader;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        loader = [TPKAdblockResourceLoader new];
        [NSNotificationCenter.defaultCenter addObserver:loader selector:@selector(runtimeChanged:)
            name:TPKAdblockRuntimeStateDidChangeNotification object:nil];
    });
    return loader;
}

- (void)runtimeChanged:(NSNotification *)note {
    (void)note;
    if (TPKAdblockEnabledFast()) return;
    @synchronized (self) {
        [self.proxySession finishTasksAndInvalidate];
        self.proxySession = nil;
        self.sessionAddress = nil;
    }
}

- (BOOL)handleLoadingRequest:(AVAssetResourceLoadingRequest *)loadingRequest {
    NSURL *URL = loadingRequest.request.URL;
    if (![URL.scheme isEqualToString:@"tpk-adblock"]) return NO;
    NSURLComponents *components = [NSURLComponents componentsWithURL:URL resolvingAgainstBaseURL:YES];
    components.scheme = @"https";
    NSMutableURLRequest *request = loadingRequest.request.mutableCopy;
    request.URL = components.URL;
    // This loader delivers complete resources and slices locally when requested.
    [request setValue:nil forHTTPHeaderField:@"Range"];
    NSString *address = TPKAdblockEnabledFast() ? TPKAdblockEffectiveProxyAddresses().firstObject : nil;

    @synchronized (loadingRequest) {
        if (objc_getAssociatedObject(loadingRequest, &loadingFinishedKey) ||
            objc_getAssociatedObject(loadingRequest, &loadingTaskKey)) return YES;
        if (!request.URL) {
            [loadingRequest finishLoadingWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorBadURL userInfo:nil]];
            return YES;
        }
        NSURLSessionDataTask *task;
        @synchronized (self) {
            if (!self.proxySession || ![self.sessionAddress isEqualToString:address ?: @""]) {
                [self.proxySession finishTasksAndInvalidate];
                NSURLSession *base = [NSURLSession sessionWithConfiguration:NSURLSessionConfiguration.ephemeralSessionConfiguration];
                self.proxySession = address.length ? TPKAdblockProxySession(base, address) : base;
                if (address.length) [base finishTasksAndInvalidate];
                self.sessionAddress = address ?: @"";
            }
            task = [self.proxySession dataTaskWithRequest:request completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
                @synchronized (loadingRequest) {
                    if (objc_getAssociatedObject(loadingRequest, &loadingFinishedKey)) return;
                    objc_setAssociatedObject(loadingRequest, &loadingFinishedKey, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
                    objc_setAssociatedObject(loadingRequest, &loadingTaskKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
                    NSInteger status = [response isKindOfClass:NSHTTPURLResponse.class] ? [(NSHTTPURLResponse *)response statusCode] : 0;
                    if (error || !data || status < 200 || status >= 300 || status == 206) {
                        [loadingRequest finishLoadingWithError:error ?: [NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorBadServerResponse userInfo:nil]];
                        return;
                    }
                    AVAssetResourceLoadingContentInformationRequest *information = loadingRequest.contentInformationRequest;
                    information.contentType = [request.URL.pathExtension.lowercaseString isEqualToString:@"m3u8"] ? @"public.m3u-playlist" :
                        [request.URL.pathExtension.lowercaseString isEqualToString:@"ts"] ? @"public.mpeg-2-transport-stream" : AVFileTypeMPEG4;
                    information.contentLength = data.length;
                    information.byteRangeAccessSupported = YES;
                    AVAssetResourceLoadingDataRequest *wanted = loadingRequest.dataRequest;
                    if (wanted) {
                        long long start = MAX(wanted.requestedOffset, wanted.currentOffset);
                        if (start < 0 || wanted.requestedOffset < 0 || (unsigned long long)start > data.length || wanted.requestedLength < 0) {
                            [loadingRequest finishLoadingWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorDataLengthExceedsMaximum userInfo:nil]];
                            return;
                        }
                        NSUInteger count = data.length - (NSUInteger)start;
                        if (!wanted.requestsAllDataToEndOfResource) {
                            unsigned long long consumed = start - wanted.requestedOffset;
                            unsigned long long remaining = consumed < (unsigned long long)wanted.requestedLength ? wanted.requestedLength - consumed : 0;
                            count = (NSUInteger)MIN((unsigned long long)count, remaining);
                        }
                        if (count) [wanted respondWithData:start == 0 && count == data.length ? data : [data subdataWithRange:NSMakeRange((NSUInteger)start, count)]];
                    }
                    [loadingRequest finishLoading];
                }
            }];
        }
        if (!task) {
            [loadingRequest finishLoadingWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorUnknown userInfo:nil]];
            return YES;
        }
        objc_setAssociatedObject(loadingRequest, &loadingTaskKey, task, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        [task resume];
    }
    return YES;
}

- (void)resourceLoader:(AVAssetResourceLoader *)resourceLoader
didCancelLoadingRequest:(AVAssetResourceLoadingRequest *)loadingRequest {
    NSURLSessionDataTask *task;
    @synchronized (loadingRequest) {
        objc_setAssociatedObject(loadingRequest, &loadingFinishedKey, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        task = objc_getAssociatedObject(loadingRequest, &loadingTaskKey);
        objc_setAssociatedObject(loadingRequest, &loadingTaskKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    [task cancel];
}

- (BOOL)resourceLoader:(AVAssetResourceLoader *)resourceLoader
shouldWaitForLoadingOfRequestedResource:(AVAssetResourceLoadingRequest *)loadingRequest {
    return [self handleLoadingRequest:loadingRequest];
}

- (BOOL)resourceLoader:(AVAssetResourceLoader *)resourceLoader
shouldWaitForRenewalOfRequestedResource:(AVAssetResourceRenewalRequest *)renewalRequest {
    return [self handleLoadingRequest:renewalRequest];
}

@end
