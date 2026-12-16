#ifndef AIRSIDE_SERVER_PROFILES_H_
#define AIRSIDE_SERVER_PROFILES_H_

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/important_file_writer.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "airside/public/airframe.h"
#include "airside/server/request_handler.h"
#include "airside/server/secrets.h"
#include "airside/server/wireguard.h"

namespace airside::server {

// The server's profiles (docs/api.md): the profile.* methods, their events,
// what's saved of them, and which tabs each has. Every tab belongs to a
// profile.
//
// A saved profile is a folder in <home>/Chrome ("Default", "Profile 1"...),
// as in Chrome's user data dir, listed in <home>/profiles.json with its
// name, install and proxy (a proxy's password is in Secrets: the keychain
// on a Mac). It is opened through the lib when a tab first needs it, and
// stays open until it's deleted or the server quits. A saved profile can be
// a copy of another browser's (browser_import.h): profile.import, or the
// first tab.new / profile.create that asks for that browser profile.
//
// A temporary profile is a fresh one with its own install and proxy, in a
// folder the lib makes (opened with its first tab). It is erased when its
// last tab closes, when it's deleted, or when the server stops: it isn't
// saved, and its proxy's password stays in memory.
class Profiles {
 public:
  // Sends one API event to /events.
  using EmitCallback = base::RepeatingCallback<void(base::DictValue event)>;
  // A profile's id, or why there's none.
  using IdCallback =
      base::OnceCallback<void(base::expected<std::string, Error>)>;

  // What profiles need of their tabs (Tabs, tabs.h).
  class TabHost {
   public:
    // Closes every tab open in `profile` now.
    virtual void CloseProfileTabs(airframe_profile_t* profile) = 0;

   protected:
    virtual ~TabHost() = default;
  };

  // Reads the saved profiles (blocking: small files, once).
  // `safe_storage_password` is the one the lib has (safe_storage.h): copied
  // cookies are encrypted with it.
  Profiles(airframe_app_t* app,
           const base::FilePath& home,
           std::string safe_storage_password,
           EmitCallback emit);
  Profiles(const Profiles&) = delete;
  Profiles& operator=(const Profiles&) = delete;
  // Saves what's pending. Open profiles close with the app.
  ~Profiles();

  // Whether `method` is one of these: profile.*, browsers.list, and the
  // server's settings (server.settings, server.set_settings: Memory Saver).
  static bool Handles(const std::string& method);
  void Call(const std::string& method,
            const base::DictValue& params,
            ResultCallback callback);

  // For the hello state: [Profile], and Settings.
  base::ListValue ProfileList() const;
  base::DictValue SettingsJson() const;
  // server.settings' memory_saver ("off", "moderate", "balanced",
  // "maximum").
  const std::string& memory_saver() const { return memory_saver_; }
  static bool IsMemorySaverMode(const std::string& mode);
  int count() const { return static_cast<int>(profiles_.size()); }

  // runtime.event, for the lib's events about profiles opened here.
  void OnLibEvent(airframe_profile_t* profile, const base::DictValue& event);
  // runtime.will_quit: saves now.
  void WillQuit();
  // Made after the profiles; set before any call.
  void SetTabHost(TabHost* tabs) { tabs_ = tabs; }
  // Runs with each profile's id once it's gone (deleted, or a temporary
  // one erased).
  void SetOnProfileGone(
      base::RepeatingCallback<void(const std::string&)> gone) {
    on_profile_gone_ = std::move(gone);
  }

  // For the tabs (tabs.h).
  //
  // The profile tab.new's `profile` names: an id, a browser profile
  // ({"browser", "profile", "name"?}: its copy, made now if there's none),
  // or {"temporary": true, "name"?, "proxy"?, "install"?} (a new temporary
  // profile). `made` says a
  // temporary one was made for it.
  void Resolve(const base::Value* profile,
               base::OnceCallback<void(base::expected<std::string, Error>,
                                       bool made)> done);
  bool Has(const std::string& id) const;
  // In order.
  std::vector<std::string> Ids() const;
  // The profile's handle for a new tab, opened now if it isn't yet. Null,
  // with `error`, if it can't open.
  airframe_profile_t* ProfileForNewTab(const std::string& id,
                                     std::string* error);
  // A temporary profile that has no tabs goes (a tab.new that made it
  // failed).
  void DropIfUnused(const std::string& id);
  // A new id ("t_12"): every id is the server's, from one counter.
  std::string NewId(std::string_view prefix);
  // The profile's tabs, in order.
  std::vector<std::string> TabIds(const std::string& id) const;
  // A tab of the profile opened (last), closed or moved: profile.updated.
  // A temporary profile whose last tab closed is erased (profile.deleted).
  void AddTab(const std::string& id, const std::string& tab_id);
  void RemoveTab(const std::string& id, const std::string& tab_id);
  void MoveTab(const std::string& id, const std::string& tab_id, int index);
  // The id of the profile `handle` is, or "".
  std::string IdOf(airframe_profile_t* handle) const;
  // A saved profile's folder (its tabs are saved there: tab_store.h);
  // empty for a temporary profile, or one that's gone or going.
  base::FilePath SavedDir(const std::string& id) const;
  // An id given out before (a restored tab's): never given again.
  void ReserveId(const std::string& id);

