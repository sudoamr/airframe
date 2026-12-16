#ifndef AIRSIDE_BROWSER_DOWNLOADS_H_
#define AIRSIDE_BROWSER_DOWNLOADS_H_

#include <map>
#include <optional>
#include <string>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "components/download/public/common/download_item.h"
#include "components/download/public/common/download_target_info.h"
#include "content/public/browser/download_manager_delegate.h"

namespace content {
class BrowserContext;
class WebContents;
}  // namespace content

namespace airframe {

// A profile's downloads (public/airframe.h, "Downloads"): its
// DownloadManagerDelegate. Content decides what becomes a download, as in
// Chrome (Content-Disposition, the `download` attribute and its same-origin
// rule, what no page shows); Chrome's rules name the file; the host says
// where it goes. Until it does, the download waits ("waiting"; the
// network holds the response, as while Chrome's Save panel is up).
class Downloads : public content::DownloadManagerDelegate,
                  public download::DownloadItem::Observer {
 public:
  // A download event (download.started / download.updated) about a
  // download `contents` (a tab, or null) started.
  using EmitCallback =
      base::RepeatingCallback<void(content::WebContents* contents,
                                   base::DictValue event)>;

  Downloads();
  Downloads(const Downloads&) = delete;
  Downloads& operator=(const Downloads&) = delete;
  ~Downloads() override;

  void SetEmit(EmitCallback emit) { emit_ = std::move(emit); }

  struct Error {
    std::string code;  // not_found, bad_request
    std::string message;
  };
  // Saves waiting download `id` to `path` (absolute; its folder must
  // exist): the transfer starts, into path + ".crdownload" until done.
  base::expected<void, Error> Save(int id, const base::FilePath& path);
  // Cancels download `id`, waiting or in progress.
  base::expected<void, Error> Cancel(int id);

  // Memory Saver must keep the source of a pending or active download.
  bool InProgressFor(content::WebContents* contents) const;

  // content::DownloadManagerDelegate:
  void Shutdown() override;
  bool DetermineDownloadTarget(
      download::DownloadItem* item,
      download::DownloadTargetCallback* callback) override;
  bool ShouldOpenDownload(
      download::DownloadItem* item,
      content::DownloadOpenDelayedCallback callback) override;

  // download::DownloadItem::Observer:
  void OnDownloadUpdated(download::DownloadItem* item) override;
  void OnDownloadDestroyed(download::DownloadItem* item) override;

 private:
  struct Entry {
    raw_ptr<download::DownloadItem> item;
    // Chrome's name for it.
    std::string filename;
    // A person asked where to save it ("Save Link As…").
    bool save_as = false;
    // Until the host saves or cancels it.
    std::optional<download::DownloadTargetCallback> waiting;
    // As last reported.
    std::string state;
    base::TimeTicks reported;
  };

  base::DictValue ToJson(int id, const Entry& entry) const;
  void Report(int id, Entry& entry, const char* type);

  EmitCallback emit_;
  std::map<int, Entry> entries_;               // by id
  std::map<download::DownloadItem*, int> ids_;  // by item
  bool shut_down_ = false;
  base::WeakPtrFactory<Downloads> weak_factory_{this};
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_DOWNLOADS_H_
