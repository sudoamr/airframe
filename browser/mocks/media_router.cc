// MOCK (see browser/mocks/README.md and media_router.h).

#include "airside/browser/mocks/media_router.h"

#include <memory>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "components/keyed_service/core/keyed_service.h"
#include "components/media_router/browser/issue_manager.h"
#include "components/media_router/browser/logger_impl.h"
#include "components/media_router/browser/media_router_base.h"
#include "components/media_router/browser/media_router_debugger.h"
#include "components/media_router/browser/media_router_factory.h"
#include "components/media_router/browser/media_sinks_observer.h"
#include "components/media_router/browser/presentation/controller_presentation_service_delegate_impl.h"
#include "components/media_router/browser/presentation/local_presentation_manager_factory.h"
#include "components/media_router/browser/presentation/start_presentation_context.h"
#include "components/media_router/common/route_request_result.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/web_contents.h"
#include "media/base/flinging_controller.h"
#include "airside/browser/dialogs.h"
#include "airside/browser/tab.h"
#include "third_party/blink/public/mojom/presentation/presentation.mojom.h"

namespace airframe::mocks {

namespace {

using media_router::MediaRoute;
using media_router::MediaSink;
using media_router::MediaSource;
using media_router::RouteRequestResult;

class NoDebugger : public media_router::MediaRouterDebugger {
 public:
  base::DictValue GetMirroringStats() override { return {}; }
  void AddObserver(MirroringStatsObserver& obs) override {}
  void RemoveObserver(MirroringStatsObserver& obs) override {}
  void EnableRtcpReports() override {}
  void DisableRtcpReports() override {}
  bool ShouldFetchMirroringStats() const override { return false; }
};

// MediaRouterDesktop on a network where discovery finds nothing.
class NoDevicesMediaRouter : public media_router::MediaRouterBase {
 public:
  NoDevicesMediaRouter() = default;
  ~NoDevicesMediaRouter() override = default;

  void Initialize() override {}

  void CreateRoute(const MediaSource::Id& source_id,
                   const MediaSink::Id& sink_id,
                   const url::Origin& origin,
                   content::WebContents* web_contents,
                   media_router::MediaRouteResponseCallback callback,
                   base::TimeDelta timeout) override {
    std::unique_ptr<RouteRequestResult> result = RouteRequestResult::FromError(
        "Sink not found", media_router::mojom::RouteRequestResultCode::SINK_NOT_FOUND);
    std::move(callback).Run(nullptr, *result);
  }

  // MediaRouterDesktop::JoinRoute with no joinable route.
  void JoinRoute(const MediaSource::Id& source,
                 const std::string& presentation_id,
                 const url::Origin& origin,
                 content::WebContents* web_contents,
                 media_router::MediaRouteResponseCallback callback,
                 base::TimeDelta timeout) override {
    std::unique_ptr<RouteRequestResult> result = RouteRequestResult::FromError(
        "Route not found", media_router::mojom::RouteRequestResultCode::ROUTE_NOT_FOUND);
    std::move(callback).Run(nullptr, *result);
  }

  void TerminateRoute(const MediaRoute::Id& route_id) override {}
  void DetachRoute(MediaRoute::Id route_id) override {}
  void SendRouteMessage(const MediaRoute::Id& route_id,
                        const std::string& message) override {}
  void SendRouteBinaryMessage(const MediaRoute::Id& route_id,
                              std::unique_ptr<std::vector<uint8_t>> data) override {}
  void OnUserGesture() override {}
  std::vector<MediaRoute> GetCurrentRoutes() const override { return {}; }
  std::unique_ptr<media::FlingingController> GetFlingingController(
      const MediaRoute::Id& route_id) override {
    return nullptr;
  }
  media_router::MirroringMediaControllerHost* GetMirroringMediaControllerHost(
      const MediaRoute::Id& route_id) override {
    return nullptr;
  }
  media_router::IssueManager* GetIssueManager() override { return &issue_manager_; }
  void GetMediaController(
      const MediaRoute::Id& route_id,
      mojo::PendingReceiver<media_router::mojom::MediaController> controller,
      mojo::PendingRemote<media_router::mojom::MediaStatusObserver> observer) override {}
  base::Value GetLogs() const override { return base::Value(); }
  base::DictValue GetState() const override { return {}; }
  void GetProviderState(
      media_router::mojom::MediaRouteProviderId provider_id,
      media_router::mojom::MediaRouteProvider::GetStateCallback callback)
      const override {
    std::move(callback).Run(nullptr);
  }
  media_router::LoggerImpl* GetLogger() override { return &logger_; }
  media_router::MediaRouterDebugger& GetDebugger() override { return debugger_; }