 private:
  struct Profile {
    std::string id;
    std::string name;
    bool temporary = false;
    std::string dir;  // saved: in <home>/Chrome
    base::DictValue install;  // as the API shows it
    std::optional<std::string> proxy;  // with its password
    // Its password is in Secrets but couldn't be read (`proxy` hasn't it).
    bool proxy_unread = false;
    std::string wireguard_path;
    std::unique_ptr<WireGuard> tunnel;
    int route_revision = 0;
    bool region_checked = false;
    base::Value imported_from;  // a dict, or none
    base::Value exit;           // a dict, or none
    raw_ptr<airframe_profile_t> handle = nullptr;  // once open
    std::vector<std::string> tab_ids;  // open, in order (not saved)
    // Being deleted: its tabs closing don't change it any more.
    bool going = false;
    // Counts exit lookups: only the latest one's answer is kept.
    int exit_lookup = 0;
  };
  // Serializes profiles.json for its writer (the id counter, mostly).
  class Serializer : public base::ImportantFileWriter::DataSerializer {
   public:
    explicit Serializer(Profiles* profiles) : profiles_(profiles) {}
    std::optional<std::string> SerializeData() override;

   private:
    raw_ptr<Profiles> profiles_;
  };
  // Where a profile is made from: a parsed profile.create.
  struct NewParams;
  // The temporary profile an exit is looked up through.
  struct Probe;

  // Methods.
  void ProfileCreate(base::DictValue params, ResultCallback callback);
  Result ProfileRename(const base::DictValue& params);
  void ProfileSetProxy(const base::DictValue& params, ResultCallback callback);
  void StartTunnel(Profile& profile, std::string path, ResultCallback callback);
  void ApplyRoute(Profile& profile, std::optional<std::string> proxy,
                  std::string path, std::unique_ptr<WireGuard> tunnel,
                  bool wait, ResultCallback callback);
  void ProfileCheckProxy(const base::DictValue& params,
                         ResultCallback callback);
  Result SetSettings(const base::DictValue& params);
  // The proxy URL `url` (with its password) for `profile`: a URL with a
  // username and no password takes the one saved for that same proxy.
  // nullopt if it isn't a proxy URL.
  std::optional<std::string> ProxyWithPassword(const Profile* profile,
                                               const std::string& url) const;
  // Logs in to `proxy` (proxy_check.h), then finds where it exits through a
  // probe (exits.h). The exit, or why not ("proxy").
  void CheckExit(std::string proxy,
                 base::OnceCallback<void(base::expected<base::DictValue, Error>)>
                     done);
  // Looks up profile `id`'s exit for its proxy now, keeps it and says so
  // (profile.updated); `done` (if any) gets the Profile, or the error.
  void RefreshExit(const std::string& id, ResultCallback done);
  // Profile's exit as the API shows it: with whether it matches the
  // profile's install (its clock).
  base::Value ExitJson(const Profile& profile) const;
  Result ProfileClose(const base::DictValue& params);
  Result ProfileDelete(const base::DictValue& params);
  void ProfileImport(const base::DictValue& params, ResultCallback callback);
  void ProfileReimport(const base::DictValue& params, ResultCallback callback);
  // A browser profile ({"browser", "profile", "name"?}): the Airside profile
  // copied from it, copied now if none is.
  void ProfileFromBrowser(const base::DictValue& browser_profile,
                          IdCallback done);
  // Copies the browser's profile into the empty folder `dir` and adds the
  // profile `id` (named `name`, or for the browser profile if empty).
  void ImportInto(std::string id,
                  std::string name,
                  std::string dir,
                  std::string browser,
                  std::string browser_profile,
                  ResultCallback callback);

