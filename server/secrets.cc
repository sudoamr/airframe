#include "airside/server/secrets.h"

#include <utility>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/strings/string_util.h"

#if BUILDFLAG(IS_MAC)
#include <unistd.h>

#include <vector>

#include "base/files/scoped_file.h"
#include "base/posix/eintr_wrapper.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "base/strings/string_number_conversions.h"
#else
#include "base/files/important_file_writer.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/values.h"
#endif

namespace airside::server {

#if BUILDFLAG(IS_MAC)

namespace {

constexpr char kSecurity[] = "/usr/bin/security";
constexpr char kService[] = "Airside Proxy";
// The service before the rename to Airside: read when the new one has no
// item, which is then copied to the new one.
constexpr char kOldService[] = "Tewaza Proxy";

std::string ServiceFor(const base::FilePath& home, const char* service) {
  const base::FilePath default_home = base::GetHomeDir()
                                          .Append("Library")
                                          .Append("Application Support")
                                          .Append("Airside");
  if (home == default_home) {
    return service;
  }
  return std::string(service) + " (" + home.value() + ")";
}

std::optional<std::string> Find(const std::string& service,
                                const std::string& key) {
  std::string output;
  int exit_code = -1;
  if (!base::GetAppOutputWithExitCode(
          std::vector<std::string>{kSecurity, "find-generic-password", "-s",
                                   service, "-a", key, "-w"},
          &output, &exit_code) ||
      exit_code != 0) {
    return std::nullopt;
  }
  std::string value(base::TrimWhitespaceASCII(output, base::TRIM_TRAILING));
  return value.empty() ? std::nullopt : std::optional<std::string>(value);
}

// Runs `security -i` with `commands` on its stdin, so a secret never shows
// in a process list. True if the last command worked.
bool RunSecurity(const std::string& commands) {
  int fds[2];
  if (pipe(fds) != 0) {
    PLOG(ERROR) << "keychain: pipe";
    return false;
  }
  base::ScopedFD read_end(fds[0]);
  base::ScopedFD write_end(fds[1]);
  base::LaunchOptions options;
  options.fds_to_remap.emplace_back(read_end.get(), STDIN_FILENO);
  base::Process process =
      base::LaunchProcess(std::vector<std::string>{kSecurity, "-i"}, options);
  read_end.reset();
  if (!process.IsValid()) {
    LOG(ERROR) << "keychain: can't run " << kSecurity;
    return false;
  }
  const bool written =
      base::WriteFileDescriptor(write_end.get(), commands + "\n");
  write_end.reset();
  int exit_code = -1;
  process.WaitForExit(&exit_code);
  return written && exit_code == 0;
}

}  // namespace

Secrets::Secrets(const base::FilePath& home,
                 scoped_refptr<base::SequencedTaskRunner> task_runner)
    : service_(ServiceFor(home, kService)),
      old_service_(ServiceFor(home, kOldService)),
      task_runner_(std::move(task_runner)) {}

Secrets::~Secrets() = default;

std::optional<std::string> Secrets::Get(const std::string& key) {
  if (std::optional<std::string> value = Find(service_, key)) {
    return value;
  }
  std::optional<std::string> old = Find(old_service_, key);
  if (old) {
    Set(key, *old);
  }
  return old;
}

void Secrets::Set(const std::string& key, const std::string& value) {
  // -U: replaces the item if it's there. -X: the data as hex, so nothing
  // in it needs quoting.
  const std::string command =
      "add-generic-password -U -s \"" + service_ + "\" -a \"" + key +
      "\" -l \"" + kService + " " + key + "\" -X " + base::HexEncode(value);
  task_runner_->PostTask(FROM_HERE, base::BindOnce(
                                        [](std::string command,
                                           std::string key) {
                                          if (!RunSecurity(command)) {
                                            LOG(ERROR)
                                                << "keychain: can't save "
                                                << key;
                                          }
                                        },
                                        command, key));
}

void Secrets::Delete(const std::string& key) {
  task_runner_->PostTask(
      FROM_HERE, base::BindOnce(
                     [](std::string service, std::string key) {
                       std::string output;
                       int exit_code = -1;
                       // Fails if there's none: nothing to do.
                       base::GetAppOutputWithExitCode(
                           std::vector<std::string>{
                               kSecurity, "delete-generic-password", "-s",
                               service, "-a", key},
                           &output, &exit_code);
                     },
                     service_, key));
}

#else  // !BUILDFLAG(IS_MAC)

namespace {

constexpr char kFile[] = "secrets.json";

}  // namespace

Secrets::Secrets(const base::FilePath& home,
                 scoped_refptr<base::SequencedTaskRunner> task_runner)
    : home_(home), task_runner_(std::move(task_runner)) {}

Secrets::~Secrets() = default;

std::optional<std::string> Secrets::Get(const std::string& key) {
  if (!loaded_) {
    loaded_ = true;
    std::string json;
    if (base::ReadFileToString(home_.Append(kFile), &json)) {
      std::optional<base::DictValue> saved =
          base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
      if (!saved) {
        LOG(ERROR) << kFile << " can't be read";
        saved.emplace();
      }
      for (const auto [name, value] : *saved) {
        if (value.is_string()) {
          values_[name] = value.GetString();
        }
      }
    }
  }
  auto it = values_.find(key);
  return it == values_.end() ? std::nullopt
                             : std::optional<std::string>(it->second);
}

void Secrets::Set(const std::string& key, const std::string& value) {
  Get(key);  // loaded first
  values_[key] = value;
  WriteFile();
}

void Secrets::Delete(const std::string& key) {
  Get(key);
  if (values_.erase(key)) {
    WriteFile();
  }
}

void Secrets::WriteFile() {
  base::DictValue root;
  for (const auto& [key, value] : values_) {
    root.Set(key, value);
  }
  // Written as a new file made 0600 (a temporary file), then renamed.
  task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](base::FilePath path, std::string data) {
            if (!base::ImportantFileWriter::WriteFileAtomically(path, data)) {
              LOG(ERROR) << "can't write " << path.value();
            }
          },
          home_.Append(kFile), base::WriteJson(root).value_or("{}")));
}

#endif  // BUILDFLAG(IS_MAC)

}  // namespace airside::server
