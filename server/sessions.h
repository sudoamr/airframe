#ifndef TEWAZA_SERVER_SESSIONS_H_
#define TEWAZA_SERVER_SESSIONS_H_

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
#include "base/time/time.h"
#include "base/values.h"
#include "tewaza/public/tewaza.h"
#include "tewaza/server/request_handler.h"
#include "tewaza/server/secrets.h"

namespace tewaza::server {

// The server's sessions and profiles (docs/api.md): the session.* and
// profile.* methods, their events, and what's saved of them.
//
// A profile is a folder in <home>/Chrome ("Default", "Profile 1"...), as in
// Chrome's user data dir, listed in <home>/profiles.json with its name,
// install and proxy (a proxy's password is in Secrets: the keychain on a
// Mac). It is opened through the lib when a tab first needs it, and stays
// open until it's deleted or the server quits. A profile can be a copy of
// another browser's (browser_import.h): profile.import, or the first
// session that asks for that browser profile.
//
// A session is a named piece of work, linked to a profile or with a
// temporary profile of its own (opened when its first tab is, erased when
// the session closes). Sessions are saved in <home>/sessions.json: after a
// restart they come back without tabs, a linked one still linked, a
// temporary one with its install and proxy but a fresh, empty profile.
class Sessions {
 public:
  // Sends one API event to /events.
  using EmitCallback = base::RepeatingCallback<void(base::DictValue event)>;

  // What sessions need of their tabs (Tabs, tabs.h).
  class TabHost {
   public:
    // Closes the session's tabs now (tab.closed for each).
    virtual void CloseSessionTabs(const std::string& session_id) = 0;
    // Closes every tab open in `profile` now, whatever its session.
    virtual void CloseProfileTabs(tewaza_profile_t* profile) = 0;

   protected:
    virtual ~TabHost() = default;
  };

  // Reads the saved profiles and sessions (blocking: small files, once).
  // `safe_storage_password` is the one the lib has (safe_storage.h): copied
  // cookies are encrypted with it.
  Sessions(tewaza_app_t* app,
           const base::FilePath& home,
           std::string safe_storage_password,
           EmitCallback emit);
  Sessions(const Sessions&) = delete;
  Sessions& operator=(const Sessions&) = delete;
  // Saves what's pending. Open profiles close with the app.
  ~Sessions();

  // Whether `method` is one of these: session.*, profile.*,
  // browsers.list.
  static bool Handles(const std::string& method);
  void Call(const std::string& method,
            const base::DictValue& params,
            ResultCallback callback);

  // For the hello state: [Session], [Profile].
  base::ListValue SessionList() const;
  base::ListValue ProfileList() const;

  // runtime.event, for the lib's events about profiles opened here.
  void OnLibEvent(tewaza_profile_t* profile, const base::DictValue& event);
  // runtime.will_quit: saves now.
  void WillQuit();
  // Made after the sessions; set before any call.
  void SetTabHost(TabHost* tabs) { tabs_ = tabs; }

  // For the tabs (tabs.h).
  bool HasSession(const std::string& id) const;
  // Newest first.
  std::vector<std::string> SessionIds() const;
  // The profile the session's new tabs open in, opened now if it isn't
  // yet. Null, with `error`, if it can't open.
  tewaza_profile_t* ProfileForNewTab(const std::string& session_id,
                                     std::string* error);
  // A new id ("t_12"): every id is the server's, from one counter.
  std::string NewId(std::string_view prefix);
  // The session's tabs, in order.
  std::vector<std::string> TabIds(const std::string& session_id) const;
  // A tab of the session opened (last) or closed: session.updated.
  void AddTab(const std::string& session_id, const std::string& tab_id);
  void RemoveTab(const std::string& session_id, const std::string& tab_id);
  // A tab of the session changed: it was active just now (no event).
  void OnActive(const std::string& session_id);
  // The session `profile` is for: its temporary profile's, else the one
  // linked to it that was active last. Empty if none.
  std::string SessionForProfile(tewaza_profile_t* profile) const;
  // Runs with each session's id once it has closed.
  void SetOnSessionClosed(
      base::RepeatingCallback<void(const std::string&)> closed) {
    on_session_closed_ = std::move(closed);
  }

 private:
  struct Profile {
    std::string id;
    std::string name;
    std::string dir;  // in <home>/Chrome
    base::DictValue install;  // as the API shows it
    std::optional<std::string> proxy;  // with its password
    // Its password is in Secrets but couldn't be read (`proxy` hasn't it).
    bool proxy_unread = false;
    base::Value imported_from;  // a dict, or none
    base::Value exit;           // a dict, or none
    raw_ptr<tewaza_profile_t> handle = nullptr;  // once open
  };
  struct Session {
    std::string id;
    std::string name;
    std::string profile_id;  // empty: its temporary profile
    // Its temporary profile's install, proxy (with its password) and exit.
    base::DictValue install;
    std::optional<std::string> proxy;
    bool proxy_unread = false;
    base::Value exit;
    base::Time created;
    base::Time last_active;
    raw_ptr<tewaza_profile_t> temporary = nullptr;  // once open
    std::vector<std::string> tab_ids;  // open, in order (not saved)
  };
  // Serializes sessions.json for its writer.
  class SessionsSerializer : public base::ImportantFileWriter::DataSerializer {
   public:
    explicit SessionsSerializer(Sessions* sessions) : sessions_(sessions) {}
    std::optional<std::string> SerializeData() override;

