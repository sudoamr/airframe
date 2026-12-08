#include "tewaza/server/downloads.h"

#include <algorithm>
#include <climits>
#include <memory>
#include <utility>
#include <vector>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/logging.h"
#include "base/strings/stringprintf.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "tewaza/server/clients.h"
#include "tewaza/server/lib_json.h"
#include "tewaza/server/sessions.h"
#include "tewaza/server/tabs.h"

namespace tewaza::server {

namespace {

// What clients can do: save a download on the person's machine.
constexpr char kReceiveDownload[] = "receive_download";

// A person may sit in a Save panel a while.
constexpr base::TimeDelta kDeliverTimeout = base::Minutes(10);

// A file name safe in a folder of ours: no folders, nothing hidden.
std::string SafeName(std::string name) {
  for (char& c : name) {
    if (c == '/' || c == '\\' || c == '\0') {
      c = '_';
    }
  }
  while (!name.empty() && name.front() == '.') {
    name.erase(0, 1);
  }
  return name.empty() ? "download" : name;
}

// `dir`/`name`, made unique as Chrome does ("name (1).ext"), avoiding
// `taken` too (files still being written). Blocking.
std::optional<base::FilePath> PickPath(base::FilePath dir,
                                       std::string name,
                                       std::set<base::FilePath> taken) {
  if (!base::CreateDirectory(dir)) {
    return std::nullopt;
  }
  const base::FilePath first = dir.Append(base::FilePath::FromUTF8Unsafe(name));
  for (int n = 0; n < 10000; ++n) {
    const base::FilePath path =
        n == 0 ? first
               : first.InsertBeforeExtensionASCII(base::StringPrintf(" (%d)", n));
    if (!taken.contains(path) && !base::PathExists(path) &&
        !base::PathExists(path.AddExtension(FILE_PATH_LITERAL("crdownload")))) {
      return path;
    }
  }
  return std::nullopt;
}

// A byte count as a JSON integer while it fits (the lib sends doubles).
base::Value Bytes(const base::DictValue& lib, const char* key) {
  const double n = lib.FindDouble(key).value_or(0);
  return n >= 0 && n <= INT_MAX ? base::Value(static_cast<int>(n))
                                : base::Value(n);
}

void OnLibReply(void* userdata, bool ok, const char* json) {
  std::unique_ptr<std::string> what(static_cast<std::string*>(userdata));
  if (!ok) {
    LOG(WARNING) << "tewaza: download " << *what << ": "
                 << (json ? json : "");
  }
}

}  // namespace

struct Downloads::Download {
  std::string id;
  std::string session_id;
  std::string tab_id;  // where it started; may have closed
  raw_ptr<tewaza_profile_t> profile = nullptr;
  int lib_id = 0;
  base::DictValue lib;  // the lib's Download, as last told
  base::FilePath path;  // once picked
  double created = 0;
  // A person was at the tab when it started: it goes to them when done.
  bool for_person = false;
  // Where the person's client saved it: {"client", "path"}, or an error.
  base::Value delivered;
  bool delivering = false;
};

Downloads::Downloads(const base::FilePath& home,
                     Sessions* sessions,
                     Tabs* tabs,
                     Clients* clients,
                     EmitCallback emit)
    : dir_(home.Append("downloads")),
      sessions_(sessions),
      tabs_(tabs),
      clients_(clients),
      emit_(std::move(emit)) {
  // Downloads last as long as the server runs: an earlier run's go.
  base::ThreadPool::PostTask(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::BEST_EFFORT},
      base::BindOnce(base::IgnoreResult(&base::DeletePathRecursively), dir_));
}

Downloads::~Downloads() = default;

bool Downloads::Handles(const std::string& method) {
  return method.starts_with("download.");
}

void Downloads::Call(const std::string& method,
                     const base::DictValue& params,
                     ResultCallback callback) {
  if (method == "download.list") {
    std::move(callback).Run(
        base::Value(List(params.FindString("session_id"))));
    return;
  }
  const std::string* id = params.FindString("id");
  Download* download = id ? Find(*id) : nullptr;
  if (method != "download.cancel" && method != "download.send") {
    std::move(callback).Run(
        base::unexpected(Error{"unsupported", "unknown method " + method}));
    return;
  }
  if (!download) {
    std::move(callback).Run(base::unexpected(NotFound("download")));
    return;
  }
  const std::string* state = download->lib.FindString("state");
  const std::string now = state ? *state : std::string();
  if (method == "download.cancel") {
    if (now != "waiting" && now != "in_progress") {
      std::move(callback).Run(base::unexpected(
          Error{"not_found", "download " + *id + " has ended (" + now + ")"}));
      return;
    }
    tewaza_download_cancel(download->profile, download->lib_id, &OnLibReply,
                           new std::string("cancel " + *id));
    std::move(callback).Run(base::Value(Json(*download)));
    return;
  }
  // download.send
  if (now != "complete") {
    std::move(callback).Run(base::unexpected(Error{
        "bad_request", "download " + *id + " isn't complete (" + now + ")"}));
    return;
  }
  Deliver(*download, std::move(callback));
}

