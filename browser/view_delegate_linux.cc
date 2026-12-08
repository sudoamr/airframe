#include "airside/browser/view_delegate.h"

#include "content/public/browser/web_contents_view_delegate.h"

namespace airframe {

// No person at a Linux server's tabs: no context menus or drag images.
std::unique_ptr<content::WebContentsViewDelegate> CreateViewDelegate(
    content::WebContents* contents) {
  return nullptr;
}

}  // namespace airframe
