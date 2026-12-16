#include "airside/browser/downloads.h"

#include <utility>

#include "base/files/file_util.h"
#include "base/strings/string_number_conversions.h"
#include "components/download/public/common/download_danger_type.h"
#include "components/download/public/common/download_interrupt_reasons.h"
#include "content/public/browser/download_item_utils.h"
#include "net/base/filename_util.h"

namespace airframe {

namespace {

// App-wide, never reused while it runs.
int NextDownloadId() {
  static int last = 0;
  return ++last;
}

// Progress events at most this often; state changes at once.
constexpr base::TimeDelta kProgressEvery = base::Milliseconds(500);

const char* StateName(download::DownloadItem::DownloadState state) {
  switch (state) {
    case download::DownloadItem::IN_PROGRESS:
      return "in_progress";
    case download::DownloadItem::COMPLETE:
      return "complete";
    case download::DownloadItem::CANCELLED:
      return "cancelled";
    case download::DownloadItem::INTERRUPTED:
      return "interrupted";
    default:
      return "in_progress";
  }
}

}  // namespace

Downloads::Downloads() = default;

Downloads::~Downloads() {
  for (auto& [item, id] : ids_) {
    item->RemoveObserver(this);
  }
}

void Downloads::Shutdown() {
  // The manager is going: its items with it.
  shut_down_ = true;
  for (auto& [item, id] : ids_) {
    item->RemoveObserver(this);
  }
  ids_.clear();
  entries_.clear();
  weak_factory_.InvalidateWeakPtrs();
}

bool Downloads::DetermineDownloadTarget(
    download::DownloadItem* item,
    download::DownloadTargetCallback* callback) {
  if (shut_down_) {
    return false;
  }
  // Forced paths (none come from pages here) keep theirs.
  if (!item->GetForcedFilePath().empty()) {
    download::DownloadTargetInfo target;
    target.target_path = item->GetForcedFilePath();
    target.intermediate_path = item->GetForcedFilePath();
    std::move(*callback).Run(std::move(target));
    return true;
  }
  const int id = NextDownloadId();
  Entry& entry = entries_[id];
  entry.item = item;
  // Chrome's name (DownloadTargetDeterminer): the response's
  // Content-Disposition, else the page's `download` name (content keeps it
  // only same-origin), else the URL, with an extension from the type.
  entry.filename =
      net::GenerateFileName(item->GetURL(), item->GetContentDisposition(),
                            /*referrer_charset=*/std::string(),
                            item->GetSuggestedFilename(), item->GetMimeType(),
                            "download")
          .BaseName()
          .AsUTF8Unsafe();
  entry.save_as = item->GetTargetDisposition() ==
                  download::DownloadItem::TARGET_DISPOSITION_PROMPT;
  entry.waiting = std::move(*callback);
  entry.state = "waiting";
  ids_[item] = id;
  item->AddObserver(this);
  Report(id, entry, "download.started");
  return true;
}

bool Downloads::ShouldOpenDownload(
    download::DownloadItem* item,
    content::DownloadOpenDelayedCallback callback) {
  return true;  // nothing opens it here: the host has the file
}

base::expected<void, Downloads::Error> Downloads::Save(
    int id,
    const base::FilePath& path) {
  auto it = entries_.find(id);
  if (it == entries_.end() || !it->second.waiting) {
    return base::unexpected(
        Error{"not_found", "no waiting download " + base::NumberToString(id)});
  }
  if (path.empty() || !path.IsAbsolute()) {
    return base::unexpected(Error{"bad_request", "path must be absolute"});
  }
  if (!base::DirectoryExists(path.DirName())) {
    return base::unexpected(
        Error{"bad_request", "no folder " + path.DirName().AsUTF8Unsafe()});
  }
  Entry& entry = it->second;
  download::DownloadTargetInfo target;
  target.target_path = path;
  target.intermediate_path = path.AddExtension(FILE_PATH_LITERAL("crdownload"));
  target.mime_type = entry.item->GetMimeType();
  target.target_disposition =
      download::DownloadItem::TARGET_DISPOSITION_OVERWRITE;
  target.danger_type = download::DOWNLOAD_DANGER_TYPE_NOT_DANGEROUS;
  target.insecure_download_status =
      download::DownloadItem::InsecureDownloadStatus::SAFE;
  download::DownloadTargetCallback run = std::move(*entry.waiting);
  entry.waiting.reset();
  std::move(run).Run(std::move(target));
  return base::ok();
}

base::expected<void, Downloads::Error> Downloads::Cancel(int id) {
  auto it = entries_.find(id);
  if (it == entries_.end()) {
    return base::unexpected(
        Error{"not_found", "no download " + base::NumberToString(id)});
  }
  Entry& entry = it->second;
  if (entry.waiting) {
    // No target: content cancels it (as Cancel in Chrome's Save panel).
    download::DownloadTargetCallback run = std::move(*entry.waiting);
    entry.waiting.reset();
    std::move(run).Run(download::DownloadTargetInfo());
    return base::ok();
  }
  if (entry.item->GetState() != download::DownloadItem::IN_PROGRESS) {
    return base::unexpected(Error{
        "not_found", "download " + base::NumberToString(id) + " has ended"});
  }
  entry.item->Cancel(/*user_cancel=*/true);
  return base::ok();
}

bool Downloads::InProgressFor(content::WebContents* contents) const {
  for (const auto& [id, entry] : entries_) {
    // Keep the source page while the destination picker is open too.
    if ((entry.waiting ||
         entry.item->GetState() == download::DownloadItem::IN_PROGRESS) &&
        content::DownloadItemUtils::GetWebContents(entry.item) == contents) {
      return true;
    }
  }
  return false;
}

void Downloads::OnDownloadUpdated(download::DownloadItem* item) {
  auto id_it = ids_.find(item);
  if (id_it == ids_.end()) {
    return;
  }
  const int id = id_it->second;
  Entry& entry = entries_[id];
  if (entry.waiting && item->GetState() == download::DownloadItem::IN_PROGRESS) {
    return;  // still waiting for the host
  }
  entry.waiting.reset();  // ended while waiting (the page went...)
  const std::string state = StateName(item->GetState());
  if (state == entry.state &&
      base::TimeTicks::Now() - entry.reported < kProgressEvery) {
    return;
  }
  Report(id, entry, "download.updated");
}

void Downloads::OnDownloadDestroyed(download::DownloadItem* item) {
  auto id_it = ids_.find(item);
  if (id_it == ids_.end()) {
    return;
  }
  entries_.erase(id_it->second);
  ids_.erase(id_it);
}

base::DictValue Downloads::ToJson(int id, const Entry& entry) const {
  download::DownloadItem* item = entry.item;
  base::DictValue d;
  d.Set("id", id);
  d.Set("url", item->GetURL().spec());
  d.Set("filename", entry.filename);
  d.Set("mime_type", item->GetMimeType());
  d.Set("state", entry.state);
  // Bytes as doubles: JSON numbers past int's range.
  d.Set("total_bytes", static_cast<double>(item->GetTotalBytes()));
  d.Set("received_bytes", static_cast<double>(item->GetReceivedBytes()));
  // Asked where to save it ("Save Link As…"): Chrome shows its Save panel.
  d.Set("save_as", entry.save_as);
  if (!item->GetTabUrl().is_empty()) {
    d.Set("page_url", item->GetTabUrl().spec());
  }
  if (!item->GetTargetFilePath().empty()) {
    d.Set("path", item->GetTargetFilePath().AsUTF8Unsafe());
  }
  if (entry.state == "interrupted") {
    d.Set("error", download::DownloadInterruptReasonToString(
                       item->GetLastReason()));
  }
  return d;
}

void Downloads::Report(int id, Entry& entry, const char* type) {
  if (!entry.waiting) {
    entry.state = StateName(entry.item->GetState());
  }
  entry.reported = base::TimeTicks::Now();
  if (emit_) {
    emit_.Run(content::DownloadItemUtils::GetWebContents(entry.item),
              base::DictValue()
                  .Set("type", type)
                  .Set("download", ToJson(id, entry)));
  }
}

}  // namespace airframe
