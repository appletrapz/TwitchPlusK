#import <Foundation/Foundation.h>
#include <stdint.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSUInteger, TPKChannelMediaKind) {
    TPKChannelMediaKindUnknown,
    TPKChannelMediaKindLive,
    TPKChannelMediaKindReplay,
};

FOUNDATION_EXPORT NSNotificationName const TPKChannelResolverDidChangeNotification;

@interface TPKChannelContext : NSObject
@property (nonatomic, readonly) uint32_t channelID;
@property (nonatomic, copy, readonly) NSString *channelName;
@property (nonatomic, readonly) TPKChannelMediaKind mediaKind;
@end

@interface TPKChannelResolver : NSObject
+ (instancetype)sharedResolver;
@end

@class UIView;
FOUNDATION_EXPORT void TPKChannelResolverSetup(void);
FOUNDATION_EXPORT void TPKChannelResolverNoteChatView(UIView *view, BOOL replay, BOOL legacy);
FOUNDATION_EXPORT void TPKChannelResolverRefreshReplay(void);
// React Native chat joined a room (IRC ROOMSTATE). Identifies the channel when
// no player was opened, e.g. an offline channel's chat. Any thread.
FOUNDATION_EXPORT void TPKChannelResolverNoteChatRoom(NSString *login, NSString *roomID);
FOUNDATION_EXPORT TPKChannelContext * _Nullable TPKCurrentChannelContext(void);
FOUNDATION_EXPORT BOOL TPKChannelContextIsCurrent(TPKChannelContext * _Nullable context);

NS_ASSUME_NONNULL_END
