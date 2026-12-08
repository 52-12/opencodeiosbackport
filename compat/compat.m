#import <UIKit/UIKit.h>

// Empty stub classes for iOS 18/26 UIKit classes that do not exist on
// iOS 16.1. The app force-weak-imports _OBJC_CLASS_$_<name>, so these
// exports keep it from binding null.
//
// UITab, UITextLoupeSession, UITextSelectionDisplayInteraction and
// UIViewControllerTransition are already declared by the iOS 18.5 SDK
// headers used on the macOS runner; attempting to redeclare them there is
// a hard error (duplicate interface). Only stub them when building
// against a pre-18 SDK (the on-device iPhoneOS.sdk). Runner builds
// against 18.5+ therefore omit those four exports (weak imports bind
// null, which the app already tolerates at load time).

@interface UIGlassEffect : UIVisualEffect @end
@implementation UIGlassEffect @end

@interface UIScrollEdgeEffectStyle : NSObject @end
@implementation UIScrollEdgeEffectStyle @end

@interface UIScrollEdgeElementContainerInteraction : NSObject @end
@implementation UIScrollEdgeElementContainerInteraction @end

#if __IPHONE_OS_VERSION_MAX_ALLOWED < 180000
@interface UITab : NSObject @end
@implementation UITab @end

@interface UITextLoupeSession : NSObject @end
@implementation UITextLoupeSession @end

@interface UITextSelectionDisplayInteraction : NSObject @end
@implementation UITextSelectionDisplayInteraction @end

@interface UIViewControllerTransition : NSObject @end
@implementation UIViewControllerTransition @end
#endif
