#import "tewaza/browser/agent_overlay_mac.h"

#import <QuartzCore/QuartzCore.h>

#include "base/apple/foundation_util.h"
#include "tewaza/app/paths_mac.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

NSString* const kGlowStyleDidChange = @"TewazaGlowStyleDidChange";

NSColor* ColorFromHex(NSString* hex) {
  NSString* digits = [hex stringByTrimmingCharactersInSet:
                              [NSCharacterSet characterSetWithCharactersInString:@"# "]];
  unsigned value = 0;
  if (digits.length != 6 || ![[NSScanner scannerWithString:digits] scanHexInt:&value]) {
    return nil;
  }
  return [NSColor colorWithSRGBRed:((value >> 16) & 0xFF) / 255.0
                             green:((value >> 8) & 0xFF) / 255.0
                              blue:(value & 0xFF) / 255.0
                             alpha:1];
}

// Gradient stops at random places (in order), so the colors drift along the
// edge the way Siri's do.
NSArray<NSNumber*>* RandomStops(NSUInteger count) {
  NSMutableArray<NSNumber*>* stops = [NSMutableArray array];
  for (NSUInteger i = 0; i < count; ++i) {
    [stops addObject:@(drand48())];
  }
  [stops sortUsingSelector:@selector(compare:)];
  stops[0] = @0;
  stops[count - 1] = @1;
  return stops;
}

}  // namespace

// The glow's look: Apple Intelligence's edge light, as a conic sweep of
// colors seen through strokes of the edge, each blurred more than the last
// (after the open-source recreations, e.g. github.com/Livsy90/IntelligenceGlow,
// MIT). The defaults below; <Tewaza home>/glow.json overrides any of them
// and is read again whenever it changes, so every tab window follows it
// (the GlowTuner app writes it):
//   {"bands": [{"width": 3, "blur": 0, "opacity": 1}, ...],
//    "colors": ["#FF8C42", ...], "drift_seconds": 2.5, "turn_seconds": 30,
//    "corner_radius": 12, "opacity": 1}
@interface TewazaGlowStyle : NSObject
@property(nonatomic, copy) NSArray<NSDictionary<NSString*, NSNumber*>*>* bands;
@property(nonatomic, copy) NSArray<NSColor*>* colors;
@property(nonatomic) double driftSeconds;
@property(nonatomic) double turnSeconds;
@property(nonatomic) CGFloat cornerRadius;
@property(nonatomic) CGFloat opacity;
+ (TewazaGlowStyle*)current;
@end

@implementation TewazaGlowStyle

@synthesize bands = _bands;
@synthesize colors = _colors;
@synthesize driftSeconds = _driftSeconds;
@synthesize turnSeconds = _turnSeconds;
@synthesize cornerRadius = _cornerRadius;
@synthesize opacity = _opacity;

+ (TewazaGlowStyle*)defaults {
  TewazaGlowStyle* style = [[TewazaGlowStyle alloc] init];
  style.bands = @[
    @{@"width" : @3, @"blur" : @0, @"opacity" : @1.0},     // the bright rim
    @{@"width" : @7, @"blur" : @5, @"opacity" : @0.9},
    @{@"width" : @15, @"blur" : @12, @"opacity" : @0.75},
    @{@"width" : @28, @"blur" : @24, @"opacity" : @0.5},
    @{@"width" : @46, @"blur" : @38, @"opacity" : @0.28},  // the bloom
  ];
  // Siri's edge light: saturated, warm to cool and back.
  style.colors = @[
    ColorFromHex(@"FF8C42"), ColorFromHex(@"FF4FB4"), ColorFromHex(@"B55BFF"),
    ColorFromHex(@"4D7CFF"), ColorFromHex(@"3ED6FF"), ColorFromHex(@"FF5FA2"),
  ];
  style.driftSeconds = 8.65;
  style.turnSeconds = 30;
  style.cornerRadius = 0;
  style.opacity = 0.5;
  return style;
}

+ (NSString*)path {
  return [base::apple::FilePathToNSString(tewaza::GetHomeDir())
      stringByAppendingPathComponent:@"glow.json"];
}

