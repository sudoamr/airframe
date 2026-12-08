#include "airside/browser/bluetooth.h"

#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/permissions/contexts/bluetooth_chooser_context.h"
#include "content/public/browser/bluetooth_chooser.h"
#include "content/public/browser/bluetooth_scanning_prompt.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/security_principal.h"
#include "content/public/browser/site_instance.h"
#include "content/public/browser/storage_partition.h"
#include "airside/browser/profile.h"
#include "url/origin.h"

namespace airframe {

namespace {

// A chooser (or scanning prompt) a person hasn't answered: open, no choice.
class OpenChooser : public content::BluetoothChooser {};
class OpenScanningPrompt : public content::BluetoothScanningPrompt {};

class ChooserClient : public permissions::BluetoothDelegateImpl::Client {
 public:
  permissions::BluetoothChooserContext* GetBluetoothChooserContext(
      content::RenderFrameHost* frame) override {
    return Profile::FromBrowserContext(frame->GetBrowserContext())
        ->bluetooth_chooser_context();
  }

  std::unique_ptr<content::BluetoothChooser> RunBluetoothChooser(
      content::RenderFrameHost*,
      const content::BluetoothChooser::EventHandler&) override {
    return std::make_unique<OpenChooser>();
  }

  std::unique_ptr<content::BluetoothScanningPrompt> ShowBluetoothScanningPrompt(
      content::RenderFrameHost*,
      const content::BluetoothScanningPrompt::EventHandler&) override {
    return std::make_unique<OpenScanningPrompt>();
  }

  void ShowBluetoothDevicePairDialog(
      content::RenderFrameHost*,
      const std::u16string&,
      content::BluetoothDelegate::PairPromptCallback callback,
      content::BluetoothDelegate::PairingKind,
      const std::optional<std::u16string>&) override {
    // Nobody types a PIN here: as if the dialog were cancelled.
    std::move(callback).Run(content::BluetoothDelegate::PairPromptResult(
        content::BluetoothDelegate::PairPromptStatus::kCancelled));
  }
};

HostContentSettingsMap* SettingsMap(content::BrowserContext* context) {
  return Profile::FromBrowserContext(context)->settings_map();
}

}  // namespace

BluetoothDelegate::BluetoothDelegate()
    : permissions::BluetoothDelegateImpl(std::make_unique<ChooserClient>()) {}

BluetoothDelegate::~BluetoothDelegate() = default;

// The rest is chrome/browser/bluetooth/chrome_bluetooth_delegate.cc.

bool BluetoothDelegate::MayUseBluetooth(content::RenderFrameHost* rfh) {
  if (rfh->GetSiteInstance()->GetSecurityPrincipal().IsGuest()) {
    return false;
  }
  if (rfh->GetStoragePartition() !=
      rfh->GetBrowserContext()->GetDefaultStoragePartition()) {
    return !rfh->GetLastCommittedURL().SchemeIsHTTPOrHTTPS();
  }
  return true;
}

BluetoothDelegate::AllowWebBluetoothResult BluetoothDelegate::AllowWebBluetooth(
    content::BrowserContext* browser_context,
    const url::Origin& requesting_origin,
    const url::Origin& embedding_origin) {
  if (SettingsMap(browser_context)
          ->GetContentSetting(requesting_origin.GetURL(), embedding_origin.GetURL(),
                              ContentSettingsType::BLUETOOTH_GUARD) ==
      CONTENT_SETTING_BLOCK) {
    return AllowWebBluetoothResult::kBlockPolicy;
  }
  return AllowWebBluetoothResult::kAllow;
}

std::string BluetoothDelegate::GetWebBluetoothBlocklist() {
  // Chrome adds entries from a field trial; without field trials, none.
  return std::string();
}

bool BluetoothDelegate::IsBluetoothScanningBlocked(
    content::BrowserContext* browser_context,
    const url::Origin& requesting_origin,
    const url::Origin& embedding_origin) {
  return SettingsMap(browser_context)
             ->GetContentSetting(requesting_origin.GetURL(),
                                 embedding_origin.GetURL(),
                                 ContentSettingsType::BLUETOOTH_SCANNING) ==
         CONTENT_SETTING_BLOCK;
}

void BluetoothDelegate::BlockBluetoothScanning(content::BrowserContext* browser_context,
                                               const url::Origin& requesting_origin,
                                               const url::Origin& embedding_origin) {
  SettingsMap(browser_context)
      ->SetContentSettingDefaultScope(requesting_origin.GetURL(),
                                      embedding_origin.GetURL(),
                                      ContentSettingsType::BLUETOOTH_SCANNING,
                                      CONTENT_SETTING_BLOCK);
}

}  // namespace airframe
