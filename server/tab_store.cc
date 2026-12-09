#include "airside/server/tab_store.h"

#include <utility>

#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/task/thread_pool.h"

namespace airside::server {

namespace {

constexpr int kVersion = 1;

}  // namespace

TabStore::TabStore()
    : runner_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN})) {}

TabStore::~TabStore() = default;

// static
std::optional<base::ListValue> TabStore::Read(const base::FilePath& dir) {
  std::string text;
  if (!base::ReadFileToString(dir.Append(kFileName), &text)) {
    return std::nullopt;
  }
  std::optional<base::DictValue> saved =
      base::JSONReader::ReadDict(text, base::JSON_PARSE_RFC);
  base::ListValue* tabs = saved ? saved->FindList("tabs") : nullptr;
  if (!tabs || saved->FindInt("version").value_or(0) != kVersion) {
    LOG(ERROR) << "airside: can't read " << dir.Append(kFileName);
    return std::nullopt;
  }
  return std::move(*tabs);
}

void TabStore::Write(const base::FilePath& dir, base::ListValue tabs) {
  std::string json =
      base::WriteJson(base::DictValue()
                          .Set("version", kVersion)
                          .Set("tabs", std::move(tabs)))
          .value_or(std::string());
  if (json.empty()) {
    return;
  }
  runner_->PostTask(
      FROM_HERE, base::BindOnce(
                     [](const base::FilePath& dir, const std::string& json) {
                       if (!base::DirectoryExists(dir)) {
                         return;  // the profile went
                       }
                       if (!base::ImportantFileWriter::WriteFileAtomically(
                               dir.Append(kFileName), json)) {
                         LOG(ERROR) << "airside: can't write "
                                    << dir.Append(kFileName);
                       }
                     },
                     dir, std::move(json)));
}

}  // namespace airside::server