+ (TewazaGlowStyle*)fromFile {
  TewazaGlowStyle* style = [self defaults];
  NSData* data = [NSData dataWithContentsOfFile:[self path]];
  NSDictionary* json = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil]
                            : nil;
  if (![json isKindOfClass:[NSDictionary class]]) {
    return style;
  }
  NSMutableArray* bands = [NSMutableArray array];
  for (NSDictionary* band in json[@"bands"]) {
    if ([band isKindOfClass:[NSDictionary class]] &&
        [band[@"width"] isKindOfClass:[NSNumber class]]) {
      [bands addObject:@{
        @"width" : band[@"width"],
        @"blur" : [band[@"blur"] isKindOfClass:[NSNumber class]] ? band[@"blur"] : @0,
        @"opacity" : [band[@"opacity"] isKindOfClass:[NSNumber class]] ? band[@"opacity"] : @1,
      }];
    }
  }
  if (bands.count) {
    style.bands = bands;
  }
  NSMutableArray* colors = [NSMutableArray array];
  for (NSString* hex in json[@"colors"]) {
    if ([hex isKindOfClass:[NSString class]] && ColorFromHex(hex)) {
      [colors addObject:ColorFromHex(hex)];
    }
  }
  if (colors.count >= 2) {
    style.colors = colors;
  }
  auto number = ^(NSString* key, double fallback) {
    id value = json[key];
    return [value isKindOfClass:[NSNumber class]] ? [value doubleValue] : fallback;
  };
  style.driftSeconds = std::max(0.2, number(@"drift_seconds", style.driftSeconds));
  style.turnSeconds = std::max(1.0, number(@"turn_seconds", style.turnSeconds));
  style.cornerRadius = std::max(0.0, number(@"corner_radius", style.cornerRadius));
  style.opacity = std::clamp(number(@"opacity", style.opacity), 0.0, 1.0);
  return style;
}

static TewazaGlowStyle* g_current;
static NSDate* g_modified;

+ (TewazaGlowStyle*)current {
  if (!g_current) {
    g_current = [self fromFile];
    g_modified = [self modified];
    // Twice a second: has glow.json changed?
    [NSTimer scheduledTimerWithTimeInterval:0.5
                                    repeats:YES
                                      block:^(NSTimer*) {
                                        NSDate* modified = [TewazaGlowStyle modified];
                                        if (modified == g_modified ||
                                            [modified isEqualToDate:g_modified]) {
                                          return;
                                        }
                                        g_modified = modified;
                                        g_current = [TewazaGlowStyle fromFile];
                                        [NSNotificationCenter.defaultCenter
                                            postNotificationName:kGlowStyleDidChange
                                                          object:nil];
                                      }];
  }
  return g_current;
}

+ (NSDate*)modified {
  return [NSFileManager.defaultManager attributesOfItemAtPath:[self path]
                                                        error:nil][NSFileModificationDate];
}

- (NSArray*)cgColors {
  NSMutableArray* cg = [NSMutableArray array];
  for (NSColor* color in _colors) {
    [cg addObject:(id)color.CGColor];
  }
  [cg addObject:(id)_colors.firstObject.CGColor];  // the sweep closes
  return cg;
}

@end

@implementation TewazaAgentOverlay {
  TewazaGlowStyle* _style;
  CALayer* _glow;  // holds the bands
  NSMutableArray<CAGradientLayer*>* _gradients;
  NSMutableArray<CAShapeLayer*>* _masks;
  CALayer* _hand;
  CALayer* _ring;
  NSVisualEffectView* _pill;
  NSTextField* _label;
  BOOL _handShown;
  NSUInteger _driftGeneration;
}

@synthesize active = _active;

