#include "airside/browser/profile.h"

#include "airside/browser/network/proxy.h"
#include "airside/browser/network/shared_workers.h"
#include "content/public/browser/storage_partition.h"

#include <set>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/no_destructor.h"
#include "content/public/browser/download_manager.h"
#include "components/client_hints/browser/in_memory_client_hints_controller_delegate.h"
#include "components/content_settings/core/browser/cookie_settings.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/permissions/contexts/bluetooth_chooser_context.h"
#include "components/permissions/origin_keyed_permission_action_service.h"
#include "components/permissions/permission_actions_history.h"
#include "components/permissions/permission_decision_auto_blocker.h"
#include "components/permissions/permission_manager.h"
#include "components/prefs/pref_service.h"
#include "components/user_prefs/user_prefs.h"
#include "content/public/browser/zoom_level_delegate.h"
#include "airside/browser/browser_client.h"
#include "airside/browser/browser_main_parts.h"
#include "airside/browser/notification_service.h"
#include "airside/browser/permissions.h"
#include "airside/browser/mocks/platform_authenticator.h"
#include "components/keyed_service/content/browser_context_dependency_manager.h"
#include "airside/browser/prefs.h"
#include "base/files/file_util.h"
#include "base/path_service.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_LINUX)
#include "base/environment.h"
#include "base/nix/xdg_util.h"
#endif
#include "base/memory/raw_ptr.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "mojo/public/cpp/bindings/remote_set.h"
#include "base/strings/string_number_conversions.h"
#include "net/proxy_resolution/proxy_config.h"
#include "net/proxy_resolution/proxy_config_with_annotation.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/mojom/clear_data_filter.mojom.h"
#include "services/network/public/mojom/network_context.mojom.h"

namespace airframe {

namespace {

constexpr char kInstallPref[] = "airframe.install";
// The same, saved before the rename to Airside: read once, then moved.
constexpr char kOldInstallPref[] = "tewaza.install";

constexpr net::NetworkTrafficAnnotationTag kProxyTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("airframe_proxy", R"(
      semantics {
        sender: "Airframe profile proxy"
        description: "The proxy a person set for this profile."
        trigger: "Any request of the profile."
        data: "Whatever the page requests."
        destination: OTHER
      }
      policy {
        cookies_allowed: YES
        setting: "The profile's proxy setting."
        policy_exception_justification: "Not a Chrome feature."
      })");

}  // namespace

// The time zone a profile's renderers get: its install's, as the device
// service's TimeZoneMonitor would report the machine's.
class Profile::TimeZoneMonitor : public device::mojom::TimeZoneMonitor {
 public:
  explicit TimeZoneMonitor(std::string zone) : zone_(std::move(zone)) {}

  void Bind(mojo::PendingReceiver<device::mojom::TimeZoneMonitor> receiver) {
    receivers_.Add(this, std::move(receiver));
  }
  void SetZone(std::string zone) {
    zone_ = std::move(zone);
    for (auto& client : clients_) {
      client->OnTimeZoneChange(zone_);
    }
  }

  // device::mojom::TimeZoneMonitor:
  void AddClient(mojo::PendingRemote<device::mojom::TimeZoneMonitorClient>
                     client) override {
    clients_.Get(clients_.Add(std::move(client)))->OnTimeZoneChange(zone_);
  }

