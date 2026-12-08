#include "airside/browser/web_share.h"

#include "base/strings/string_util.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/bindings/message.h"
#include "services/network/public/mojom/permissions_policy/permissions_policy_feature.mojom.h"
#include "airside/browser/share_types.h"
#include "build/build_config.h"

namespace airframe {

namespace {

// chrome/browser/webshare/share_service_impl.h
constexpr size_t kMaxSharedFileCount = 10;

bool IsDangerousFilename(const base::FilePath& path) {
  for (const char* permitted : kShareableExtensions) {
    if (base::EndsWith(path.value(), permitted, base::CompareCase::INSENSITIVE_ASCII)) {
      return false;
    }
  }
  return true;
}

bool IsDangerousMimeType(std::string_view content_type) {
  for (const char* permitted : kShareableMimeTypes) {
    if (content_type == permitted) {
      return false;
    }
  }
  return true;
}

}  // namespace

// static
void WebShare::Create(content::RenderFrameHost* render_frame_host,
                      mojo::PendingReceiver<blink::mojom::ShareService> receiver) {
  CHECK(render_frame_host);
  if (render_frame_host->IsNestedWithinFencedFrame()) {
    mojo::ReportBadMessage("Web Share from a fenced frame");
    return;
  }
  base::MakeSelfDeleting<WebShare>(*render_frame_host, std::move(receiver));
}

WebShare::WebShare(content::RenderFrameHost& render_frame_host,
                   mojo::PendingReceiver<blink::mojom::ShareService> receiver,
                   base::SelfDeletingPassKey key)
    : content::DocumentService<blink::mojom::ShareService>(render_frame_host,
                                                           std::move(receiver),
                                                           key) {}

WebShare::~WebShare() = default;

// ShareServiceImpl::Share, without metrics and Safe Browsing.
void WebShare::Share(const std::string& title,
                     const std::string& text,
                     const GURL& share_url,
                     std::vector<blink::mojom::SharedFilePtr> files,
                     ShareCallback callback) {
  if (!render_frame_host().IsActive()) {
    std::move(callback).Run(blink::mojom::ShareError::PERMISSION_DENIED);
    return;
  }
  if (!render_frame_host().IsFeatureEnabled(
          network::mojom::PermissionsPolicyFeature::kWebShare)) {
    std::move(callback).Run(blink::mojom::ShareError::PERMISSION_DENIED);
    ReportBadMessageAndDeleteThis("Feature policy blocks Web Share");
    return;
  }
  if (!share_url.is_empty() && !share_url.SchemeIsHTTPOrHTTPS()) {
    std::move(callback).Run(blink::mojom::ShareError::PERMISSION_DENIED);
    ReportBadMessageAndDeleteThis("Web Share URL scheme must be http or https.");
    return;
  }
  if (!render_frame_host().ConsumeTransientUserActivation()) {
    std::move(callback).Run(blink::mojom::ShareError::PERMISSION_DENIED);
    return;
  }
  content::WebContents* const web_contents =
      content::WebContents::FromRenderFrameHost(&render_frame_host());
  if (!web_contents || web_contents->GetVisibility() != content::Visibility::VISIBLE) {
    std::move(callback).Run(blink::mojom::ShareError::PERMISSION_DENIED);
    return;
  }
  if (files.size() > kMaxSharedFileCount) {
    std::move(callback).Run(blink::mojom::ShareError::PERMISSION_DENIED);
    return;
  }
  for (auto& file : files) {
    if (!file || !file->blob || !file->blob->blob) {
      mojo::ReportBadMessage("Invalid file to share()");
      return;
    }
    const base::FilePath& path = file->name.path();
    if (IsDangerousFilename(path) || IsDangerousMimeType(file->blob->content_type)) {
      std::move(callback).Run(blink::mojom::ShareError::PERMISSION_DENIED);
      return;
    }
  }
  content::RenderWidgetHostView* view = web_contents->GetRenderWidgetHostView();
  if (!view) {
    std::move(callback).Run(blink::mojom::ShareError::CANCELED);
    return;
  }
  // Chrome writes shared files to a temporary directory first; until we do,
  // the picker gets the text and URL only.
#if BUILDFLAG(IS_MAC)
  view->ShowSharePicker(title, text, share_url, /*file_paths=*/{}, std::move(callback));
#else
  // Not bound off the Mac (browser_client.cc); Blink has no navigator.share.
  std::move(callback).Run(blink::mojom::ShareError::CANCELED);
#endif
}

}  // namespace airframe