- (instancetype)initWithFrame:(NSRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.wantsLayer = YES;
    self.layerUsesCoreImageFilters = YES;
    self.layer.masksToBounds = YES;

    _glow = [CALayer layer];
    _glow.opacity = 0;
    [self.layer addSublayer:_glow];
    [self buildGlow];
    [NSNotificationCenter.defaultCenter addObserver:self
                                           selector:@selector(styleChanged:)
                                               name:kGlowStyleDidChange
                                             object:nil];

    // The hand: the system arrow, and a soft ring around its tip.
    _ring = [CALayer layer];
    _ring.bounds = CGRectMake(0, 0, 30, 30);
    _ring.cornerRadius = 15;
    _ring.backgroundColor =
        [NSColor colorWithSRGBRed:0.553 green:0.624 blue:1.0 alpha:0.25].CGColor;
    _ring.borderColor =
        [NSColor colorWithSRGBRed:0.737 green:0.510 blue:0.953 alpha:0.9].CGColor;
    _ring.borderWidth = 1.5;
    _ring.opacity = 0;
    [self.layer addSublayer:_ring];
    NSImage* arrow = NSCursor.arrowCursor.image;
    _hand = [CALayer layer];
    _hand.contents = arrow;
    _hand.bounds = CGRectMake(0, 0, arrow.size.width, arrow.size.height);
    // The arrow's hot spot (its tip) is at the point.
    const NSPoint hot = NSCursor.arrowCursor.hotSpot;
    _hand.anchorPoint = CGPointMake(hot.x / arrow.size.width,
                                    1 - hot.y / arrow.size.height);
    _hand.shadowOpacity = 0.3;
    _hand.shadowRadius = 2;
    _hand.shadowOffset = CGSizeMake(0, -1);
    _hand.opacity = 0;
    [self.layer addSublayer:_hand];

    // What's going on, on glass at the bottom.
    _pill = [[NSVisualEffectView alloc] initWithFrame:NSZeroRect];
    _pill.material = NSVisualEffectMaterialHUDWindow;
    _pill.blendingMode = NSVisualEffectBlendingModeWithinWindow;
    _pill.state = NSVisualEffectStateActive;
    _pill.wantsLayer = YES;
    _pill.layer.cornerRadius = 15;
    _pill.layer.masksToBounds = YES;
    _pill.alphaValue = 0;
    _label = [NSTextField labelWithString:@""];
    _label.font = [NSFont systemFontOfSize:NSFont.systemFontSize weight:NSFontWeightMedium];
    _label.lineBreakMode = NSLineBreakByTruncatingTail;
    [_pill addSubview:_label];
    [self addSubview:_pill];
  }
  return self;
}

- (void)dealloc {
  [NSNotificationCenter.defaultCenter removeObserver:self];
}

// The glow's bands, from the current style.
- (void)buildGlow {
  _style = [TewazaGlowStyle current];
  for (CALayer* old in [_glow.sublayers copy]) {
    [old removeFromSuperlayer];
  }
  _gradients = [NSMutableArray array];
  _masks = [NSMutableArray array];
  for (NSDictionary<NSString*, NSNumber*>* band in _style.bands) {
    CAGradientLayer* gradient = [CAGradientLayer layer];
    gradient.type = kCAGradientLayerConic;
    gradient.colors = [_style cgColors];
    gradient.startPoint = CGPointMake(0.5, 0.5);
    gradient.endPoint = CGPointMake(0.5, 0);
    gradient.opacity = band[@"opacity"].floatValue;
    CAShapeLayer* mask = [CAShapeLayer layer];
    mask.fillColor = nil;
    mask.strokeColor = NSColor.blackColor.CGColor;
    mask.lineWidth = band[@"width"].doubleValue;
    // The gradient seen through the stroke, then blurred: the blur must
    // come after the mask, or the mask cuts the glow back to the line.
    CALayer* holder = [CALayer layer];
    [holder addSublayer:gradient];
    holder.mask = mask;
    CALayer* blurred = [CALayer layer];
    [blurred addSublayer:holder];
    if (band[@"blur"].doubleValue > 0) {
      CIFilter* blur = [CIFilter filterWithName:@"CIGaussianBlur"];
      [blur setValue:band[@"blur"] forKey:kCIInputRadiusKey];
      blurred.filters = @[ blur ];
    }
    [_glow addSublayer:blurred];
    [_gradients addObject:gradient];
    [_masks addObject:mask];
  }
}

- (void)styleChanged:(NSNotification*)notification {
  [self buildGlow];
  [self layout];
  if (_active) {
    _glow.opacity = _style.opacity;
    [self startAnimations];
  }
}

- (void)startAnimations {
  // The whole light turns slowly...
  for (CAGradientLayer* gradient in _gradients) {
    CABasicAnimation* spin = [CABasicAnimation animationWithKeyPath:@"transform.rotation.z"];
    spin.fromValue = @0;
    spin.toValue = @(2 * M_PI);
    spin.duration = _style.turnSeconds;
    spin.repeatCount = HUGE_VALF;
    [gradient addAnimation:spin forKey:@"spin"];
  }
  // ...while its colors drift along the edge.
  ++_driftGeneration;
  [self driftGeneration:_driftGeneration];
}

// Clicks go through to the page (or are stopped by the window).
- (NSView*)hitTest:(NSPoint)point {
  return nil;
}

