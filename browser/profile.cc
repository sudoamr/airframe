#include "tewaza/browser/profile.h"

#include <set>

#include "base/no_destructor.h"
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
#include "tewaza/browser/browser_client.h"
#include "tewaza/browser/browser_main_parts.h"
#include "tewaza/browser/notification_service.h"
#include "tewaza/browser/permissions.h"
#include "tewaza/browser/mocks/platform_authenticator.h"
#include "components/keyed_service/content/browser_context_dependency_manager.h"
#include "tewaza/browser/prefs.h"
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
#include "services/network/public/mojom/network_context.mojom.h"

namespace tewaza {

namespace {

constexpr char kProxyPref[] = "tewaza.proxy";
constexpr char kInstallPref[] = "tewaza.install";
constexpr char kImportedFromPref[] = "tewaza.imported_from";

constexpr net::NetworkTrafficAnnotationTag kProxyTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("tewaza_proxy", R"(
      semantics {
        sender: "Tewaza profile proxy"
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

Profile::Profile(std::string id,
                 std::string name,
                 const base::FilePath& path,
                 bool temporary)
    : id_(std::move(id)),
      name_(std::move(name)),
      path_(path),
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
  std::string install_error;
  if (std::optional<Install> install =
          Install::FromDict(prefs_->GetDict(kInstallPref), &install_error,
                            /*check_machine=*/false)) {
    install_ = std::move(*install);
  }
  if (const std::string& url = prefs_->GetString(kProxyPref); !url.empty()) {
    proxy_ = ProxySpec::Parse(url);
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

// A ProxyConfig that sends everything through the local relay, or nothing.
net::ProxyConfigWithAnnotation ProxyConfigFor(const ProxyRelay* relay) {
  net::ProxyConfig config = net::ProxyConfig::CreateDirect();
  if (relay) {
    config.proxy_rules().ParseFromString(
        "socks5://127.0.0.1:" + base::NumberToString(relay->port()));
  }
  return net::ProxyConfigWithAnnotation(config, kProxyTrafficAnnotation);
}

}  // namespace

const base::DictValue* Profile::imported_from() const {
  const base::DictValue& from = prefs_->GetDict(kImportedFromPref);
  return from.empty() ? nullptr : &from;
}

void Profile::SetImportedFrom(base::DictValue from) {
  prefs_->SetDict(kImportedFromPref, std::move(from));
  prefs_->CommitPendingWrite();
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

void Profile::SetProxy(std::optional<ProxySpec> proxy, bool save) {
  proxy_ = std::move(proxy);
  if (save && !temporary_) {
    prefs_->SetString(kProxyPref, proxy_ ? proxy_->ToUrl(true) : std::string());
    prefs_->CommitPendingWrite();  // a setting the person chose: keep it
  }
  if (proxy_ && relay_) {
    relay_->SetUpstream(*proxy_);
    return;
  }
  if (proxy_) {
    relay_ = ProxyRelay::Start(*proxy_);
  } else {
    relay_.reset();
  }
  if (proxy_config_client_.is_bound()) {
    proxy_config_client_->OnProxyConfigUpdated(ProxyConfigFor(relay_.get()));
  }
}

void Profile::ConfigureProxy(network::mojom::NetworkContextParams* params) {
  if (proxy_ && !relay_) {
    relay_ = ProxyRelay::Start(*proxy_);
  }
  params->initial_proxy_config = ProxyConfigFor(relay_.get());
  proxy_config_client_.reset();
  params->proxy_config_client_receiver =
      proxy_config_client_.BindNewPipeAndPassReceiver();
}

Profile::~Profile() {
  OpenProfiles().erase(this);
  NotifyWillBeDestroyed();
  BrowserContextDependencyManager::GetInstance()->DestroyBrowserContextServices(this);
  permission_manager_.reset();
  bluetooth_chooser_context_.reset();
  ShutdownStoragePartitions();
  if (cookie_settings_) {
    cookie_settings_->ShutdownOnUIThread();
  }
  settings_map_->ShutdownOnUIThread();
  prefs_->CommitPendingWrite();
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
  return nullptr;  // TODO(downloads surface)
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

}  // namespace tewaza