 private:
  std::string zone_;
  mojo::ReceiverSet<device::mojom::TimeZoneMonitor> receivers_;
  mojo::RemoteSet<device::mojom::TimeZoneMonitorClient> clients_;
};

namespace {

std::set<Profile*>& OpenProfiles() {
  static base::NoDestructor<std::set<Profile*>> profiles;
  return *profiles;
}

}  // namespace

// static
std::vector<Profile*> Profile::All() {
  return std::vector<Profile*>(OpenProfiles().begin(), OpenProfiles().end());
}

Profile::Profile(const base::FilePath& path, bool temporary)
    : path_(path),
      temporary_(temporary) {
  OpenProfiles().insert(this);
  // The directory first, as Chrome's ProfileImpl::CreateProfile does: the
  // Preferences writer doesn't create it.
  base::CreateDirectory(path_);
  // As Chrome sets up a profile's services: prefs, then content settings on
  // them, then what reads content settings.
  prefs_ = CreateProfilePrefs(path_, temporary_);
  user_prefs::UserPrefs::Set(this, prefs_.get());
  settings_map_ = base::MakeRefCounted<HostContentSettingsMap>(
      prefs_.get(), /*is_off_the_record=*/false, /*store_last_modified=*/true,
      /*restore_session=*/false, /*should_record_metrics=*/false);
  cookie_settings_ = base::MakeRefCounted<content_settings::CookieSettings>(
      settings_map_.get(), prefs_.get(), /*is_incognito=*/false,
      content_settings::CookieSettings::NoFedCmSharingPermissionsCallback());
  auto_blocker_ =
      std::make_unique<permissions::PermissionDecisionAutoBlocker>(settings_map_.get());
  actions_history_ = std::make_unique<permissions::PermissionActionsHistory>(
      prefs_.get(), settings_map_.get());
  action_service_ = std::make_unique<permissions::OriginKeyedPermissionActionService>();
  mocks::PreloadPasskeys(this);
  if (prefs_->GetDict(kInstallPref).empty() &&
      !prefs_->GetDict(kOldInstallPref).empty()) {
    prefs_->SetDict(kInstallPref, prefs_->GetDict(kOldInstallPref).Clone());
    prefs_->ClearPref(kOldInstallPref);
  }
  std::string install_error;
  if (std::optional<Install> install =
          Install::FromDict(prefs_->GetDict(kInstallPref), &install_error)) {
    install_ = std::move(*install);
  }
  // Keyed services, as Chrome's ProfileImpl: live, then created.
  BrowserContextDependencyManager::GetInstance()->MarkBrowserContextLive(this);
  BrowserContextDependencyManager::GetInstance()->CreateBrowserContextServices(this);
}


namespace {

// The profile's client hints, with its install's Device-Memory.
class ProfileClientHints : public content::ClientHintsControllerDelegate {
 public:
  ProfileClientHints(const Profile* profile,
                     std::unique_ptr<content::ClientHintsControllerDelegate> inner)
      : profile_(profile), inner_(std::move(inner)) {}

  std::optional<float> GetDeviceMemoryOverride() override {
    return profile_->install().ApproximatedDeviceMemory();
  }
  network::NetworkQualityTracker* GetNetworkQualityTracker() override {
    return inner_->GetNetworkQualityTracker();
  }
  void GetAllowedClientHintsFromSource(
      const url::Origin& origin,
      blink::EnabledClientHints* client_hints) override {
    inner_->GetAllowedClientHintsFromSource(origin, client_hints);
  }
  bool IsJavaScriptAllowed(const GURL& url,
                           content::RenderFrameHost* parent_rfh) override {
    return inner_->IsJavaScriptAllowed(url, parent_rfh);
  }
  blink::UserAgentMetadata GetUserAgentMetadata() override {
    return inner_->GetUserAgentMetadata();
  }
  void PersistClientHints(
      const url::Origin& primary_origin,
      content::RenderFrameHost* parent_rfh,
      const std::vector<network::mojom::WebClientHintsType>& client_hints)
      override {
    inner_->PersistClientHints(primary_origin, parent_rfh, client_hints);
  }
  void SetAdditionalClientHints(
      const std::vector<network::mojom::WebClientHintsType>& hints) override {
    inner_->SetAdditionalClientHints(hints);
  }
  void ClearAdditionalClientHints() override {
    inner_->ClearAdditionalClientHints();
  }
  void SetMostRecentMainFrameViewportSize(const gfx::Size& size) override {
    inner_->SetMostRecentMainFrameViewportSize(size);
  }
  gfx::Size GetMostRecentMainFrameViewportSize() override {
    return inner_->GetMostRecentMainFrameViewportSize();
  }
  bool ShouldForceEmptyViewportSize() override {
    return inner_->ShouldForceEmptyViewportSize();
  }

