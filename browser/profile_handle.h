#ifndef AIRSIDE_BROWSER_PROFILE_HANDLE_H_
#define AIRSIDE_BROWSER_PROFILE_HANDLE_H_

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "airside/browser/install.h"
#include "airside/browser/tab_history.h"
#include "airside/public/airframe.h"
#include "ui/gfx/geometry/rect.h"

// The C API's profile handle is the ProfileHandle (below).
struct airframe_profile_s {
 protected:
  airframe_profile_s() = default;
  ~airframe_profile_s() = default;
};

namespace content {
class WebContents;
}  // namespace content

namespace airframe {

class Profile;
class ProfileFetch;
class TabHandle;

// <home>/Temporary: where the C API's temporary profiles live.
base::FilePath TemporaryProfilesDir();

// A profile opened through the C API: what public/airframe.h calls
// airframe_profile_t. The app owns it (App::AddProfile); it owns its Profile
// until it closes, and lives on until its profile.closed event returned.
class ProfileHandle : public airframe_profile_s {
 public:
  ProfileHandle(const ProfileHandle&) = delete;
  ProfileHandle& operator=(const ProfileHandle&) = delete;
  ~ProfileHandle();

  // airframe_profile_open. Null if it can't, with `error` saying why.
  static std::unique_ptr<ProfileHandle> Open(
      const airframe_profile_config_t& config,
      std::string* error);

  static ProfileHandle* From(airframe_profile_t* profile) {
    return static_cast<ProfileHandle*>(profile);
  }
  airframe_profile_t* handle() { return this; }

  // Null once it's closing.
  Profile* profile() { return closing_ ? nullptr : profile_.get(); }

  bool temporary() const { return temporary_; }

  void* userdata() const { return userdata_; }
  void set_userdata(void* userdata) { userdata_ = userdata; }

  // The install, as pages see it (Install::ToDictAsSeen).
  base::DictValue InstallAsSeen() const { return install_.ToDictAsSeen(); }

  // airframe_profile_set_proxy: not saved.
  bool SetProxy(const char* proxy);
  bool SetRegion(const char* json);

  // airframe_profile_fetch.
  void Fetch(const char* request, airframe_reply_cb reply, void* userdata);

  // airframe_download_save (`cancel` false) and airframe_download_cancel.
  void Download(uint64_t download_id,
                const char* path,
                bool cancel,
                airframe_reply_cb reply,
                void* userdata);

  // airframe_profile_close (`erase` false; a temporary profile is erased
  // anyway) and airframe_profile_delete (true). Its tabs close first
  // (tab.closed, "profile"); profile.closed ends it.
  void Close(bool erase);

  // airframe_tab_new. Null if it's closing, the URL is invalid or the window
  // has no size.
  TabHandle* NewTab(const airframe_tab_config_t& config);
  // A tab showing `contents`, which `opener` (or nobody) opened. The
  // profile owns it until it closed.
  TabHandle* AddTab(TabHandle* opener,
                    std::unique_ptr<content::WebContents> contents,
                    const gfx::Rect& window,
                    void* userdata = nullptr,
                    std::unique_ptr<RestoredHistory> restore = nullptr);
  // After its tab.closed event returned.
  void RemoveTab(TabHandle* tab);

  base::WeakPtr<ProfileHandle> AsWeakPtr() {
    return weak_factory_.GetWeakPtr();
  }

 private:
  struct PendingFetch;

  ProfileHandle(std::unique_ptr<Profile> profile, bool temporary);

  void OnFetched(ProfileFetch* fetch, bool ok, std::string json);
  // A download event of its profile's (downloads.h), to the host.
  void OnDownloadEvent(content::WebContents* contents, base::DictValue event);
  void OnFlushed(bool erase);
  // A tab restored from `config.history` (tab_history.h), not loaded yet;
  // null if the history isn't one.
  TabHandle* RestoreTab(const airframe_tab_config_t& config,
                        const gfx::Rect& window);
  // Its sessionStorage that no tab holds goes (Chrome's
  // DeleteStaleSessionData, after its session restore).
  void DeleteStaleSessionData();
  // Erases its folder and cache, `passes` times.
  void Erase(int passes);
  void OnErased(bool erased);

  std::unique_ptr<Profile> profile_;
  const base::FilePath path_;
  const base::FilePath cache_;
  const bool temporary_;
  Install install_;
  bool closing_ = false;
  raw_ptr<void> userdata_ = nullptr;
  std::map<ProfileFetch*, std::unique_ptr<PendingFetch>> fetches_;
  // Its tabs, open or closed with their tab.closed still to return.
  std::vector<std::unique_ptr<TabHandle>> tabs_;
  base::WeakPtrFactory<ProfileHandle> weak_factory_{this};
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_PROFILE_HANDLE_H_
