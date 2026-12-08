#ifndef AIRSIDE_SERVER_SAFE_STORAGE_H_
#define AIRSIDE_SERVER_SAFE_STORAGE_H_

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"

namespace airside::server {

// The password Airside's profiles encrypt cookies (and other secrets) with
// at rest, as Chrome's "Chrome Safe Storage": the server keeps it and gives
// it to the lib (airframe_config_t.safe_storage_password), so it can read
// and write profiles itself (browser import). It is in <home>/Safe Storage
// (0600), as the lib kept it before, rather than the keychain: Airside
// Server is ad-hoc signed, and a keychain item would ask the person for
// access again after every build. Made on first use as Chrome makes its
// own: 128 random bits, base64. Blocking (a small file). Called before
// airframe_main, so it must not read a base::Feature (there's no FeatureList
// yet).
std::string SafeStoragePassword(const base::FilePath& home);

// Chrome's encryption with it on a Mac (components/os_crypt,
// KeychainKeyProvider): an AES-128 key derived from the password
// (PBKDF2-HMAC-SHA1, salt "saltysalt", 1003 rounds), values stored as
// "v10" + AES-128-CBC with an IV of 16 spaces.
using SafeStorageKey = std::array<uint8_t, 16>;
SafeStorageKey DeriveSafeStorageKey(std::string_view password);
// "v10…" -> plaintext; nullopt if it isn't v10 or doesn't decrypt.
std::optional<std::vector<uint8_t>> DecryptV10(const SafeStorageKey& key,
                                               std::string_view data);
std::string EncryptV10(const SafeStorageKey& key,
                       const std::vector<uint8_t>& plaintext);

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_SAFE_STORAGE_H_
