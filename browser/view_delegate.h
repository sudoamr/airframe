#ifndef AIRSIDE_BROWSER_VIEW_DELEGATE_H_
#define AIRSIDE_BROWSER_VIEW_DELEGATE_H_

#include <memory>

namespace content {
class WebContents;
class WebContentsViewDelegate;
}  // namespace content

namespace airframe {

// The tab view's delegate. While a tab's window is off screen (agents work
// there), the page view accepts mouse moves even though its window isn't
// active, like a window under a person's pointer. Once shown, Chrome's own
// rule applies (moves only in the active window).
std::unique_ptr<content::WebContentsViewDelegate> CreateViewDelegate(
    content::WebContents* contents);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_VIEW_DELEGATE_H_
