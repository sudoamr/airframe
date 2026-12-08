#include "airside/browser/prefs.h"

#include "base/files/file_path.h"
#include "components/blocked_content/safe_browsing_triggered_popup_blocker.h"
#include "components/content_settings/core/browser/cookie_settings.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/permissions/permission_actions_history.h"
#include "components/pref_registry/pref_registry_syncable.h"
#include "components/prefs/in_memory_pref_store.h"
#include "components/prefs/json_pref_store.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/pref_service_factory.h"
#include "airside/browser/external_protocol.h"
#include "airside/browser/webauthn.h"
#include "components/keyed_service/content/browser_context_dependency_manager.h"

namespace airframe {

std::unique_ptr<PrefService> CreateProfilePrefs(const base::FilePath& profile_path,
                                                bool temporary) {
  auto registry = base::MakeRefCounted<user_prefs::PrefRegistrySyncable>();
  HostContentSettingsMap::RegisterProfilePrefs(registry.get());
  content_settings::CookieSettings::RegisterProfilePrefs(registry.get());
  permissions::PermissionActionsHistory::RegisterProfilePrefs(registry.get());
  RegisterExternalProtocolPrefs(registry.get());
  WebAuthnDelegate::RegisterProfilePrefs(registry.get());
  registry->RegisterDictionaryPref("airframe.install");
  // Its name before the rename to Airside (profile.cc moves it).
  registry->RegisterDictionaryPref("tewaza.install");
  // The prefs of every keyed-service factory (Chrome: RegisterProfilePrefs).
  BrowserContextDependencyManager::GetInstance()->RegisterProfilePrefsForServices(
      registry.get());
  blocked_content::SafeBrowsingTriggeredPopupBlocker::RegisterProfilePrefs(
      registry.get());

  PrefServiceFactory factory;
  if (temporary) {
    factory.set_user_prefs(base::MakeRefCounted<InMemoryPrefStore>());
  } else {
    factory.set_user_prefs(base::MakeRefCounted<JsonPrefStore>(
        profile_path.Append(FILE_PATH_LITERAL("Preferences"))));
  }
  return factory.Create(std::move(registry));
}

}  // namespace airframe
