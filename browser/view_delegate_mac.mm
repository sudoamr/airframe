#include "tewaza/browser/view_delegate_mac.h"

#import <AppKit/AppKit.h>

#include "base/memory/weak_ptr.h"
#include "content/public/browser/render_widget_host_view_mac_delegate.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_view_delegate.h"
#include "tewaza/browser/input/driver.h"
#include "ui/gfx/native_ui_types.h"

@interface TewazaRWHVDelegate : NSObject <RenderWidgetHostViewMacDelegate>
- (instancetype)initWithContents:(base::WeakPtr<content::WebContents>)contents;
@end

@implementation TewazaRWHVDelegate {
  base::WeakPtr<content::WebContents> _contents;
}

- (instancetype)initWithContents:(base::WeakPtr<content::WebContents>)contents {
  if ((self = [super init])) {
    _contents = contents;
  }
  return self;
}

- (AcceptMouseEvents)acceptsMouseEventsOption {
  NSWindow* window =
      _contents ? _contents->GetNativeView().GetNativeNSView().window : nil;
  return window && !window.visible ? AcceptMouseEvents::kAlways
                                   : AcceptMouseEvents::kWhenInActiveWindow;
}

// Required by the protocol; nothing to do.
- (void)touchesMovedWithEvent:(NSEvent*)event {}
- (void)touchesBeganWithEvent:(NSEvent*)event {}
- (void)touchesCancelledWithEvent:(NSEvent*)event {}
- (void)touchesEndedWithEvent:(NSEvent*)event {}
- (void)rendererHandledGestureScrollEvent:(const blink::WebGestureEvent&)event
                                 consumed:(BOOL)consumed {}
- (void)rendererHandledOverscrollEvent:(const ui::DidOverscrollParams&)params {}

@end

namespace tewaza {

namespace {

class ViewDelegate : public content::WebContentsViewDelegate {
 public:
  explicit ViewDelegate(content::WebContents* contents)
      : contents_(contents->GetWeakPtr()) {}

  NSObject<RenderWidgetHostViewMacDelegate>* GetDelegateForHost(
      content::RenderWidgetHost* render_widget_host,
      bool is_popup) override {
    return is_popup ? nil
                    : [[TewazaRWHVDelegate alloc] initWithContents:contents_];
  }

  bool StartDragging(content::RenderWidgetHost* source_rwh,
                     const content::DropData& drop_data,
                     blink::DragOperationsMask allowed_operations) override {
    // An agent's drag stays inside the page; a person's goes to AppKit.
    return contents_ && Driver::OnPageDragStarted(contents_.get(), source_rwh,
                                                  drop_data, allowed_operations);
  }

 private:
  base::WeakPtr<content::WebContents> contents_;
};

}  // namespace

std::unique_ptr<content::WebContentsViewDelegate> CreateViewDelegate(
    content::WebContents* contents) {
  return std::make_unique<ViewDelegate>(contents);
}

}  // namespace tewaza