void Downloads::OnLibEvent(tewaza_profile_t* profile,
                           tewaza_tab_t* tab,
                           const base::DictValue& event) {
  const std::string* type = event.FindString("type");
  const base::DictValue* lib = event.FindDict("download");
  const std::optional<int> lib_id = lib ? lib->FindInt("id") : std::nullopt;
  if (!type || !lib_id || !profile) {
    return;
  }
  if (*type == "download.started") {
    auto download = std::make_unique<Download>();
    download->id = sessions_->NewId("d_");
    download->profile = profile;
    download->lib_id = *lib_id;
    download->lib = lib->Clone();
    download->created = base::Time::Now().InSecondsFSinceUnixEpoch();
    if (tab) {
      download->tab_id = tabs_->TabId(tab);
      download->session_id = tabs_->SessionOf(download->tab_id);
      download->for_person = tabs_->PersonAt(download->tab_id);
    }
    if (download->session_id.empty()) {
      download->session_id = sessions_->SessionForProfile(profile);
    }
    if (download->session_id.empty()) {
      // No session of ours wants it (its tab and session went).
      tewaza_download_cancel(profile, *lib_id, &OnLibReply,
                             new std::string("cancel (no session)"));
      return;
    }
    const std::string* filename = lib->FindString("filename");
    Download& added = *download;
    downloads_.emplace(download->id, std::move(download));
    Emit(added, /*created=*/true);
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(&PickPath, dir_.AppendASCII(added.session_id),
                       SafeName(filename ? *filename : std::string()),
                       taken_),
        base::BindOnce(&Downloads::OnPathPicked, weak_factory_.GetWeakPtr(),
                       added.id));
    return;
  }
  if (*type != "download.updated") {
    return;
  }
  Download* download = FindLib(profile, *lib_id);
  if (!download) {
    return;
  }
  download->lib = lib->Clone();
  const std::string* state = lib->FindString("state");
  if (state && *state != "waiting" && *state != "in_progress") {
    taken_.erase(download->path);
  }
  Emit(*download, /*created=*/false);
  if (state && *state == "complete" && download->for_person &&
      download->delivered.is_none() && !download->delivering) {
    Deliver(*download, base::DoNothing());
  }
}

void Downloads::OnPathPicked(std::string id,
                             std::optional<base::FilePath> path) {
  Download* download = Find(id);
  if (!download) {
    return;
  }
  if (!path) {
    LOG(WARNING) << "tewaza: no place for download " << id;
    tewaza_download_cancel(download->profile, download->lib_id, &OnLibReply,
                           new std::string("cancel " + id));
    return;
  }
  download->path = *path;
  taken_.insert(*path);
  tewaza_download_save(download->profile, download->lib_id,
                       path->AsUTF8Unsafe().c_str(), &OnLibReply,
                       new std::string("save " + id));
}

void Downloads::OnSessionClosed(const std::string& session_id) {
  for (auto it = downloads_.begin(); it != downloads_.end();) {
    Download& download = *it->second;
    if (download.session_id != session_id) {
      ++it;
      continue;
    }
    const std::string* state = download.lib.FindString("state");
    if (state && (*state == "waiting" || *state == "in_progress")) {
      tewaza_download_cancel(download.profile, download.lib_id, &OnLibReply,
                             new std::string("cancel " + download.id));
    }
    taken_.erase(download.path);
    it = downloads_.erase(it);
  }
  base::ThreadPool::PostTask(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::BEST_EFFORT},
      base::BindOnce(base::IgnoreResult(&base::DeletePathRecursively),
                     dir_.AppendASCII(session_id)));
}

