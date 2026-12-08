#ifndef AIRSIDE_BROWSER_PROFILE_H_
#define AIRSIDE_BROWSER_PROFILE_H_

#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/client_hints_controller_delegate.h"

class HostContentSettingsMap;
class PrefService;

namespace content_settings {
class CookieSettings;
}

namespace permissions {
class OriginKeyedPermissionActionService;
class PermissionActionsHistory;
class PermissionDecisionAutoBlocker;
class BluetoothChooserContext;
class PermissionManager;
}

#include "mojo/public/cpp/bindings/remote.h"
#include "services/network/public/mojom/network_context.mojom-forward.h"
#include "net/proxy_resolution/proxy_config_with_annotation.h"
#include "services/network/public/mojom/proxy_config_with_annotation.mojom.h"
#include "services/device/public/mojom/time_zone_monitor.mojom.h"
#include "airside/browser/downloads.h"
#include "airside/browser/install.h"
#include "airside/browser/proxy/proxy_relay.h"
#include "airside/browser/proxy/proxy_spec.h"

namespace airframe {

class NotificationService;
class SharedWorkers;

// A profile: cookies, logins, storage. Always on disk (never off-the-record):
// incognito is detectable, a fresh normal profile isn't. Temporary profiles
// are normal profiles whose directory is deleted when the server closes them.
class Profile : public content::BrowserContext {
 public:
  Profile(const base::FilePath& path, bool temporary);
  Profile(const Profile&) = delete;
  Profile& operator=(const Profile&) = delete;
  ~Profile() override;

  bool temporary() const { return temporary_; }

  // Every open profile (App::Quit writes their cookies to disk).
  static std::vector<Profile*> All();

  // Every BrowserContext here is a Profile.
  static Profile* FromBrowserContext(content::BrowserContext* context) {
    return static_cast<Profile*>(context);
  }

  // The //components services Chrome attaches to a profile.
  PrefService* prefs() { return prefs_.get(); }
  HostContentSettingsMap* settings_map() { return settings_map_.get(); }
  scoped_refptr<content_settings::CookieSettings> cookie_settings();
  permissions::PermissionDecisionAutoBlocker* permission_auto_blocker() {
    return auto_blocker_.get();
  }
  permissions::PermissionActionsHistory* permission_actions_history() {
    return actions_history_.get();
  }
  permissions::OriginKeyedPermissionActionService* permission_action_service() {
    return action_service_.get();
  }
  permissions::BluetoothChooserContext* bluetooth_chooser_context();
  // Its shared workers and their clients (network/shared_workers.h), made
  // on first use.
  SharedWorkers* shared_workers();

  // The proxy this profile's traffic leaves through, if any (not saved:
  // the host keeps proxies). It goes through a local relay
  // (proxy/proxy_relay.h). A change never mixes routes: what used the old
  // route closes (its relay's connections, socket pools, HTTP/2 and QUIC
  // sessions, requests and WebSockets still out, the host cache) before
  // anything goes over the new one. Unreachable, requests fail; they never
  // go direct.
  const std::optional<ProxySpec>& proxy() const { return proxy_; }
  void SetProxy(std::optional<ProxySpec> proxy);
  // What makes this profile a particular Chrome install (install.h), saved in
  // its prefs. Set before its first renderer starts.
  const Install& install() const { return install_; }
  void SetInstall(Install install);
  // Serves the profile's renderers its time zone; false if it has none of its
  // own (content then binds the machine's).
  bool BindTimeZoneMonitor(
      mojo::PendingReceiver<device::mojom::TimeZoneMonitor> receiver);

  // Where its HTTP cache lives, as Chrome's GetUserCacheDirectory puts it:
  // ~/Library/Caches/… for a profile under ~/Library/Application Support/….
  base::FilePath CacheDir() const { return CacheDirFor(path_); }
  static base::FilePath CacheDirFor(const base::FilePath& path);

  // Its downloads (downloads.h): made with its download manager, on its
  // first download. `emit` gets their events.
  Downloads* downloads() { return downloads_.get(); }
  void SetDownloadEvents(Downloads::EmitCallback emit);

  // The network context's proxy settings (BrowserClient::
  // ConfigureNetworkContextParams).
  void ConfigureProxy(network::mojom::NetworkContextParams* params);

  // content::BrowserContext:
  base::FilePath GetPath() const override;
  std::unique_ptr<content::ZoomLevelDelegate> CreateZoomLevelDelegate(
      const base::FilePath& partition_path) override;
  bool IsOffTheRecord() override;
  content::DownloadManagerDelegate* GetDownloadManagerDelegate() override;
  content::BrowserPluginGuestManager* GetGuestManager() override;
  storage::SpecialStoragePolicy* GetSpecialStoragePolicy() override;
  content::PlatformNotificationService* GetPlatformNotificationService()
      override;
  content::PushMessagingService* GetPushMessagingService() override;
  content::StorageNotificationService* GetStorageNotificationService()
      override;
  content::SSLHostStateDelegate* GetSSLHostStateDelegate() override;
  content::PermissionControllerDelegate* GetPermissionControllerDelegate()
      override;
  content::ReduceAcceptLanguageControllerDelegate*
  GetReduceAcceptLanguageControllerDelegate() override;
  content::ClientHintsControllerDelegate* GetClientHintsControllerDelegate()
      override;
  content::BackgroundFetchDelegate* GetBackgroundFetchDelegate() override;
  content::BackgroundSyncController* GetBackgroundSyncController() override;
  content::BrowsingDataRemoverDelegate* GetBrowsingDataRemoverDelegate()
      override;

 private:
  // The network context's proxy config for the route now.
  net::ProxyConfigWithAnnotation ProxyConfig() const;
  // The network service has route `route`'s config: close the old route's
  // connections, then release the new relay.
  void OnRouteApplied(int route);
  void OnOldRouteClosed(int route);

  const base::FilePath path_;
  const bool temporary_;
  std::unique_ptr<PrefService> prefs_;
  scoped_refptr<HostContentSettingsMap> settings_map_;
  scoped_refptr<content_settings::CookieSettings> cookie_settings_;
  std::unique_ptr<permissions::PermissionDecisionAutoBlocker> auto_blocker_;
  std::unique_ptr<permissions::PermissionActionsHistory> actions_history_;
  std::unique_ptr<permissions::OriginKeyedPermissionActionService> action_service_;
  std::unique_ptr<permissions::BluetoothChooserContext> bluetooth_chooser_context_;
  std::unique_ptr<SharedWorkers> shared_workers_;
  std::unique_ptr<permissions::PermissionManager> permission_manager_;
  std::unique_ptr<NotificationService> notification_service_;
  std::unique_ptr<content::ClientHintsControllerDelegate> client_hints_;
  class TimeZoneMonitor;
  Install install_;
  std::unique_ptr<TimeZoneMonitor> time_zone_monitor_;
  std::optional<ProxySpec> proxy_;
  std::unique_ptr<ProxyRelay> relay_;
  int route_ = 0;  // counts proxy changes
  mojo::Remote<network::mojom::ProxyConfigClient> proxy_config_client_;
  Downloads::EmitCallback download_events_;
  std::unique_ptr<Downloads> downloads_;
  base::WeakPtrFactory<Profile> weak_factory_{this};
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_PROFILE_H_
