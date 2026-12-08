#ifndef TEWAZA_SERVER_DOWNLOADS_H_
#define TEWAZA_SERVER_DOWNLOADS_H_

#include <map>
#include <optional>
#include <set>
#include <string>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "tewaza/public/airframe.h"
#include "tewaza/server/request_handler.h"

namespace tewaza::server {

class Clients;
class Profiles;
class Tabs;

// What pages download (docs/api.md, "Downloads"), kept per profile. The
// lib holds each download until the server says where it goes: here, in
// <home>/downloads/<profile>/, under Chrome's name for it (" (1)" added
// when taken). Agents list them (download.list), wait for them and fetch
// the file (GET /download/<id>). A download that starts while a person is
// at its tab (a client shows it, or the person has the page) goes to the
// person when complete: a client that can receive_download saves it on
// their machine (Tewaza Desktop: ~/Downloads, or where they choose for
// "Save … As…"); download.send does it for any download. They last until
// their profile goes (deleted, or a temporary one erased) or the server
// stops.
class Downloads {
 public:
  using EmitCallback = base::RepeatingCallback<void(base::DictValue event)>;

  // A finished download's file, for GET /download/<id>.
  struct File {
    base::FilePath path;
    std::string filename;
    std::string mime_type;
  };

  Downloads(const base::FilePath& home,
            Profiles* profiles,
            Tabs* tabs,
            Clients* clients,
            EmitCallback emit);
  Downloads(const Downloads&) = delete;
  Downloads& operator=(const Downloads&) = delete;
  ~Downloads();

  // download.list, download.cancel, download.send.
  static bool Handles(const std::string& method);
  void Call(const std::string& method,
            const base::DictValue& params,
            ResultCallback callback);

  // The lib's download.started / download.updated.
  void OnLibEvent(airframe_profile_t* profile,
                  airframe_tab_t* tab,
                  const base::DictValue& event);
  // The profile went: its downloads stop and their files go.
  void OnProfileGone(const std::string& profile_id);

  // [Download], oldest first; of one profile if given.
  base::ListValue List(const std::string* profile_id) const;
  // A complete download's file.
  std::optional<File> FileFor(const std::string& id) const;

 private:
  struct Download;

  void OnPathPicked(std::string id, std::optional<base::FilePath> path);
  // Asks the person's client to save it (receive_download).
  void Deliver(Download& download, ResultCallback callback);
  void OnDelivered(std::string id,
                   std::string client,
                   ResultCallback callback,
                   Result result);
  base::DictValue Json(const Download& download) const;
  void Emit(const Download& download, bool created);
  Download* Find(const std::string& id);
  Download* FindLib(airframe_profile_t* profile, int lib_id);

  const base::FilePath dir_;  // <home>/downloads
  const raw_ptr<Profiles> profiles_;
  const raw_ptr<Tabs> tabs_;
  const raw_ptr<Clients> clients_;
  const EmitCallback emit_;
  std::map<std::string, std::unique_ptr<Download>> downloads_;  // by id
  // Paths given out, still being written or picked: not to be reused.
  std::set<base::FilePath> taken_;
  base::WeakPtrFactory<Downloads> weak_factory_{this};
};

}  // namespace tewaza::server

#endif  // TEWAZA_SERVER_DOWNLOADS_H_
