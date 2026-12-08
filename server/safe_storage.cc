#include "airside/server/safe_storage.h"

#include <sys/stat.h>

#include "base/containers/span.h"
#include "base/files/file_util.h"
#include "base/rand_util.h"
#include "base/strings/string_util.h"
#include "base/strings/string_view_util.h"
#include "crypto/aes_cbc.h"
#include "third_party/boringssl/src/include/openssl/base64.h"
#include "third_party/boringssl/src/include/openssl/evp.h"

namespace airside::server {

namespace {

constexpr std::string_view kTag = "v10";
constexpr std::string_view kSalt = "saltysalt";
constexpr unsigned kIterations = 1003;
constexpr std::array<uint8_t, 16> kIv = {' ', ' ', ' ', ' ', ' ', ' ',
                                         ' ', ' ', ' ', ' ', ' ', ' ',
                                         ' ', ' ', ' ', ' '};
constexpr char kKeyFile[] = "Safe Storage";

}  // namespace

std::string SafeStoragePassword(const base::FilePath& home) {
  const base::FilePath file = home.Append(kKeyFile);
  std::string password;
  if (base::ReadFileToString(file, &password)) {
    password =
        std::string(base::TrimWhitespaceASCII(password, base::TRIM_ALL));
    if (!password.empty()) {
      return password;
    }
  }
  // Base64 from BoringSSL, not base::Base64Encode: this runs before
  // ContentMain makes the FeatureList, and that one reads a base::Feature
  // (kSimdutfBase64Encode), which crashes the process this early.
  const std::vector<uint8_t> bytes = base::RandBytesAsVector(16);
  size_t length = 0;
  EVP_EncodedLength(&length, bytes.size());  // with a trailing NUL
  password.assign(length, '\0');
  password.resize(EVP_EncodeBlock(reinterpret_cast<uint8_t*>(password.data()),
                                  bytes.data(), bytes.size()));
  base::CreateDirectory(home);
  base::WriteFile(file, password);
  chmod(file.value().c_str(), 0600);
  return password;
}

SafeStorageKey DeriveSafeStorageKey(std::string_view password) {
  SafeStorageKey key{};
  const base::span<const uint8_t> salt = base::as_byte_span(kSalt);
  PKCS5_PBKDF2_HMAC_SHA1(password.data(), password.size(), salt.data(),
                         salt.size(), kIterations, key.size(), key.data());
  return key;
}

std::optional<std::vector<uint8_t>> DecryptV10(const SafeStorageKey& key,
                                               std::string_view data) {
  if (!data.starts_with(kTag)) {
    return std::nullopt;
  }
  return crypto::aes_cbc::Decrypt(
      key, kIv, base::as_byte_span(data.substr(kTag.size())));
}

std::string EncryptV10(const SafeStorageKey& key,
                       const std::vector<uint8_t>& plaintext) {
  const std::vector<uint8_t> ciphertext =
      crypto::aes_cbc::Encrypt(key, kIv, plaintext);
  return std::string(kTag) + std::string(base::as_string_view(ciphertext));
}

}  // namespace airside::server
