#ifndef AIRSIDE_SERVER_SECRETS_H_
#define AIRSIDE_SERVER_SECRETS_H_

#include <map>
#include <optional>
#include <string>

#include "base/files/file_path.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/sequenced_task_runner.h"
#include "build/build_config.h"

namespace airside::server {

// Where the server keeps secrets (proxy URLs with their passwords), by key
// (the profile's id), out of profiles.json.
//
// On a Mac: the login keychain, one generic password per key (service
// "Airside Proxy", account the key; another home than the default one, as
// tests use, gets a service of its own), read and written through
// /usr/bin/security. That tool owns the items, so they stay readable
// without a prompt whatever signs Airside Server.app: an ad-hoc signed
// build is a new app to the keychain after every build, and an item it
// owned would ask the person for access again each time. An item saved
// before the rename to Airside ("Tewaza Proxy") is read when there's no new
// one, and copied to the new service.
//
// Elsewhere (Linux has no keychain): <home>/secrets.json, mode 0600.
class Secrets {
 public:
  // Writes go to `task_runner`, in order with whatever else is posted
  // there (the files that stop holding the secrets, after them).
  Secrets(const base::FilePath& home,
          scoped_refptr<base::SequencedTaskRunner> task_runner);
  Secrets(const Secrets&) = delete;
  Secrets& operator=(const Secrets&) = delete;
  ~Secrets();

  // Blocking (Profiles::Load reads each once). nullopt if there's none or
  // it can't be read.
  std::optional<std::string> Get(const std::string& key);
  // Queued.
  void Set(const std::string& key, const std::string& value);
  void Delete(const std::string& key);

 private:
#if BUILDFLAG(IS_MAC)
  const std::string service_;
  const std::string old_service_;
#else
  void WriteFile();
  std::map<std::string, std::string> values_;
  bool loaded_ = false;
  const base::FilePath home_;
#endif
  const scoped_refptr<base::SequencedTaskRunner> task_runner_;
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_SECRETS_H_
