#import "tewaza/browser/agent_overlay_mac.h"

#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace {

// Apple Intelligence's edge light: a conic sweep of these, turning, in
// stroked layers blurred more and more (after the open-source recreations,
// e.g. github.com/Livsy90/IntelligenceGlow, MIT).
NSArray* GlowColors() {
  // Siri's edge light: saturated, warm to cool and back.
  NSArray<NSColor*>* colors = @[
    [NSColor colorWithSRGBRed:1.000 green:0.549 blue:0.259 alpha:1],  // orange
    [NSColor colorWithSRGBRed:1.000 green:0.310 blue:0.706 alpha:1],  // pink
    [NSColor colorWithSRGBRed:0.710 green:0.357 blue:1.000 alpha:1],  // purple
    [NSColor colorWithSRGBRed:0.302 green:0.486 blue:1.000 alpha:1],  // blue
    [NSColor colorWithSRGBRed:0.243 green:0.839 blue:1.000 alpha:1],  // cyan
    [NSColor colorWithSRGBRed:1.000 green:0.373 blue:0.635 alpha:1],  // rose
    [NSColor colorWithSRGBRed:1.000 green:0.549 blue:0.259 alpha:1],  // back to orange
  ];
  NSMutableArray* cg = [NSMutableArray array];
  for (NSColor* c in colors) {
    [cg addObject:(id)c.CGColor];
  }
  return cg;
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

// One glow band: a turning conic gradient seen through a stroke of the
// view's edge, blurred.
struct Band {
  CGFloat width;
  CGFloat blur;
  CGFloat opacity;
};
constexpr std::array<Band, 5> kBands = {{
    {3, 0, 1.0},     // the bright rim
    {7, 5, 0.9},
    {15, 12, 0.75},
    {28, 24, 0.5},
    {46, 38, 0.28},  // the bloom into the page
}};
// How long the colors take to drift to new places, and the light to turn.
constexpr double kDriftSeconds = 2.5;
constexpr double kTurnSeconds = 30;
constexpr CGFloat kCornerRadius = 12;

}  // namespace

@implementation TewazaAgentOverlay {
  CALayer* _glow;  // holds the bands
  NSMutableArray<CAGradientLayer*>* _gradients;
  NSMutableArray<CAShapeLayer*>* _masks;
  CALayer* _hand;
  CALayer* _ring;
  NSVisualEffectView* _pill;
  NSTextField* _label;
  BOOL _handShown;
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
    _gradients = [NSMutableArray array];
    _masks = [NSMutableArray array];
    for (const Band& band : kBands) {
      CAGradientLayer* gradient = [CAGradientLayer layer];
      gradient.type = kCAGradientLayerConic;
      gradient.colors = GlowColors();
      gradient.startPoint = CGPointMake(0.5, 0.5);
      gradient.endPoint = CGPointMake(0.5, 0);
      gradient.opacity = band.opacity;
      CAShapeLayer* mask = [CAShapeLayer layer];
      mask.fillColor = nil;
      mask.strokeColor = NSColor.blackColor.CGColor;
      mask.lineWidth = band.width;
      // The gradient seen through the stroke, then blurred: the blur must
      // come after the mask, or the mask cuts the glow back to the line.
      CALayer* holder = [CALayer layer];
      [holder addSublayer:gradient];
      holder.mask = mask;
      CALayer* blurred = [CALayer layer];
      [blurred addSublayer:holder];
      if (band.blur > 0) {
        CIFilter* blur = [CIFilter filterWithName:@"CIGaussianBlur"];
        [blur setValue:@(band.blur) forKey:kCIInputRadiusKey];
        blurred.filters = @[ blur ];
      }
      [_glow addSublayer:blurred];
      [_gradients addObject:gradient];
      [_masks addObject:mask];
    }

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
    const CGFloat inset = kBands[i].width / 2;
    const CGFloat radius = std::max<CGFloat>(0, kCornerRadius - inset);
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
    // The whole light turns slowly...
    for (NSUInteger i = 0; i < _gradients.count; ++i) {
      CABasicAnimation* spin = [CABasicAnimation animationWithKeyPath:@"transform.rotation.z"];
      spin.fromValue = @0;
      spin.toValue = @(2 * M_PI);
      spin.duration = kTurnSeconds;
      spin.repeatCount = HUGE_VALF;
      [_gradients[i] addAnimation:spin forKey:@"spin"];
    }
    // ...while its colors drift along the edge.
    [self drift];
  }
  [NSAnimationContext runAnimationGroup:^(NSAnimationContext* context) {
    context.duration = 0.45;
    context.allowsImplicitAnimation = YES;
    self->_glow.opacity = active ? 1 : 0;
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

- (void)drift {
  if (!_active) {
    return;
  }
  NSArray<NSNumber*>* stops = RandomStops(GlowColors().count);
  for (CAGradientLayer* gradient in _gradients) {
    CABasicAnimation* move = [CABasicAnimation animationWithKeyPath:@"locations"];
    move.fromValue = gradient.presentationLayer.locations ?: gradient.locations;
    move.toValue = stops;
    move.duration = kDriftSeconds;
    move.timingFunction =
        [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut];
    gradient.locations = stops;
    [gradient addAnimation:move forKey:@"drift"];
  }
  __weak TewazaAgentOverlay* weak_self = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(kDriftSeconds * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
                   [weak_self drift];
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
