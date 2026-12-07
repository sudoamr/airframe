#include "tewaza/browser/safe_storage.h"

#include <sys/stat.h>

#include <memory>
#include <utility>

#include "base/base64.h"
#include "base/containers/span.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/rand_util.h"
#include "base/strings/string_util.h"
#include "base/task/thread_pool.h"
#include "components/os_crypt/async/browser/key_provider.h"
#include "components/os_crypt/async/browser/os_crypt_async.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "crypto/aes_cbc.h"
#include "services/network/public/cpp/cookie_encryption_provider_impl.h"
#include "tewaza/app/host_config.h"
#include "third_party/boringssl/src/include/openssl/evp.h"

namespace tewaza {

namespace {

constexpr std::string_view kTag = "v10";
constexpr std::string_view kSalt = "saltysalt";
constexpr unsigned kIterations = 1003;
constexpr std::array<uint8_t, 16> kIv = {' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ',
                                         ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
constexpr char kKeyFile[] = "Safe Storage";

// Tewaza's password: the host's (tewaza_config_t), else one kept in
// <home>/Safe Storage, made as Chrome makes its keychain one: 128 random
// bits, base64.
std::string TewazaPassword(const base::FilePath& home) {
  if (const std::string& given = GetHostConfig().safe_storage_password;
      !given.empty()) {
    return given;
  }
  const base::FilePath file = home.Append(kKeyFile);
  std::string password;
  if (base::ReadFileToString(file, &password)) {
    password = std::string(base::TrimWhitespaceASCII(password, base::TRIM_ALL));
    if (!password.empty()) {
      return password;
    }
  }
  password = base::Base64Encode(base::RandBytesAsVector(16));
  base::CreateDirectory(home);
  base::WriteFile(file, password);
  chmod(file.value().c_str(), 0600);
  return password;
}

// Hands OSCryptAsync Tewaza's key, read off the UI thread.
class KeyFileProvider : public os_crypt_async::KeyProvider {
 public:
  explicit KeyFileProvider(base::FilePath home) : home_(std::move(home)) {}

  void GetKey(KeyCallback callback) override {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
        base::BindOnce(&TewazaSafeStorageKey, home_),
        base::BindOnce(
            [](KeyCallback callback, SafeStorageKey key) {
              std::move(callback).Run(
                  std::string(kTag),
                  os_crypt_async::Encryptor::Key(
                      key, os_crypt_async::mojom::Algorithm::kAES128CBC));
            },
            std::move(callback)));
  }

  bool UseForEncryption() override { return true; }

 private:
  const base::FilePath home_;
};

}  // namespace

SafeStorageKey DeriveSafeStorageKey(std::string_view password) {
  SafeStorageKey key{};
  PKCS5_PBKDF2_HMAC_SHA1(password.data(), password.size(),
                         reinterpret_cast<const uint8_t*>(kSalt.data()), kSalt.size(),
                         kIterations, key.size(), key.data());
  return key;
}

std::optional<std::vector<uint8_t>> DecryptV10(const SafeStorageKey& key,
                                               std::string_view data) {
  if (!data.starts_with(kTag)) {
    return std::nullopt;
  }
  return crypto::aes_cbc::Decrypt(key, kIv,
                                  base::as_byte_span(data.substr(kTag.size())));
}

std::string EncryptV10(const SafeStorageKey& key,
                       const std::vector<uint8_t>& plaintext) {
  const std::vector<uint8_t> ciphertext = crypto::aes_cbc::Encrypt(key, kIv, plaintext);
  return std::string(kTag) + std::string(base::as_string_view(ciphertext));
}

SafeStorageKey TewazaSafeStorageKey(const base::FilePath& home) {
  return DeriveSafeStorageKey(TewazaPassword(home));
}

mojo::PendingRemote<network::mojom::CookieEncryptionProvider>
NewCookieEncryptionProvider(const base::FilePath& home) {
  // One for the process, as Chrome's SystemNetworkContextManager keeps one.
  static base::NoDestructor<os_crypt_async::OSCryptAsync> os_crypt([&] {
    std::vector<std::pair<size_t, std::unique_ptr<os_crypt_async::KeyProvider>>>
        providers;
    providers.emplace_back(/*precedence=*/10u,
                           std::make_unique<KeyFileProvider>(home));
    return providers;
  }());
  static base::NoDestructor<::CookieEncryptionProviderImpl> provider(
      os_crypt.get());
  return provider->BindNewRemote();
}

}  // namespace tewaza
