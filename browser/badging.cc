#include "airside/browser/badging.h"

#include "base/no_destructor.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/service_worker_version_base_info.h"
#include "mojo/public/cpp/bindings/message.h"

namespace airframe {

// static
Badging& Badging::Get() {
  static base::NoDestructor<Badging> badging;
  return *badging;
}

// static
void Badging::BindFrame(content::RenderFrameHost* frame,
                        mojo::PendingReceiver<blink::mojom::BadgeService> receiver) {
  if (frame->IsNestedWithinFencedFrame()) {
    mojo::ReportBadMessage("The Badging API is not allowed in a fenced frame");
    return;
  }
  if (frame->GetStorageKey().IsThirdPartyContext()) {
    return;
  }
  Get().receivers_.Add(&Get(), std::move(receiver));
}

// static
void Badging::BindServiceWorker(
    const content::ServiceWorkerVersionBaseInfo& info,
    mojo::PendingReceiver<blink::mojom::BadgeService> receiver) {
  if (info.ancestor_frame_type == blink::mojom::AncestorFrameType::kFencedFrame) {
    mojo::ReportBadMessage("The Badging API is not allowed in a fenced frame");
    return;
  }
  if (info.storage_key.IsThirdPartyContext()) {
    return;
  }
  Get().receivers_.Add(&Get(), std::move(receiver));
}

Badging::Badging() = default;
Badging::~Badging() = default;

void Badging::SetBadge(blink::mojom::BadgeValuePtr value) {
  if (value->is_number() && value->get_number() == 0) {
    receivers_.ReportBadMessage(
        "|value| should not be zero when it is |number| (ClearBadge should be "
        "called instead)!");
    return;
  }
  // No installed web app has this page in scope.
}

void Badging::ClearBadge() {}

}  // namespace airframe
