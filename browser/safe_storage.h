#ifndef AIRSIDE_BROWSER_SAFE_STORAGE_H_
#define AIRSIDE_BROWSER_SAFE_STORAGE_H_

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "services/network/public/mojom/cookie_encryption_provider.mojom.h"

namespace airframe {

// Chrome's encryption of cookies (and other secrets) at rest on a Mac
// (components/os_crypt, KeychainKeyProvider): a random password kept by the
// browser ("Chrome Safe Storage" in the keychain), an AES-128 key derived
// from it (PBKDF2-HMAC-SHA1, salt "saltysalt", 1003 rounds), values stored as
// "v10" + AES-128-CBC with an IV of 16 spaces (OSCryptAsync's Encryptor).
//
// The host can give Airframe's password (airframe_config_t; the server does, and
// reads profiles with it: server/safe_storage.h). Otherwise it lives
// in <home>/Safe Storage (0600) rather than the keychain: Airside Server.app is
// ad-hoc signed, and a keychain item would ask the person for access again
// after every build. The stored format is Chrome's.

using SafeStorageKey = std::array<uint8_t, 16>;

SafeStorageKey DeriveSafeStorageKey(std::string_view password);

// Airframe's own key (created on first use). Blocking: not on the UI thread.
SafeStorageKey AirframeSafeStorageKey(const base::FilePath& home);

// For a profile's network context: encrypts its cookies with Airframe's key,
// as Chrome's CookieEncryptionProviderImpl does with Chrome's.
mojo::PendingRemote<network::mojom::CookieEncryptionProvider>
NewCookieEncryptionProvider(const base::FilePath& home);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_SAFE_STORAGE_H_
