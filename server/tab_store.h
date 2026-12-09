#ifndef AIRSIDE_SERVER_TAB_STORE_H_
#define AIRSIDE_SERVER_TAB_STORE_H_

#include <optional>
#include <string>

#include "base/files/file_path.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/values.h"

namespace airside::server {

// Where a saved profile's tabs are kept between runs: "Airside Tabs.json"
// in the profile's folder (beside Chrome's own files, and gone with them
// when the profile is deleted). Tabs (tabs.h) writes it a second after the
// tabs change and when the server stops, and reads it once at start
// (docs/api.md, "Tabs survive restarts").
//
//   {"version": 1, "tabs": [{"id": "t_12", "url", "title",
//    "history": <base64 of airframe_tab_history>, "favicon": <base64 PNG>,
//    "agent", "opened_by", "opener": {"tab", "behind"}, "paused",
//    "person_opened"}]}
class TabStore {
 public:
  static constexpr char kFileName[] = "Airside Tabs.json";

  TabStore();
  TabStore(const TabStore&) = delete;
  TabStore& operator=(const TabStore&) = delete;
  ~TabStore();

  // The tabs saved in the profile folder `dir`, in order; nullopt if there
  // are none or the file can't be read. Blocking (a small file, at start).
  static std::optional<base::ListValue> Read(const base::FilePath& dir);

  // Writes `tabs` to `dir` atomically, off this thread and in order; not
  // if the folder is gone (the profile was deleted meanwhile). Writes
  // still to do run before the process ends.
  void Write(const base::FilePath& dir, base::ListValue tabs);

 private:
  const scoped_refptr<base::SequencedTaskRunner> runner_;
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_TAB_STORE_H_