  // profile.create: checks the params and makes the install. With a
  // proxy, first an exit (a {session} proxy: one whose device runs this
  // machine's OS), then where it is: the install's time zone and language
  // are that place's unless given. `done` gets the proxy, install and exit
  // to make it with, or the error.
  void Prepare(base::DictValue params,
               base::OnceCallback<void(base::expected<NewParams, Error>)> done);
  void OnScreened(base::DictValue params,
                  std::unique_ptr<Probe> probe,
                  base::OnceCallback<void(base::expected<NewParams, Error>)> done,
                  std::optional<std::string> exit);
  void OnLocated(base::DictValue params,
                 NewParams made,
                 std::unique_ptr<Probe> probe,
                 base::OnceCallback<void(base::expected<NewParams, Error>)> done,
                 std::optional<base::DictValue> exit);
  void MakeProfile(ResultCallback callback,
                   base::expected<NewParams, Error> made);

  // Opens a saved profile's folder. Null, with `error`, if it can't.
  airframe_profile_t* OpenProfile(Profile& profile, std::string* error);
  // Erases a profile's folder `dir` (and its cache) through the lib,
  // opening it if `handle` is null; `done` once it's gone. Its tabs close
  // first.
  void EraseFolder(airframe_profile_t* handle,
                   const std::string& dir,
                   base::OnceClosure done);
  // Tabs first, then the profile; `done` (if any) at profile.closed.
  void CloseProfileHandle(airframe_profile_t* handle,
                          bool erase,
                          base::OnceClosure done);
  // Deletes the profile: its tabs close, its data is erased, it's
  // forgotten (profile.deleted).
  void Delete(const std::string& id);

  void Load();
  void LoadProfiles();
  // sessions.json, from before profiles held tabs: only its id counter is
  // kept (and its proxies' passwords go); then the file goes.
  void DropSessions();
  // A saved proxy (profiles.json): the URL there, with its password from
  // Secrets under `key`. An older file's URL with its password sets
  // `migrate`.
  std::optional<std::string> LoadProxy(const base::DictValue& saved,
                                       const std::string& key,
                                       bool* unread,
                                       bool* migrate);
  // What's saved of a proxy: the URL without its password, and whether
  // Secrets has it.
  static void SaveProxy(base::DictValue& d,
                        const std::optional<std::string>& proxy,
                        bool unread);
  // Keeps `proxy`'s password in Secrets under `key`, or drops what's
  // there if it had one (`had`).
  void StoreProxy(const std::string& key,
                  const std::optional<std::string>& proxy,
                  bool had);
  // Writes profiles.json now.
  void SaveProfiles();
  std::string ProfilesJson();
  base::FilePath ChromeDir() const;
  std::string NextProfileDir();
  void SeeId(const std::string& id);

  base::DictValue ProfileJson(const Profile& profile) const;
  void EmitUpdated(const Profile& profile);
  void Emit(base::DictValue event);
  Profile* Find(const std::string& id);
  const Profile* Find(const std::string& id) const;

  const raw_ptr<airframe_app_t> app_;
  const base::FilePath home_;
  const std::string safe_storage_password_;
  const EmitCallback emit_;
  raw_ptr<TabHost> tabs_ = nullptr;
  base::RepeatingCallback<void(const std::string&)> on_profile_gone_;

  std::map<std::string, std::unique_ptr<Profile>> profiles_;  // by id
  std::vector<std::string> profile_order_;
  int next_id_ = 1;
  int profiles_created_ = 0;
  // Folders being erased or copied into: not given out meanwhile.
  std::set<std::string> busy_dirs_;
  // Open profile handles closing: what to do at their profile.closed.
  std::map<airframe_profile_t*, base::OnceClosure> closing_;
  // Browser profiles being copied ("browser/dir"): who waits.
  std::map<std::string, std::vector<IdCallback>> importing_;
  // Memory Saver (server.settings' memory_saver): "off", or how soon an
  // unused tab is discarded, as Chrome's "moderate", "balanced" (its
  // default) and "maximum" (tabs.h). Saved in profiles.json.
  std::string memory_saver_ = "balanced";

  // profiles.json and the secrets are written here, in order: a password
  // is in Secrets before the file stops holding it.
  const scoped_refptr<base::SequencedTaskRunner> file_runner_;
  Secrets secrets_;

  Serializer serializer_{this};
  base::ImportantFileWriter profiles_writer_;
  base::WeakPtrFactory<Profiles> weak_factory_{this};
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_PROFILES_H_
