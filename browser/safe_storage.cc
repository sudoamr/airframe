#include "airside/browser/safe_storage.h"

#include <sys/stat.h>

#include <memory>
#include <utility>

#include "base/base64.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/rand_util.h"
#include "base/strings/string_util.h"
#include "base/task/thread_pool.h"
#include "components/os_crypt/async/browser/key_provider.h"
#include "components/os_crypt/async/browser/os_crypt_async.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "services/network/public/cpp/cookie_encryption_provider_impl.h"
#include "airside/app/host_config.h"
#include "third_party/boringssl/src/include/openssl/evp.h"

namespace airframe {

namespace {

constexpr std::string_view kTag = "v10";
constexpr std::string_view kSalt = "saltysalt";
constexpr unsigned kIterations = 1003;
constexpr char kKeyFile[] = "Safe Storage";

// Airframe's password: the host's (airframe_config_t), else one kept in
// <home>/Safe Storage, made as Chrome makes its keychain one: 128 random
// bits, base64.
std::string AirframePassword(const base::FilePath& home) {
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

// Hands OSCryptAsync Airframe's key, read off the UI thread.
class KeyFileProvider : public os_crypt_async::KeyProvider {
 public:
  explicit KeyFileProvider(base::FilePath home) : home_(std::move(home)) {}

  void GetKey(KeyCallback callback) override {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
        base::BindOnce(&AirframeSafeStorageKey, home_),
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

SafeStorageKey AirframeSafeStorageKey(const base::FilePath& home) {
  return DeriveSafeStorageKey(AirframePassword(home));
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

}  // namespace airframe