- (void)layout {
  [super layout];
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  const CGRect bounds = self.bounds;
  _glow.frame = bounds;
  // A square gradient bigger than the view, so its turning corners never show.
  const CGFloat side = std::hypot(bounds.size.width, bounds.size.height);
  for (NSUInteger i = 0; i < _gradients.count; ++i) {
    CALayer* holder = _gradients[i].superlayer;
    holder.superlayer.frame = bounds;
    holder.frame = bounds;
    _masks[i].frame = bounds;
    // The whole stroke inside the edge: the light starts at the rim and
    // spreads into the page.
    const CGFloat inset = _style.bands[i][@"width"].doubleValue / 2;
    const CGFloat radius = std::max<CGFloat>(0, _style.cornerRadius - inset);
    CGPathRef edge = CGPathCreateWithRoundedRect(CGRectInset(bounds, inset, inset),
                                                 radius, radius, nullptr);
    _masks[i].path = edge;
    CGPathRelease(edge);
    _gradients[i].bounds = CGRectMake(0, 0, side, side);
    _gradients[i].position = CGPointMake(CGRectGetMidX(bounds), CGRectGetMidY(bounds));
  }
  [self layoutPill];
  [CATransaction commit];
}

- (void)layoutPill {
  const NSSize text = _label.intrinsicContentSize;
  const CGFloat width = std::min(text.width + 28, self.bounds.size.width - 40);
  const CGFloat height = 30;
  _pill.frame = NSMakeRect(std::round((self.bounds.size.width - width) / 2), 18,
                           width, height);
  _label.frame = NSMakeRect(14, std::round((height - text.height) / 2), width - 28, text.height);
}

- (void)setActive:(BOOL)active {
  if (_active == active) {
    return;
  }
  _active = active;
  if (active) {
    [self startAnimations];
  }
  [NSAnimationContext runAnimationGroup:^(NSAnimationContext* context) {
    context.duration = 0.45;
    context.allowsImplicitAnimation = YES;
    self->_glow.opacity = active ? self->_style.opacity : 0;
    if (!active) {
      self->_hand.opacity = 0;
      self->_ring.opacity = 0;
      self->_pill.animator.alphaValue = 0;
    }
  }];
  if (!active) {
    _handShown = NO;
  }
}

- (void)driftGeneration:(NSUInteger)generation {
  if (!_active || generation != _driftGeneration) {
    return;
  }
  NSArray<NSNumber*>* stops = RandomStops(_style.colors.count + 1);
  for (CAGradientLayer* gradient in _gradients) {
    CABasicAnimation* move = [CABasicAnimation animationWithKeyPath:@"locations"];
    move.fromValue = gradient.presentationLayer.locations ?: gradient.locations;
    move.toValue = stops;
    move.duration = _style.driftSeconds;
    move.timingFunction =
        [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut];
    gradient.locations = stops;
    [gradient addAnimation:move forKey:@"drift"];
  }
  __weak TewazaAgentOverlay* weak_self = self;
  dispatch_after(
      dispatch_time(DISPATCH_TIME_NOW, (int64_t)(_style.driftSeconds * NSEC_PER_SEC)),
      dispatch_get_main_queue(), ^{
        [weak_self driftGeneration:generation];
      });
}

- (void)moveHandTo:(NSPoint)point pressed:(BOOL)pressed {
  if (!_active) {
    return;
  }
  [CATransaction begin];
  // The hand's own events are a person's pace already: follow them exactly.
  [CATransaction setDisableActions:YES];
  _hand.position = point;
  _ring.position = point;
  if (!_handShown) {
    _hand.opacity = 1;
    _ring.opacity = 1;
    _handShown = YES;
  }
  [CATransaction commit];
  [CATransaction begin];
  [CATransaction setAnimationDuration:0.12];
  _ring.transform = pressed ? CATransform3DMakeScale(0.6, 0.6, 1) : CATransform3DIdentity;
  _ring.backgroundColor =
      [NSColor colorWithSRGBRed:0.553 green:0.624 blue:1.0 alpha:pressed ? 0.5 : 0.25].CGColor;
  [CATransaction commit];
}

- (void)hideHand {
  _hand.opacity = 0;
  _ring.opacity = 0;
  _handShown = NO;
}

- (void)setActivity:(NSString*)text {
  const BOOL show = _active && text.length > 0;
  if (show) {
    _label.stringValue = text;
    [self layoutPill];
  }
  [NSAnimationContext runAnimationGroup:^(NSAnimationContext* context) {
    context.duration = 0.2;
    self->_pill.animator.alphaValue = show ? 1 : 0;
  }];
}

@end
