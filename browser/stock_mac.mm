#include "airside/browser/stock_mac.h"

#import <AppKit/AppKit.h>

#include "base/apple/bundle_locations.h"
#include "base/strings/sys_string_conversions.h"

namespace airframe {

namespace {

void MergeIntoArgumentDomain(NSDictionary* values) {
  NSUserDefaults* defaults = NSUserDefaults.standardUserDefaults;
  NSMutableDictionary* domain =
      [[defaults volatileDomainForName:NSArgumentDomain] mutableCopy]
          ?: [NSMutableDictionary dictionary];
  [domain addEntriesFromDictionary:values];
  [defaults setVolatileDomain:domain forName:NSArgumentDomain];
}

}  // namespace

void PinStockMacDefaults() {
  MergeIntoArgumentDomain(@{
    // System Settings > Appearance as shipped: Multicolor accent, which for
    // an app without its own accent color is blue, and the highlight
    // following it.
    @"AppleAccentColor" : @4,
    @"AppleHighlightColor" : @"0.698039 0.843137 1.000000 Blue",
    @"AppleAquaColorVariant" : @1,
    // "Show scroll bars: Automatically" on a MacBook with no mouse attached:
    // overlay scroll bars.
    @"AppleShowScrollBars" : @"WhenScrolling",
    // No custom caret blink (defaults_utils.mm: AppKit's default).
    @"NSTextInsertionPointBlinkPeriodOn" : @0,
    @"NSTextInsertionPointBlinkPeriodOff" : @0,
  });
}

void FilterContinuityCamerasAsForChrome() {
  // AVFoundation maps a helper to the app it's in, so the app's id.
  NSString* app = base::apple::OuterBundle().bundleIdentifier;
  if (!app) {
    return;
  }
  MergeIntoArgumentDomain(@{@"continuityCapture.filteredApps" : @[ app ]});
}

void PinStockAppearance() {
  NSApp.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
}

void SetRendererMacRegion(const std::string& region) {
  if (region.empty()) {
    return;
  }
  NSString* locale = base::SysUTF8ToNSString(region);
  // macOS's preferred language for that region: "ja_JP" -> "ja-JP".
  NSString* language = [locale stringByReplacingOccurrencesOfString:@"_"
                                                         withString:@"-"];
  MergeIntoArgumentDomain(@{
    @"AppleLocale" : locale,
    @"AppleLanguages" : @[ language ],
  });
}

}  // namespace airframe
