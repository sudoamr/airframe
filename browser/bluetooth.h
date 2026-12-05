#ifndef TEWAZA_BROWSER_BLUETOOTH_H_
#define TEWAZA_BROWSER_BLUETOOTH_H_

#include <memory>

#include "components/permissions/bluetooth_delegate_impl.h"

namespace tewaza {

// Web Bluetooth as Chrome does it: //components/permissions'
// BluetoothDelegateImpl (Chrome's ChromeBluetoothDelegate's base) with
// ChromeBluetoothDelegate's checks. Device choosers stay open, as a chooser
// a person hasn't picked from yet.
class BluetoothDelegate : public permissions::BluetoothDelegateImpl {
 public:
  BluetoothDelegate();
  ~BluetoothDelegate() override;

  // permissions::BluetoothDelegateImpl (as ChromeBluetoothDelegate):
  bool MayUseBluetooth(content::RenderFrameHost* rfh) override;
  AllowWebBluetoothResult AllowWebBluetooth(
      content::BrowserContext* browser_context,
      const url::Origin& requesting_origin,
      const url::Origin& embedding_origin) override;
  std::string GetWebBluetoothBlocklist() override;
  bool IsBluetoothScanningBlocked(content::BrowserContext* browser_context,
                                  const url::Origin& requesting_origin,
                                  const url::Origin& embedding_origin) override;
  void BlockBluetoothScanning(content::BrowserContext* browser_context,
                              const url::Origin& requesting_origin,
                              const url::Origin& embedding_origin) override;
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_BLUETOOTH_H_
