#ifndef TEWAZA_BROWSER_SAFE_STORAGE_H_
#define TEWAZA_BROWSER_SAFE_STORAGE_H_

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "services/network/public/mojom/cookie_encryption_provider.mojom.h"

namespace tewaza {

// Chrome's encryption of cookies (and other secrets) at rest on a Mac
// (components/os_crypt, KeychainKeyProvider): a random password kept by the
// browser ("Chrome Safe Storage" in the keychain), an AES-128 key derived
// from it (PBKDF2-HMAC-SHA1, salt "saltysalt", 1003 rounds), values stored as
// "v10" + AES-128-CBC with an IV of 16 spaces.
//
// The host can give Tewaza's password (tewaza_config_t). Otherwise it lives
// in <home>/Safe Storage (0600) rather than the keychain: Tewaza Server is
// ad-hoc signed, and a keychain item would ask the person for access again
// after every build. The stored format is Chrome's.

using SafeStorageKey = std::array<uint8_t, 16>;

SafeStorageKey DeriveSafeStorageKey(std::string_view password);
// "v10…" -> plaintext; nullopt if it isn't v10 or doesn't decrypt.
std::optional<std::vector<uint8_t>> DecryptV10(const SafeStorageKey& key,
                                               std::string_view data);
std::string EncryptV10(const SafeStorageKey& key,
                       const std::vector<uint8_t>& plaintext);

// Tewaza's own key (created on first use). Blocking: not on the UI thread.
SafeStorageKey TewazaSafeStorageKey(const base::FilePath& home);

// For a profile's network context: encrypts its cookies with Tewaza's key,
// as Chrome's CookieEncryptionProviderImpl does with Chrome's.
mojo::PendingRemote<network::mojom::CookieEncryptionProvider>
NewCookieEncryptionProvider(const base::FilePath& home);

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_SAFE_STORAGE_H_
