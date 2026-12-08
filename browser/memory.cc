#include "airside/browser/memory.h"

#include <stdint.h>
#include <unistd.h>

#include <string>
#include <string_view>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/process/process_handle.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "build/build_config.h"
#include "content/public/browser/browser_child_process_host.h"
#include "content/public/browser/browser_child_process_host_iterator.h"
#include "content/public/browser/child_process_data.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/common/process_type.h"

#if BUILDFLAG(IS_MAC)
#include <libproc.h>
#include <sys/resource.h>
#endif

namespace airframe {

namespace {

#if BUILDFLAG(IS_LINUX)
// Private footprint in bytes, as memory_instrumentation counts it on Linux
// (os_metrics_linux.cc): anonymous resident memory plus swap, from
// /proc/<pid>/status.
int64_t Footprint(base::ProcessId pid) {
  std::string status;
  if (pid <= 0 || !base::ReadFileToString(
                      base::FilePath("/proc/" + base::NumberToString(pid) + "/status"),
                      &status)) {
    return 0;
  }
  int64_t kb = 0;
  for (std::string_view line : base::SplitStringPiece(
           status, "\n", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    for (std::string_view key : {"RssAnon:", "VmSwap:"}) {
      if (base::StartsWith(line, key)) {
        int64_t value = 0;
        std::string_view rest = base::TrimWhitespaceASCII(line.substr(key.size()),
                                                         base::TRIM_ALL);
        if (base::StringToInt64(rest.substr(0, rest.find(' ')), &value)) {
          kb += value;
        }
      }
    }
  }
  return kb * 1024;
}
#else
// Physical footprint in bytes (what Activity Monitor shows as "Memory").
int64_t Footprint(base::ProcessId pid) {
  rusage_info_v4 info = {};
  if (pid <= 0 ||
      proc_pid_rusage(pid, RUSAGE_INFO_V4,
                      reinterpret_cast<rusage_info_t*>(&info)) != 0) {
    return 0;
  }
  return static_cast<int64_t>(info.ri_phys_footprint);
}
#endif

}  // namespace

base::DictValue MemoryFootprint() {
  int64_t browser = Footprint(getpid());
  int64_t renderer = 0, gpu = 0, other = 0;
  for (auto it = content::RenderProcessHost::AllHostsIterator(); !it.IsAtEnd();
       it.Advance()) {
    content::RenderProcessHost* host = it.GetCurrentValue();
    if (host->GetProcess().IsValid()) {
      renderer += Footprint(host->GetProcess().Pid());
    }
  }
  for (content::BrowserChildProcessHostIterator it; !it.Done(); ++it) {
    const content::ChildProcessData& data = it.GetData();
    content::BrowserChildProcessHost* host =
        content::BrowserChildProcessHost::FromID(data.GetChildProcessId());
    if (!host || !host->GetProcess().IsValid()) {
      continue;
    }
    const int64_t bytes = Footprint(host->GetProcess().Pid());
    (data.process_type == content::PROCESS_TYPE_GPU ? gpu : other) += bytes;
  }
  base::DictValue memory;
  memory.Set("browser", static_cast<double>(browser));
  memory.Set("renderer", static_cast<double>(renderer));
  memory.Set("gpu", static_cast<double>(gpu));
  memory.Set("other", static_cast<double>(other));
  memory.Set("total", static_cast<double>(browser + renderer + gpu + other));
  return memory;
}

}  // namespace airframe