  // Discovery reports, a moment later, that there is nothing.
  bool RegisterMediaSinksObserver(media_router::MediaSinksObserver* observer) override {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&NoDevicesMediaRouter::ReportNoSinks,
                                  weak_factory_.GetWeakPtr(), observer));
    observers_.push_back(observer);
    return true;
  }
  void UnregisterMediaSinksObserver(media_router::MediaSinksObserver* observer) override {
    std::erase(observers_, observer);
  }
  void RegisterMediaRoutesObserver(media_router::MediaRoutesObserver* observer) override {}
  void UnregisterMediaRoutesObserver(
      media_router::MediaRoutesObserver* observer) override {}
  void RegisterPresentationConnectionMessageObserver(
      media_router::PresentationConnectionMessageObserver* observer) override {}
  void UnregisterPresentationConnectionMessageObserver(
      media_router::PresentationConnectionMessageObserver* observer) override {}

 private:
  void ReportNoSinks(media_router::MediaSinksObserver* observer) {
    if (std::ranges::contains(observers_, observer)) {
      observer->OnSinksUpdated({}, {});
    }
  }

  media_router::IssueManager issue_manager_;
  media_router::LoggerImpl logger_;
  NoDebugger debugger_;
  std::vector<raw_ptr<media_router::MediaSinksObserver>> observers_;
  base::WeakPtrFactory<NoDevicesMediaRouter> weak_factory_{this};
};

// ChromeMediaRouterFactory, building the mock.
class NoDevicesMediaRouterFactory : public media_router::MediaRouterFactory {
 public:
  NoDevicesMediaRouterFactory() = default;
  ~NoDevicesMediaRouterFactory() override = default;

 private:
  std::unique_ptr<KeyedService> BuildServiceInstanceForBrowserContext(
      content::BrowserContext* context) const override {
    auto router = std::make_unique<NoDevicesMediaRouter>();
    router->Initialize();
    return router;
  }
};

// ChromeLocalPresentationManagerFactory
// (chrome/browser/media/router/presentation/): the base factory builds the
// manager; Chrome's subclass only maps incognito, which Airframe doesn't have.
class LocalPresentationManagerFactory
    : public media_router::LocalPresentationManagerFactory {
 public:
  LocalPresentationManagerFactory() = default;
  ~LocalPresentationManagerFactory() override = default;
};

// Chrome's Cast dialog while it finds no devices. Closing it is all a person
// can do (MediaRouteStarter: "No screens found." when no sink was offered).
class CastDialog : public Dialog {
 public:
  CastDialog(Tab* tab,
             std::unique_ptr<media_router::StartPresentationContext> context)
      : tab_(tab), context_(std::move(context)) {}
  ~CastDialog() override { Close(); }

  std::string kind() const override { return "cast"; }
  std::u16string title() const override { return u"Cast tab"; }
  std::u16string message() const override { return u"No devices found"; }
  std::u16string accept_label() const override { return u"Done"; }
  std::u16string cancel_label() const override { return {}; }
  bool blocks_page() const override { return false; }
  void Answer(const DialogAnswer& answer) override {
    tab_->RemoveDialog(this);
    Close();
  }

 private:
  void Close() {
    if (context_) {
      context_->InvokeErrorCallback(blink::mojom::PresentationError(
          blink::mojom::PresentationErrorType::NO_AVAILABLE_SCREENS,
          "No screens found."));
      context_.reset();
    }
  }

  const raw_ptr<Tab> tab_;
  std::unique_ptr<media_router::StartPresentationContext> context_;
};

}  // namespace

void InstallMediaRouterFactory() {
  static base::NoDestructor<NoDevicesMediaRouterFactory> factory;
  // The local presentation manager the Presentation API delegate uses
  // (ChromeBrowserMainExtraPartsProfiles builds it at startup).
  static base::NoDestructor<LocalPresentationManagerFactory> local_factory;
}

content::ControllerPresentationServiceDelegate* PresentationDelegateFor(
    content::WebContents* web_contents) {
  auto* existing = media_router::ControllerPresentationServiceDelegateImpl::FromWebContents(
      web_contents);
  auto* delegate = media_router::ControllerPresentationServiceDelegateImpl::
      GetOrCreateForWebContents(web_contents);
  if (!existing) {
    // Chrome shows its Cast dialog (MediaRouterDialogController); here it is
    // the tab's dialog.
    delegate->set_start_presentation_cb(base::BindRepeating(
        [](content::WebContents* contents,
           std::unique_ptr<media_router::StartPresentationContext> context) {
          Tab* tab = Tab::FromWebContents(contents);
          if (!tab) {
            context->InvokeErrorCallback(blink::mojom::PresentationError(
                blink::mojom::PresentationErrorType::NO_AVAILABLE_SCREENS,
                "No screens found."));
            return;
          }
          tab->QueueDialog(std::make_unique<CastDialog>(tab, std::move(context)));
        },
        web_contents));
  }
  return delegate;
}

}  // namespace airframe::mocks
