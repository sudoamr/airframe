#ifndef TEWAZA_BROWSER_AGENT_OVERLAY_MAC_H_
#define TEWAZA_BROWSER_AGENT_OVERLAY_MAC_H_

#import <AppKit/AppKit.h>

// What a person sees over a tab's page while something else drives it: a
// glow around the page (the colors and motion of Apple Intelligence's edge
// light), the hand's cursor where it is, and a line saying what it's doing.
// It lies over the page view in the tab window, outside the page (the page
// and screenshots of it never see it), and takes no clicks.
@interface TewazaAgentOverlay : NSView

// The glow and the status: on while the agent has the tab. Fades.
@property(nonatomic) BOOL active;

// The hand's cursor at `point` (in this view's coordinates: convert from the
// window's), pressed while a button is held. Hidden until the first move.
- (void)moveHandTo:(NSPoint)point pressed:(BOOL)pressed;
- (void)hideHand;

// What's going on ("Typing…", "Clicking “Sign in”"); empty hides the line.
- (void)setActivity:(NSString*)text;

@end

#endif  // TEWAZA_BROWSER_AGENT_OVERLAY_MAC_H_
