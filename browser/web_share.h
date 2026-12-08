#ifndef AIRSIDE_BROWSER_WEB_SHARE_H_
#define AIRSIDE_BROWSER_WEB_SHARE_H_

#include <string>
#include <vector>

#include "content/public/browser/document_service.h"
#include "third_party/blink/public/mojom/webshare/webshare.mojom.h"

namespace airframe {

// navigator.share() as Chrome on macOS: the checks of Chrome's
// ShareServiceImpl (frame, permissions policy, URL scheme, user activation,
// visible tab, file count and types from Chrome's own lists), then content's
// macOS share picker (RenderWidgetHostView::ShowSharePicker), which is what
// Chrome shows. Files are offered by name only for now.
class WebShare : public content::DocumentService<blink::mojom::ShareService> {
 public:
  static void Create(content::RenderFrameHost* render_frame_host,
                     mojo::PendingReceiver<blink::mojom::ShareService> receiver);

  WebShare(content::RenderFrameHost& render_frame_host,
           mojo::PendingReceiver<blink::mojom::ShareService> receiver,
           base::SelfDeletingPassKey key);
  WebShare(const WebShare&) = delete;
  WebShare& operator=(const WebShare&) = delete;

  // blink::mojom::ShareService:
  void Share(const std::string& title,
             const std::string& text,
             const GURL& share_url,
             std::vector<blink::mojom::SharedFilePtr> files,
             ShareCallback callback) override;

 private:
  ~WebShare() override;  // deletes itself with its document
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_WEB_SHARE_H_