void Downloads::Deliver(Download& download, ResultCallback callback) {
  const std::optional<std::string> client = clients_->Pick(kReceiveDownload);
  if (!client) {
    std::move(callback).Run(base::unexpected(
        Error{"client_unavailable",
              "no client can receive a download (Tewaza Desktop isn't "
              "connected)"}));
    return;
  }
  const base::DictValue& lib = download.lib;
  base::DictValue args;
  args.Set("download_id", download.id);
  args.Set("session_id", download.session_id);
  if (!download.tab_id.empty()) {
    args.Set("tab_id", download.tab_id);
  }
  for (const char* key : {"filename", "url", "mime_type", "page_url"}) {
    if (const std::string* value = lib.FindString(key)) {
      args.Set(key, *value);
    }
  }
  args.Set("size", Bytes(lib, "received_bytes"));
  args.Set("save_as", lib.FindBool("save_as").value_or(false));
  download.delivering = true;
  clients_->Ask(*client, kReceiveDownload, std::move(args), kDeliverTimeout,
                base::BindOnce(&Downloads::OnDelivered,
                               weak_factory_.GetWeakPtr(), download.id,
                               *client, std::move(callback)));
}

void Downloads::OnDelivered(std::string id,
                            std::string client,
                            ResultCallback callback,
                            Result result) {
  Download* download = Find(id);
  if (!download) {
    std::move(callback).Run(base::unexpected(NotFound("download")));
    return;
  }
  download->delivering = false;
  if (result.has_value()) {
    base::DictValue delivered;
    delivered.Set("client", client);
    if (result->is_dict()) {
      if (const std::string* path = result->GetDict().FindString("path")) {
        delivered.Set("path", *path);
      }
      delivered.Set("saved",
                    result->GetDict().FindBool("saved").value_or(true));
    }
    download->delivered = base::Value(std::move(delivered));
  } else {
    LOG(WARNING) << "tewaza: " << client << " didn't take download " << id
                 << ": " << result.error().code << ": "
                 << result.error().message;
    download->delivered = base::Value(
        base::DictValue()
            .Set("client", client)
            .Set("error", base::DictValue()
                              .Set("code", result.error().code)
                              .Set("message", result.error().message)));
  }
  Emit(*download, /*created=*/false);
  if (result.has_value()) {
    std::move(callback).Run(base::Value(Json(*download)));
  } else {
    std::move(callback).Run(std::move(result));
  }
}

base::ListValue Downloads::List(const std::string* session_id) const {
  std::vector<const Download*> list;
  for (const auto& [id, download] : downloads_) {
    if (!session_id || download->session_id == *session_id) {
      list.push_back(download.get());
    }
  }
  std::ranges::sort(list, {}, &Download::created);
  base::ListValue out;
  for (const Download* download : list) {
    out.Append(Json(*download));
  }
  return out;
}

std::optional<Downloads::File> Downloads::FileFor(const std::string& id) const {
  auto it = downloads_.find(id);
  if (it == downloads_.end()) {
    return std::nullopt;
  }
  const Download& download = *it->second;
  const std::string* state = download.lib.FindString("state");
  if (!state || *state != "complete" || download.path.empty()) {
    return std::nullopt;
  }
  const std::string* mime = download.lib.FindString("mime_type");
  return File{download.path, download.path.BaseName().AsUTF8Unsafe(),
              mime && !mime->empty() ? *mime : "application/octet-stream"};
}

base::DictValue Downloads::Json(const Download& download) const {
  const base::DictValue& lib = download.lib;
  base::DictValue d;
  d.Set("id", download.id);
  d.Set("session_id", download.session_id);
  d.Set("tab_id", download.tab_id.empty() ? base::Value()
                                          : base::Value(download.tab_id));
  for (const char* key : {"url", "filename", "mime_type", "state"}) {
    const std::string* value = lib.FindString(key);
    d.Set(key, value ? *value : std::string());
  }
  d.Set("total_bytes", Bytes(lib, "total_bytes"));
  d.Set("received_bytes", Bytes(lib, "received_bytes"));
  d.Set("save_as", lib.FindBool("save_as").value_or(false));
  if (const std::string* page = lib.FindString("page_url")) {
    d.Set("page_url", *page);
  }
  if (!download.path.empty()) {
    d.Set("path", download.path.AsUTF8Unsafe());
  }
  if (const std::string* error = lib.FindString("error")) {
    d.Set("error", *error);
  }
  d.Set("for_person", download.for_person);
  d.Set("delivered", download.delivered.Clone());
  d.Set("created", download.created);
  return d;
}

void Downloads::Emit(const Download& download, bool created) {
  emit_.Run(base::DictValue()
                .Set("type", created ? "download.created" : "download.updated")
                .Set("download", Json(download)));
}

Downloads::Download* Downloads::Find(const std::string& id) {
  auto it = downloads_.find(id);
  return it == downloads_.end() ? nullptr : it->second.get();
}

Downloads::Download* Downloads::FindLib(tewaza_profile_t* profile,
                                        int lib_id) {
  for (auto& [id, download] : downloads_) {
    if (download->profile == profile && download->lib_id == lib_id) {
      return download.get();
    }
  }
  return nullptr;
}

}  // namespace tewaza::server