 private:
  raw_ptr<const Profile> profile_;
  std::unique_ptr<content::ClientHintsControllerDelegate> inner_;
};

}  // namespace

// A ProxyConfig that sends everything through the local relay, with no
// direct fallback: if the proxy can't be reached, requests fail (Chrome's
// proxy error page). Direct only without a proxy.
net::ProxyConfigWithAnnotation Profile::ProxyConfig() const {
  net::ProxyConfig config = net::ProxyConfig::CreateDirect();
  if (proxy_) {
    // Without a relay (it couldn't listen), port 1: nothing there, so
    // nothing gets through.
    const uint16_t port = relay_ ? relay_->port() : 1;
    config.proxy_rules().ParseFromString("socks5://127.0.0.1:" +
                                         base::NumberToString(port));
  }
  return net::ProxyConfigWithAnnotation(config, kProxyTrafficAnnotation);
}

// static
base::FilePath Profile::CacheDirFor(const base::FilePath& path) {
  // Chrome's GetUserCacheDirectory: the profile's path under the user data
  // root (Application Support; Linux: XDG_CONFIG_HOME) mirrored under the
  // caches (Library/Caches; XDG_CACHE_HOME).
  base::FilePath app_data;
  base::FilePath caches;
  base::FilePath relative;
#if BUILDFLAG(IS_LINUX)
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  app_data = base::nix::GetXDGDirectory(env.get(), base::nix::kXdgConfigHomeEnvVar,
                                        base::nix::kDotConfigDir);
  if (base::PathService::Get(base::DIR_CACHE, &caches) &&
      app_data.AppendRelativePath(path, &relative)) {
    return caches.Append(relative);
  }
  return path;
#else
  if (base::PathService::Get(base::DIR_APP_DATA, &app_data) &&
      base::PathService::Get(base::DIR_CACHE, &caches) &&
      app_data.AppendRelativePath(path, &relative)) {
    return caches.Append(relative);
  }
  return path;
#endif
}

void Profile::SetInstall(Install install) {
  install_ = std::move(install);
  if (!temporary_) {
    prefs_->SetDict(kInstallPref, install_.ToDict());
    prefs_->CommitPendingWrite();
  }
  if (time_zone_monitor_) {
    time_zone_monitor_->SetZone(install_.timezone);
  }
}

bool Profile::BindTimeZoneMonitor(
    mojo::PendingReceiver<device::mojom::TimeZoneMonitor> receiver) {
  if (install_.timezone.empty()) {
    return false;
  }
  if (!time_zone_monitor_) {
    time_zone_monitor_ = std::make_unique<TimeZoneMonitor>(install_.timezone);
  }
  time_zone_monitor_->Bind(std::move(receiver));
  return true;
}

void Profile::SetProxy(std::optional<ProxySpec> proxy) {
  if (proxy == proxy_ && (relay_ || !proxy_)) {
    return;
  }
  proxy_ = std::move(proxy);
  ++route_;
  // The old route goes first: every connection through the old relay closes
  // now (pooled sockets, HTTP/2 sessions, WebSockets, WebRTC's UDP), and its
  // port with it, so requests made meanwhile fail instead of reusing them.
  relay_.reset();
  // No network context yet: it starts with the new route (ConfigureProxy).
  const bool live = proxy_config_client_.is_bound();
  if (proxy_) {
    // Each route has its own relay (its own port, so its own socket pools),
    // held until what used the old route is closed (OnRouteApplied).
    relay_ = ProxyRelay::Start(*proxy_, /*held=*/live);
  }
  if (!live) {
    return;
  }
  proxy_config_client_->OnProxyConfigUpdated(ProxyConfig());
  // Once the network service has the new config, nothing new takes the old
  // route: close what still does.
  proxy_config_client_.FlushAsyncForTesting(base::BindOnce(
      &Profile::OnRouteApplied, weak_factory_.GetWeakPtr(), route_));
}

void Profile::OnRouteApplied(int route) {
  if (route != route_) {
    return;  // a newer change does this
  }
  // Requests and WebSockets still out on the old route fail (a direct
  // HTTP/1.1 response or WebSocket isn't in a pool to close).
  RouteUser::DropAll(this);
  network::mojom::NetworkContext* context =
      GetDefaultStoragePartition()->GetNetworkContext();
  // Names resolved over the old route aren't used on the new one.
  context->ClearHostCache(nullptr, base::DoNothing());
  // Socket pools, HTTP/2 and QUIC sessions, preconnects.
  context->CloseAllConnections(base::BindOnce(
      &Profile::OnOldRouteClosed, weak_factory_.GetWeakPtr(), route));
}

void Profile::OnOldRouteClosed(int route) {
  if (route == route_ && relay_) {
    relay_->Release();
  }
}

void Profile::ConfigureProxy(network::mojom::NetworkContextParams* params) {
  if (proxy_ && !relay_) {
    relay_ = ProxyRelay::Start(*proxy_);
  } else if (relay_) {
    // A new network context (the network service restarted) has nothing on
    // an old route.
    relay_->Release();
  }
  params->initial_proxy_config = ProxyConfig();
  proxy_config_client_.reset();
  params->proxy_config_client_receiver =
      proxy_config_client_.BindNewPipeAndPassReceiver();
}

Profile::~Profile() {
  OpenProfiles().erase(this);
  NotifyWillBeDestroyed();
  // Its network proxies close before anything of it goes: its renderers
  // (a shared worker's) can still be sending them requests.
  ProxyFactory::CloseAll(this);
  // Its download manager goes with the BrowserContext, after downloads_.
  if (downloads_) {
    GetDownloadManager()->Shutdown();
  }
  BrowserContextDependencyManager::GetInstance()->DestroyBrowserContextServices(this);
  permission_manager_.reset();
  bluetooth_chooser_context_.reset();
  shared_workers_.reset();  // it observes a storage partition's service
  ShutdownStoragePartitions();
  if (cookie_settings_) {
    cookie_settings_->ShutdownOnUIThread();
  }
  settings_map_->ShutdownOnUIThread();
  prefs_->CommitPendingWrite();
}

SharedWorkers* Profile::shared_workers() {
  if (!shared_workers_) {
    shared_workers_ = std::make_unique<SharedWorkers>(
        GetDefaultStoragePartition()->GetSharedWorkerService());
  }
  return shared_workers_.get();
}

permissions::BluetoothChooserContext* Profile::bluetooth_chooser_context() {
  if (!bluetooth_chooser_context_) {
    bluetooth_chooser_context_ =
        std::make_unique<permissions::BluetoothChooserContext>(this);
  }
  return bluetooth_chooser_context_.get();
}

scoped_refptr<content_settings::CookieSettings> Profile::cookie_settings() {
  return cookie_settings_;
}

base::FilePath Profile::GetPath() const {
  return path_;
}

std::unique_ptr<content::ZoomLevelDelegate> Profile::CreateZoomLevelDelegate(
    const base::FilePath&) {
  return nullptr;
}

bool Profile::IsOffTheRecord() {
  return false;
}

content::DownloadManagerDelegate* Profile::GetDownloadManagerDelegate() {
  if (!downloads_) {
    downloads_ = std::make_unique<Downloads>();
    downloads_->SetEmit(download_events_);
  }
  return downloads_.get();
}

void Profile::SetDownloadEvents(Downloads::EmitCallback emit) {
  download_events_ = emit;
  if (downloads_) {
    downloads_->SetEmit(std::move(emit));
  }
}

content::BrowserPluginGuestManager* Profile::GetGuestManager() {
  return nullptr;
}

storage::SpecialStoragePolicy* Profile::GetSpecialStoragePolicy() {
  return nullptr;
}

content::PlatformNotificationService*
Profile::GetPlatformNotificationService() {
  if (!notification_service_) {
    notification_service_ = std::make_unique<NotificationService>();
  }
  return notification_service_.get();
}

content::PushMessagingService* Profile::GetPushMessagingService() {
  return nullptr;
}

content::StorageNotificationService* Profile::GetStorageNotificationService() {
  return nullptr;
}

content::SSLHostStateDelegate* Profile::GetSSLHostStateDelegate() {
  return nullptr;
}

content::PermissionControllerDelegate*
Profile::GetPermissionControllerDelegate() {
  if (!permission_manager_) {
    permission_manager_ = CreatePermissionManager(this);
  }
  return permission_manager_.get();
}

content::ReduceAcceptLanguageControllerDelegate*
Profile::GetReduceAcceptLanguageControllerDelegate() {
  return nullptr;
}

content::ClientHintsControllerDelegate*
Profile::GetClientHintsControllerDelegate() {
  if (!client_hints_) {
    client_hints_ = std::make_unique<ProfileClientHints>(
        this,
        std::make_unique<client_hints::InMemoryClientHintsControllerDelegate>(
            BrowserMainParts::network_quality_tracker(),
            base::BindRepeating([](const GURL&) { return true; }),
            BrowserClient::UserAgentMetadata()));
  }
  return client_hints_.get();
}

content::BackgroundFetchDelegate* Profile::GetBackgroundFetchDelegate() {
  return nullptr;
}

content::BackgroundSyncController* Profile::GetBackgroundSyncController() {
  return nullptr;
}

content::BrowsingDataRemoverDelegate*
Profile::GetBrowsingDataRemoverDelegate() {
  return nullptr;
}

}  // namespace airframe
