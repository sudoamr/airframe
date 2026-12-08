#ifndef AIRSIDE_BROWSER_PERMISSIONS_H_
#define AIRSIDE_BROWSER_PERMISSIONS_H_

#include <memory>
#include <string>

#include "components/permissions/permission_manager.h"
#include "components/permissions/permissions_client.h"

namespace webrtc {
class MediaStreamDeviceEnumerator;
}

namespace airframe {

class Profile;

// The cameras and microphones, as Chrome's MediaCaptureDevicesDispatcher
// lists them for //components/webrtc.
webrtc::MediaStreamDeviceEnumerator* CaptureDeviceEnumerator();

// Permissions are Chrome's own: //components/permissions' PermissionManager
// with the permission contexts Chrome creates (the shared ones from
// //components, the rest as their //components base classes), answering from
// the //components content settings and their defaults. Only two small
// policies of //chrome contexts are carried over (background fetch, periodic
// background sync); see permissions.cc.

// The embedder side of //components/permissions (Chrome's is
// ChromePermissionsClient). One per process; created in BrowserMainParts.
class PermissionsClient : public permissions::PermissionsClient {
 public:
  PermissionsClient();
  PermissionsClient(const PermissionsClient&) = delete;
  PermissionsClient& operator=(const PermissionsClient&) = delete;
  ~PermissionsClient() override;

  // permissions::PermissionsClient:
  HostContentSettingsMap* GetSettingsMap(
      content::BrowserContext* browser_context) override;
  scoped_refptr<content_settings::CookieSettings> GetCookieSettings(
      content::BrowserContext* browser_context) override;
  bool IsSubresourceFilterActivated(content::BrowserContext* browser_context,
                                    const GURL& url) override;
  permissions::OriginKeyedPermissionActionService*
  GetOriginKeyedPermissionActionService(
      content::BrowserContext* browser_context) override;
  permissions::PermissionActionsHistory* GetPermissionActionsHistory(
      content::BrowserContext* browser_context) override;
  permissions::PermissionDecisionAutoBlocker* GetPermissionDecisionAutoBlocker(
      content::BrowserContext* browser_context) override;
  permissions::ObjectPermissionContextBase* GetChooserContext(
      content::BrowserContext* browser_context,
      ContentSettingsType type) override;
  std::unique_ptr<permissions::PermissionPrompt> CreatePrompt(
      content::WebContents* web_contents,
      permissions::PermissionPrompt::Delegate* delegate) override;
  // The OS's own permission for the app (system_permissions.h).
  bool HasDevicePermission(ContentSettingsType type) const override;
  bool CanRequestDevicePermission(ContentSettingsType type) const override;
  bool IsSystemDenied(ContentSettingsType type) const override;
  bool CanPromptSystemPermission(ContentSettingsType type) const override;
};

// The PermissionManager for a profile, with Chrome's permission contexts.
std::unique_ptr<permissions::PermissionManager> CreatePermissionManager(
    Profile* profile);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_PERMISSIONS_H_
