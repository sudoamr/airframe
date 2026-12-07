#ifndef TEWAZA_BROWSER_PROFILE_H_
#define TEWAZA_BROWSER_PROFILE_H_

#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/scoped_refptr.h"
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
#include "services/network/public/mojom/proxy_config_with_annotation.mojom.h"
#include "services/device/public/mojom/time_zone_monitor.mojom.h"
#include "tewaza/browser/exit_location.h"
#include "tewaza/browser/install.h"
#include "tewaza/browser/proxy/proxy_relay.h"
#include "tewaza/browser/proxy/proxy_spec.h"

namespace tewaza {

class NotificationService;

// A profile: cookies, logins, storage. Always on disk (never off-the-record):
// incognito is detectable, a fresh normal profile isn't. Temporary profiles
// are normal profiles whose directory is deleted when their session closes.
class Profile : public content::BrowserContext {
 public:
  Profile(std::string id,
          std::string name,
          const base::FilePath& path,
          bool temporary);
  Profile(const Profile&) = delete;
  Profile& operator=(const Profile&) = delete;
  ~Profile() override;

  const std::string& id() const { return id_; }
  const std::string& name() const { return name_; }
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

  // The proxy this profile's traffic leaves through, if any (saved in its
  // prefs when `save`; the C API's hosts keep their own). It goes through a
  // local relay (proxy/proxy_relay.h); changing it takes effect for new
  // connections at once.
  const std::optional<ProxySpec>& proxy() const { return proxy_; }
  void SetProxy(std::optional<ProxySpec> proxy, bool save = true);
  // What makes this profile a particular Chrome install (install.h), saved in
  // its prefs. Set before its first renderer starts.
  const Install& install() const { return install_; }
  // Where its proxy exits, as last located (exit_location.h).
  const std::optional<ExitLocation>& exit() const { return exit_; }
  void set_exit(ExitLocation exit) { exit_ = std::move(exit); }
  void SetInstall(Install install);
  // Serves the profile's renderers its time zone; false if it has none of its
  // own (content then binds the machine's).
  bool BindTimeZoneMonitor(
      mojo::PendingReceiver<device::mojom::TimeZoneMonitor> receiver);

  // The browser profile it was copied from (profile.import): {browser,
  // browser_name, profile, profile_name, at}; null if none. In its prefs.
  const base::DictValue* imported_from() const;
  void SetImportedFrom(base::DictValue from);

  // Where its HTTP cache lives, as Chrome's GetUserCacheDirectory puts it:
  // ~/Library/Caches/… for a profile under ~/Library/Application Support/….
  base::FilePath CacheDir() const { return CacheDirFor(path_); }
  static base::FilePath CacheDirFor(const base::FilePath& path);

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
  const std::string id_;
  const std::string name_;
  const base::FilePath path_;
  const bool temporary_;
  std::unique_ptr<PrefService> prefs_;
  scoped_refptr<HostContentSettingsMap> settings_map_;
  scoped_refptr<content_settings::CookieSettings> cookie_settings_;
  std::unique_ptr<permissions::PermissionDecisionAutoBlocker> auto_blocker_;
  std::unique_ptr<permissions::PermissionActionsHistory> actions_history_;
  std::unique_ptr<permissions::OriginKeyedPermissionActionService> action_service_;
  std::unique_ptr<permissions::BluetoothChooserContext> bluetooth_chooser_context_;
  std::unique_ptr<permissions::PermissionManager> permission_manager_;
  std::unique_ptr<NotificationService> notification_service_;
  std::unique_ptr<content::ClientHintsControllerDelegate> client_hints_;
  class TimeZoneMonitor;
  Install install_;
  std::optional<ExitLocation> exit_;
  std::unique_ptr<TimeZoneMonitor> time_zone_monitor_;
  std::optional<ProxySpec> proxy_;
  std::unique_ptr<ProxyRelay> relay_;
  mojo::Remote<network::mojom::ProxyConfigClient> proxy_config_client_;
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_PROFILE_H_
