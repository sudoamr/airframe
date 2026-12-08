#ifndef AIRSIDE_BROWSER_BADGING_H_
#define AIRSIDE_BROWSER_BADGING_H_

#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "third_party/blink/public/mojom/badging/badging.mojom.h"

namespace content {
class RenderFrameHost;
struct ServiceWorkerVersionBaseInfo;
}  // namespace content

namespace airframe {

// navigator.setAppBadge() / clearAppBadge(), as Chrome's BadgeManager
// (chrome/browser/badging/badge_manager.cc): fenced frames are a bad message,
// third-party contexts get no service, a zero number is a bad message, and the
// badge goes to the installed web apps whose scope covers the page. Airframe
// installs no web apps, so, as in Chrome for any site that is not one, there
// is nothing to badge.
class Badging : public blink::mojom::BadgeService {
 public:
  static void BindFrame(content::RenderFrameHost* frame,
                        mojo::PendingReceiver<blink::mojom::BadgeService> receiver);
  static void BindServiceWorker(
      const content::ServiceWorkerVersionBaseInfo& info,
      mojo::PendingReceiver<blink::mojom::BadgeService> receiver);

  Badging();
  Badging(const Badging&) = delete;
  Badging& operator=(const Badging&) = delete;
  ~Badging() override;

  // blink::mojom::BadgeService:
  void SetBadge(blink::mojom::BadgeValuePtr value) override;
  void ClearBadge() override;

 private:
  static Badging& Get();

  mojo::ReceiverSet<blink::mojom::BadgeService> receivers_;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_BADGING_H_