   private:
    raw_ptr<Sessions> sessions_;
  };
  // Where a session or profile is made from: a parsed session.new /
  // profile.create.
  struct NewParams;
  // The temporary profile an exit is looked up through.
  struct Probe;

  // Methods.
  void SessionNew(base::DictValue params, ResultCallback callback);
  Result SessionClose(const base::DictValue& params);
  Result SessionRename(const base::DictValue& params);
  void SessionLink(base::DictValue params, ResultCallback callback);
  // A browser profile ({"browser", "profile", "name"?}, as session.new and
  // session.link take it): the Tewaza profile copied from it, copied now
  // if none is. Its id, or the error.
  using ProfileIdCallback =
      base::OnceCallback<void(base::expected<std::string, Error>)>;
  void ProfileFromBrowser(const base::DictValue& browser_profile,
                          ProfileIdCallback done);
  void ProfileCreate(base::DictValue params, ResultCallback callback);
  Result ProfileSetProxy(const base::DictValue& params);
  Result ProfileDelete(const base::DictValue& params);
  void ProfileImport(const base::DictValue& params, ResultCallback callback);
  void ProfileReimport(const base::DictValue& params, ResultCallback callback);
  // Copies the browser's profile into the empty folder `dir` and adds the
  // profile `id` (named `name`, or for the browser profile if empty).
  void ImportInto(std::string id,
                  std::string name,
                  std::string dir,
                  std::string browser,
                  std::string browser_profile,
                  ResultCallback callback);

  // session.new and profile.create: checks the params and makes the
  // install. With a proxy, first an exit (a {session} proxy: one whose
  // device runs this machine's OS), then where it is: the install's time
  // zone and language are that place's unless given. `done` gets the
  // proxy, install and exit to make it with, or the error.
  void Prepare(base::DictValue params,
               bool for_session,
               base::OnceCallback<void(base::expected<NewParams, Error>)> done);
  void OnScreened(base::DictValue params,
                  bool for_session,
                  std::unique_ptr<Probe> probe,
                  base::OnceCallback<void(base::expected<NewParams, Error>)> done,
                  std::optional<std::string> exit);
  void OnLocated(base::DictValue params,
                 bool for_session,
                 NewParams made,
                 std::unique_ptr<Probe> probe,
                 base::OnceCallback<void(base::expected<NewParams, Error>)> done,
                 std::optional<base::DictValue> exit);
  void MakeSession(ResultCallback callback,
                   base::expected<NewParams, Error> made);
  void MakeProfile(ResultCallback callback,
                   base::expected<NewParams, Error> made);

  // Opens the profile's folder. Null, with `error`, if it can't.
  tewaza_profile_t* OpenProfile(Profile& profile, std::string* error);
  // Erases a profile's folder `dir` (and its cache) through the lib,
  // opening it if `handle` is null; `done` once it's gone. Its tabs close
  // first.
  void EraseFolder(tewaza_profile_t* handle,
                   const std::string& dir,
                   base::OnceClosure done);
  // Closes (erases) a session's temporary profile, if it has one open.
  void CloseTemporary(Session& session);
  // Tabs first, then the profile; `done` (if any) at profile.closed.
  void CloseProfileHandle(tewaza_profile_t* handle,
                          bool erase,
                          base::OnceClosure done);

  void Load();
  void LoadProfiles();
  void LoadSessions();
  // A saved proxy (profiles.json, sessions.json): the URL there, with its
  // password from Secrets under `key`. An older file's URL with its
  // password sets `migrate`.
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
  void SaveProfiles();
  void SaveSessions();
  std::optional<std::string> SessionsJson();
  base::FilePath ChromeDir() const;
  std::string NextProfileDir();
  void SeeId(const std::string& id);

  base::DictValue SessionJson(const Session& session) const;
  base::DictValue ProfileJson(const Profile& profile) const;
  void Touch(Session& session);
  void Emit(base::DictValue event);
  Session* FindSession(const std::string& id);
  Profile* FindProfile(const std::string& id);

  const raw_ptr<tewaza_app_t> app_;
  const base::FilePath home_;
  const std::string safe_storage_password_;
  const EmitCallback emit_;
  raw_ptr<TabHost> tabs_ = nullptr;
  base::RepeatingCallback<void(const std::string&)> on_session_closed_;

  std::map<std::string, std::unique_ptr<Profile>> profiles_;  // by id
  std::vector<std::string> profile_order_;
  std::map<std::string, Session> sessions_;  // by id
  std::vector<std::string> session_order_;   // newest first
  int next_id_ = 1;
  int profiles_created_ = 0;
  // Folders being erased or copied into: not given out meanwhile.
  std::set<std::string> busy_dirs_;
  // Open profile handles closing: what to do at their profile.closed.
  std::map<tewaza_profile_t*, base::OnceClosure> closing_;
  // Browser profiles being copied for a session ("browser/dir"): who waits.
  std::map<std::string, std::vector<ProfileIdCallback>> importing_;

  // profiles.json, sessions.json and the secrets are written here, in
  // order: a password is in Secrets before a file stops holding it.
  const scoped_refptr<base::SequencedTaskRunner> file_runner_;
  Secrets secrets_;

  SessionsSerializer sessions_serializer_{this};
  base::ImportantFileWriter profiles_writer_;
  base::ImportantFileWriter sessions_writer_;
  base::WeakPtrFactory<Sessions> weak_factory_{this};
};

}  // namespace tewaza::server

#endif  // TEWAZA_SERVER_SESSIONS_H_
