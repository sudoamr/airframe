#include "airside/server/browser_import.h"

#import <AppKit/AppKit.h>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>

#include "base/apple/foundation_util.h"
#include "base/containers/span.h"
#include "base/environment.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/string_view_util.h"
#include "base/strings/sys_string_conversions.h"
#include "crypto/apple/keychain_v2.h"
#include "sql/database.h"
#include "sql/statement.h"
#include "sql/transaction.h"
#include "airside/server/safe_storage.h"
#include "third_party/leveldatabase/env_chromium.h"
#include "third_party/leveldatabase/src/include/leveldb/db.h"

namespace airside::server {

namespace {

// Where each keeps its profiles and its cookie password (each sets its own
// keychain item; Helium's isn't named like the others').
constexpr auto kBrowsers = std::to_array<KnownBrowser>({
    {"chrome", "Google Chrome", "Google/Chrome", "Chrome Safe Storage", "Chrome",
     "com.google.Chrome"},
    {"chrome-beta", "Google Chrome Beta", "Google/Chrome Beta", "Chrome Safe Storage",
     "Chrome", "com.google.Chrome.beta"},
    {"chrome-dev", "Google Chrome Dev", "Google/Chrome Dev", "Chrome Safe Storage",
     "Chrome", "com.google.Chrome.dev"},
    {"chrome-canary", "Google Chrome Canary", "Google/Chrome Canary",
     "Chrome Safe Storage", "Chrome", "com.google.Chrome.canary"},
    {"dia", "Dia", "Dia/User Data", "Dia Safe Storage", "Dia", "company.thebrowser.dia"},
    {"arc", "Arc", "Arc/User Data", "Arc Safe Storage", "Arc",
     "company.thebrowser.Browser"},
    {"helium", "Helium", "net.imput.helium", "Helium Storage Key", "Helium",
     "net.imput.helium"},
    {"comet", "Comet", "Comet", "Comet Safe Storage", "Comet", "ai.perplexity.comet"},
    {"brave", "Brave", "BraveSoftware/Brave-Browser", "Brave Safe Storage", "Brave",
     "com.brave.Browser"},
    {"edge", "Microsoft Edge", "Microsoft Edge", "Microsoft Edge Safe Storage",
     "Microsoft Edge", "com.microsoft.edgemac"},
    {"vivaldi", "Vivaldi", "Vivaldi", "Vivaldi Safe Storage", "Vivaldi",
     "com.vivaldi.Vivaldi"},
    {"chromium", "Chromium", "Chromium", "Chromium Safe Storage", "Chromium",
     "org.chromium.Chromium"},
});

// The newest cookie database Airside's network service reads.
constexpr int kNewestCookieVersion = 24;

// The browser tests use (AIRSIDE_TEST_BROWSER): no keychain item, no app.
constexpr KnownBrowser kTestBrowser = {"test", "Test Browser", "", "", "", ""};
constexpr char kTestBrowserVar[] = "AIRSIDE_TEST_BROWSER";
// Its cookie password, in its folder.
constexpr char kTestPasswordFile[] = "Safe Storage";

bool IsTestBrowser(const KnownBrowser& browser) {
  return &browser == &kTestBrowser;
}

base::FilePath TestBrowserDir() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  std::optional<std::string> dir = env->GetVar(kTestBrowserVar);
  return dir ? base::FilePath(*dir) : base::FilePath();
}

base::FilePath AppSupport() {
  return base::apple::NSStringToFilePath(NSSearchPathForDirectoriesInDomains(
      NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject);
}

// Where the browser keeps its profiles.
base::FilePath UserDataOf(const KnownBrowser& browser) {
  if (IsTestBrowser(browser)) {
    return TestBrowserDir();
  }
  return AppSupport().Append(browser.user_data);
}

std::optional<base::DictValue> ReadJson(const base::FilePath& file) {
  std::string text;
  if (!base::ReadFileToString(file, &text)) {
    return std::nullopt;
  }
  return base::JSONReader::ReadDict(text, base::JSON_PARSE_RFC);
}

bool IsRunning(const KnownBrowser& browser) {
  if (IsTestBrowser(browser)) {
    return false;
  }
  return [NSRunningApplication
             runningApplicationsWithBundleIdentifier:base::SysUTF8ToNSString(
                                                         browser.bundle_id)]
             .count > 0;
}

std::vector<BrowserProfile> ProfilesOf(const base::FilePath& user_data) {
  std::vector<BrowserProfile> profiles;
  std::optional<base::DictValue> local_state = ReadJson(user_data.Append("Local State"));
  const base::DictValue* cache =
      local_state ? local_state->FindDictByDottedPath("profile.info_cache") : nullptr;
  if (!cache) {
    return profiles;
  }
  for (const auto [dir, value] : *cache) {
    const base::DictValue* info = value.GetIfDict();
    if (!info || !base::PathExists(user_data.Append(dir).Append("Preferences"))) {
      continue;
    }
    BrowserProfile profile;
    profile.dir = dir;
    if (const std::string* name = info->FindString("name")) {
      profile.name = *name;
    }
    if (const std::string* email = info->FindString("user_name")) {
      profile.email = *email;
    }
    profiles.push_back(std::move(profile));
  }
  std::ranges::sort(profiles, {}, &BrowserProfile::dir);
  return profiles;
}

// The password a browser encrypts its cookies with, from its keychain item
// (the person allows it in the keychain's prompt).
std::optional<std::string> BrowserPassword(const KnownBrowser& browser) {
  if (IsTestBrowser(browser)) {
    std::string password;
    if (!base::ReadFileToString(TestBrowserDir().Append(kTestPasswordFile),
                                &password)) {
      return std::nullopt;
    }
    password =
        std::string(base::TrimWhitespaceASCII(password, base::TRIM_ALL));
    return password.empty() ? std::nullopt
                            : std::optional<std::string>(password);
  }
  auto password = crypto::apple::KeychainV2::GetInstance().FindGenericPassword(
      browser.keychain_service, browser.keychain_account);
  if (!password.has_value() || password->empty()) {
    return std::nullopt;
  }
  return std::string(base::as_string_view(*password));
}

bool CopyEntry(const base::FilePath& from, const base::FilePath& to) {
  if (base::DirectoryExists(from)) {
    return base::CopyDirectory(from, to, /*recursive=*/true);
  }
  if (base::PathExists(from)) {
    return base::CopyFile(from, to);
  }
  return true;  // the browser doesn't have one: nothing to copy
}

// A consistent copy of a SQLite database the browser may have open: one
// read transaction (VACUUM INTO), on a connection that doesn't take the
// exclusive lock Chromium's own connections do (that would lock the browser
// out of its own database).
bool SnapshotSqlite(const base::FilePath& from, const base::FilePath& to) {
  sql::Database source(sql::DatabaseOptions()
                           .set_read_only(true)
                           .set_exclusive_locking(false),
                       sql::Database::Tag("Cookie"));
  if (!source.Open(from)) {
    return false;
  }
  std::string path = to.value();
  base::ReplaceSubstringsAfterOffset(&path, 0, "'", "''");
  return source.Execute("VACUUM INTO '" + path + "'");
}

// Whether the LevelDB database in `dir` opens.
bool LevelDBOpens(const base::FilePath& dir) {
  leveldb_env::Options options;
  options.create_if_missing = false;
  options.paranoid_checks = true;
  std::unique_ptr<leveldb::DB> db;
  return leveldb_env::OpenDB(options, dir.AsUTF8Unsafe(), &db).ok();
}

// Checks every LevelDB database copied from `from` into `to` (the browser
// keeps them open, so a copy can catch one mid-write): copied again once if
// it doesn't open, left out if it still doesn't. Returns how many were left
// out.
int CheckLevelDBs(const base::FilePath& from, const base::FilePath& to) {
  std::vector<base::FilePath> databases;
  base::FileEnumerator files(to, /*recursive=*/true, base::FileEnumerator::FILES,
                             FILE_PATH_LITERAL("CURRENT"));
  for (base::FilePath current = files.Next(); !current.empty(); current = files.Next()) {
    databases.push_back(current.DirName());
  }
  int skipped = 0;
  for (const base::FilePath& copy : databases) {
    if (LevelDBOpens(copy)) {
      continue;
    }
    base::FilePath relative;
    to.AppendRelativePath(copy, &relative);
    base::DeletePathRecursively(copy);
    if (base::CopyDirectory(from.Append(relative), copy.DirName(), /*recursive=*/true) &&
        LevelDBOpens(copy)) {
      continue;
    }
    base::DeletePathRecursively(copy);
    ++skipped;
  }
  return skipped;
}

// Re-encrypts every cookie in the copied database from the browser's key to
// Airside's. Values carry the same plaintext (with the domain hash the
// cookie store checks), so the cookies are what the browser had.
base::expected<int, std::string> RekeyCookies(const base::FilePath& db_path,
                                              const SafeStorageKey& from,
                                              const SafeStorageKey& to,
                                              const std::string& browser_name) {
  sql::Database db(sql::DatabaseOptions(), sql::Database::Tag("Cookie"));
  if (!db.Open(db_path)) {
    return base::unexpected("can't open the copied cookies");
  }
  {
    sql::Statement version(db.GetUniqueStatement(
        "SELECT value FROM meta WHERE key='version'"));
    if (version.Step()) {
      int number = 0;
      if (base::StringToInt(version.ColumnStringView(0), &number) &&
          number > kNewestCookieVersion) {
        return base::unexpected(browser_name +
                                "'s cookies come from a newer Chromium than "
                                "Airside's; update Airside first");
      }
    }
  }
  struct Row {
    int64_t id;
    std::string value;
  };
  std::vector<Row> rows;
  {
    sql::Statement select(db.GetUniqueStatement(
        "SELECT rowid, encrypted_value FROM cookies WHERE length(encrypted_value) > 0"));
    while (select.Step()) {
      rows.push_back({select.ColumnInt64(0), std::string(select.ColumnBlobAsString(1))});
    }
  }
  sql::Transaction transaction(&db);
  if (!transaction.Begin()) {
    return base::unexpected("can't write the copied cookies");
  }
  int rekeyed = 0;
  std::vector<int64_t> failed;
  for (const Row& row : rows) {
    std::optional<std::vector<uint8_t>> plain = DecryptV10(from, row.value);
    if (!plain) {
      failed.push_back(row.id);
      continue;
    }
    sql::Statement update(db.GetUniqueStatement(
        "UPDATE cookies SET encrypted_value=? WHERE rowid=?"));
    update.BindBlob(0, EncryptV10(to, *plain));
    update.BindInt64(1, row.id);
    if (update.Run()) {
      ++rekeyed;
    }
  }
  if (!rows.empty() && rekeyed == 0) {
    return base::unexpected("couldn't decrypt " + browser_name +
                            "'s cookies with its keychain password");
  }
  // A cookie that didn't decrypt can't be read by anyone: drop it.
  for (int64_t id : failed) {
    sql::Statement drop(db.GetUniqueStatement("DELETE FROM cookies WHERE rowid=?"));
    drop.BindInt64(0, id);
    std::ignore = drop.Run();
  }
  if (!transaction.Commit()) {
    return base::unexpected("can't write the copied cookies");
  }
  return rekeyed;
}

// What the browser's profile says about its install: its languages and
// window.
void ReadInstall(const base::FilePath& profile, ImportResult& result) {
  std::optional<base::DictValue> prefs = ReadJson(profile.Append("Preferences"));
  if (!prefs) {
    return;
  }
  if (const std::string* languages = prefs->FindStringByDottedPath("intl.accept_languages")) {
    result.accept_languages = *languages;
  }
  if (const base::DictValue* place = prefs->FindDictByDottedPath("browser.window_placement")) {
    const int left = place->FindInt("left").value_or(0);
    const int top = place->FindInt("top").value_or(0);
    const int right = place->FindInt("right").value_or(0);
    const int bottom = place->FindInt("bottom").value_or(0);
    if (right - left >= 500 && bottom - top >= 300) {
      result.window_x = left;
      result.window_y = top;
      result.window_width = right - left;
      result.window_height = bottom - top;
    }
  }
}

// The browser profile's name, from the browser's Local State.
std::string ProfileName(const base::FilePath& user_data,
                        const std::string& dir) {
  for (const BrowserProfile& profile : ProfilesOf(user_data)) {
    if (profile.dir == dir) {
      return profile.name;
    }
  }
  return std::string();
}

}  // namespace

std::string HostAppearance() {
  // The global domain: the server pins its own appearance (stock_mac.h).
  NSString* style = [NSUserDefaults.standardUserDefaults
      persistentDomainForName:NSGlobalDomain][@"AppleInterfaceStyle"];
  return [style isEqualToString:@"Dark"] ? "dark" : "light";
}

const KnownBrowser* FindKnownBrowser(const std::string& id) {
  if (id == kTestBrowser.id && !TestBrowserDir().empty()) {
    return &kTestBrowser;
  }
  for (const KnownBrowser& browser : kBrowsers) {
    if (id == browser.id) {
      return &browser;
    }
  }
  return nullptr;
}

std::vector<InstalledBrowser> FindBrowsers() {
  std::vector<InstalledBrowser> found;
  std::vector<const KnownBrowser*> known;
  for (const KnownBrowser& browser : kBrowsers) {
    known.push_back(&browser);
  }
  if (!TestBrowserDir().empty()) {
    known.push_back(&kTestBrowser);
  }
  for (const KnownBrowser* browser_ptr : known) {
    const KnownBrowser& browser = *browser_ptr;
    InstalledBrowser installed;
    installed.browser = &browser;
    installed.user_data = UserDataOf(browser);
    installed.profiles = ProfilesOf(installed.user_data);
    if (installed.profiles.empty()) {
      continue;
    }
    installed.running = IsRunning(browser);
    found.push_back(std::move(installed));
  }
  return found;
}

base::Value BrowsersJson(const std::vector<InstalledBrowser>& browsers) {
  base::ListValue list;
  for (const InstalledBrowser& b : browsers) {
    base::ListValue profiles;
    for (const BrowserProfile& p : b.profiles) {
      profiles.Append(base::DictValue()
                          .Set("dir", p.dir)
                          .Set("name", p.name)
                          .Set("email", p.email));
    }
    list.Append(base::DictValue()
                    .Set("id", b.browser->id)
                    .Set("name", b.browser->name)
                    .Set("running", b.running)
                    .Set("profiles", std::move(profiles)));
  }
  return base::Value(std::move(list));
}

base::expected<ImportResult, std::string> ImportBrowserProfile(
    const std::string& browser_id,
    const std::string& profile_dir,
    const base::FilePath& dest,
    const std::string& safe_storage_password) {
  const KnownBrowser* browser = FindKnownBrowser(browser_id);
  if (!browser) {
    return base::unexpected("unknown browser " + browser_id);
  }
  const base::FilePath user_data = UserDataOf(*browser);
  const base::FilePath source = user_data.Append(profile_dir);
  if (profile_dir.empty() || profile_dir.find('/') != std::string::npos ||
      !base::PathExists(source.Append("Preferences"))) {
    return base::unexpected(std::string(browser->name) + " has no profile " + profile_dir);
  }
  ImportResult result;
  result.browser_was_running = IsRunning(*browser);
  std::optional<std::string> password = BrowserPassword(*browser);
  if (!password) {
    return base::unexpected(std::string("No access to ") + browser->name +
                            "'s cookie key (keychain item “" +
                            browser->keychain_service + "”): allow it when asked");
  }
  if (!base::CreateDirectory(dest)) {
    return base::unexpected("can't create " + dest.value());
  }
  // Signed-in sites and their storage; not caches, history or extensions.
  if (base::PathExists(source.Append("Cookies")) &&
      !SnapshotSqlite(source.Append("Cookies"), dest.Append("Cookies"))) {
    return base::unexpected(std::string("can't read ") + browser->name + "'s cookies");
  }
  // Written whole by the browser (renamed into place): plain copies.
  for (const char* file : {"Network Persistent State", "TransportSecurity"}) {
    if (!CopyEntry(source.Append(file), dest.Append(file))) {
      return base::unexpected(std::string("can't copy ") + file);
    }
  }
  for (const char* store : {"Local Storage", "IndexedDB", "WebStorage"}) {
    if (!CopyEntry(source.Append(store), dest.Append(store))) {
      return base::unexpected(std::string("can't copy ") + store);
    }
    result.stores_skipped += CheckLevelDBs(source.Append(store), dest.Append(store));
  }
  if (base::PathExists(dest.Append("Cookies"))) {
    base::expected<int, std::string> cookies =
        RekeyCookies(dest.Append("Cookies"), DeriveSafeStorageKey(*password),
                     DeriveSafeStorageKey(safe_storage_password),
                     browser->name);
    if (!cookies.has_value()) {
      return base::unexpected(cookies.error());
    }
    result.cookies = *cookies;
  }
  ReadInstall(source, result);
  result.profile_name = ProfileName(user_data, profile_dir);
  return result;
}

}  // namespace airside::server
