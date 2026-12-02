#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

// iPad only: makes Twitch's Eppo flag "ios-ultralight-include-tablets" resolve
// to true, so the iPad gets the same React Native ("Ultralight") stream page
// and chat as the iPhone. Twitch normally limits it to staff on tablets.
// Controlled by the NSUserDefaults key below (default ON on iPad).
FOUNDATION_EXPORT NSString *const TPKForceTabletUltralightKey;

// Call from the tweak constructor, before Twitch creates its Eppo client.
void TPKTabletUltralightSetup(void);

// Exposed for testing: returns patched config JSON, or nil if unchanged.
NSData *_Nullable TPKTabletUltralightPatchConfig(NSData *json);

NS_ASSUME_NONNULL_END
