#ifndef TEWAZA_BROWSER_TAB_CHROME_MAC_H_
#define TEWAZA_BROWSER_TAB_CHROME_MAC_H_

#import <AppKit/AppKit.h>

#include "tewaza/browser/tab_window_state.h"

// What the bar's buttons do (the tab window controller).
@protocol TewazaTabChromeActions <NSObject>
- (void)chromeBack;
- (void)chromeForward;
- (void)chromeReloadOrStop;
// The person typed an address (or words) in the bar and pressed Return.
- (void)chromeNavigate:(NSString*)text;
- (void)chromeTrailing;  // Pause, Resume or Done (ControlRow::trailing)
@end

// The person's chrome around a tab's page, in Dia's style: a thin frame of
// glass around a rounded card; the card holds a slim bar level with the
// traffic lights (back, forward, reload, the site and the page's title, the
// ControlRow's button on the right) in the page's own color, a hairline,
// and the page. None of it is what the page is told (tab_window_state.h):
// the page sees Chrome's window.
//
// The view fills the window's content view (full-size content, transparent
// title bar); put the page in `pageContainer`.
@interface TewazaTabChromeView : NSView


- (instancetype)initWithFrame:(NSRect)frame actions:(id<TewazaTabChromeActions>)actions;

// The glass frame's width on an edge that has it.
+ (CGFloat)frameWidth;
// Which edges (left, bottom, right) get the glass frame; an edge with none
// has the card flush with the window (when the window fills the screen
// there, so the window still fits it). The top always has it.
- (void)setFramedLeft:(BOOL)left bottom:(BOOL)bottom right:(BOOL)right;

// Holds the page (clipped to the card's rounded corners). The window must
// be non-opaque with a clear background for the glass to show.
@property(nonatomic, readonly) NSView* pageContainer;

// The page: its URL and title (the bar shows "x.com / Title"; on hover the
// address, "x.com/home", which a click makes editable); whether it can go
// back / forward; loading (reload becomes stop).
- (void)setURL:(NSString*)url title:(NSString*)title;
- (void)setCanGoBack:(BOOL)back forward:(BOOL)forward loading:(BOOL)loading;
// The request's message, shown while the row says show_request.
- (void)setRequest:(NSString*)message;
// The page's color (theme color, else background): the bar takes it, as
// Dia's does. nil: a neutral one.
- (void)setPageColor:(NSColor*)color;
- (void)applyRow:(const tewaza::ControlRow&)row;
// Fullscreen (ModeRow::chrome false): no bar, no inset, square corners.
- (void)setShowsChrome:(BOOL)chrome;

@end

#endif  // TEWAZA_BROWSER_TAB_CHROME_MAC_H_
