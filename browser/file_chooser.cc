#include "airside/browser/file_chooser.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/i18n/message_formatter.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "content/public/browser/file_select_listener.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "airside/browser/chrome_strings.h"
#include "airside/browser/dialogs.h"
#include "airside/browser/tab.h"
#include "third_party/blink/public/mojom/choosers/file_chooser.mojom.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/strings/grit/ui_strings.h"
#include "build/build_config.h"

namespace airframe {

namespace {

using blink::mojom::FileChooserFileInfo;
using blink::mojom::FileChooserFileInfoPtr;
using blink::mojom::FileChooserParams;
using Mode = blink::mojom::FileChooserParams::Mode;

std::vector<FileChooserFileInfoPtr> NativeFiles(
    const std::vector<base::FilePath>& paths) {
  std::vector<FileChooserFileInfoPtr> files;
  for (const auto& path : paths) {
    files.push_back(FileChooserFileInfo::NewNativeFile(
        blink::mojom::NativeFileInfo::New(path, path.BaseName().AsUTF16Unsafe(),
                                          std::vector<std::u16string>())));
  }
  return files;
}

// net::DirectoryLister NO_SORT_RECURSIVE, as FileSelectHelper lists a folder.
std::vector<base::FilePath> ListFiles(const base::FilePath& dir) {
  std::vector<base::FilePath> files;
  base::FileEnumerator e(dir, /*recursive=*/true, base::FileEnumerator::FILES);
  for (base::FilePath p = e.Next(); !p.empty(); p = e.Next()) {
    files.push_back(p);
  }
  return files;
}

// Chrome's confirmation after a folder is chosen (FileSelectHelper::
// CreateConfirmationDialog): the files go to the page only if they say yes.
class UploadConfirm : public Dialog {
 public:
  UploadConfirm(Tab* tab,
                scoped_refptr<content::FileSelectListener> listener,
                std::vector<base::FilePath> files,
                base::FilePath base_dir)
      : tab_(tab),
        listener_(std::move(listener)),
        files_(std::move(files)),
        base_dir_(std::move(base_dir)) {}
  ~UploadConfirm() override {
    if (listener_) {
      listener_->FileSelectionCanceled();
    }
  }

  std::string kind() const override { return "upload"; }
  std::u16string title() const override {
    return base::i18n::MessageFormatter::FormatWithNumberedArgs(
        chrome_strings::kCONFIRM_FILE_UPLOAD_TITLE, static_cast<int>(files_.size()));
  }
  std::u16string message() const override {
    return base::ReplaceStringPlaceholders(
        std::u16string(chrome_strings::kCONFIRM_FILE_UPLOAD_TEXT),
        std::vector<std::u16string>{base_dir_.BaseName().AsUTF16Unsafe()},
        nullptr);
  }
  std::u16string accept_label() const override {
    return chrome_strings::kCONFIRM_FILE_UPLOAD_OK_BUTTON;
  }
  bool blocks_page() const override { return false; }
  void Answer(const DialogAnswer& answer) override {
    auto listener = std::move(listener_);
    tab_->DropDialog(this);
    if (!listener) {
      return;
    }
    if (answer.accept) {
      listener->FileSelected(NativeFiles(files_), base_dir_, Mode::kUploadFolder);
    } else {
      listener->FileSelectionCanceled();
    }
  }

 private:
  const raw_ptr<Tab> tab_;
  scoped_refptr<content::FileSelectListener> listener_;
  const std::vector<base::FilePath> files_;
  const base::FilePath base_dir_;
};

class FileChooser : public Dialog {
 public:
  FileChooser(Tab* tab,
              scoped_refptr<content::FileSelectListener> listener,
              blink::mojom::FileChooserParamsPtr params)
      : tab_(tab), listener_(std::move(listener)), params_(std::move(params)) {}
  ~FileChooser() override {
    if (listener_) {
      listener_->FileSelectionCanceled();
    }
  }

  // Dialog:
  std::string kind() const override { return "file"; }
  std::u16string title() const override {
    if (!params_->title.empty()) {
      return params_->title;
    }
    switch (params_->mode) {
      case Mode::kOpen:
        return l10n_util::GetStringUTF16(IDS_OPEN_FILE_DIALOG_TITLE);
      case Mode::kOpenMultiple:
        return l10n_util::GetStringUTF16(IDS_OPEN_FILES_DIALOG_TITLE);
      case Mode::kUploadFolder:
        return l10n_util::GetStringUTF16(IDS_SELECT_UPLOAD_FOLDER_DIALOG_TITLE);
      case Mode::kOpenDirectory:
        return l10n_util::GetStringUTF16(IDS_SELECT_FOLDER_DIALOG_TITLE);
      case Mode::kSave:
        return l10n_util::GetStringUTF16(IDS_SAVE_AS_DIALOG_TITLE);
    }
    return {};
  }
  std::u16string message() const override { return {}; }
  std::u16string accept_label() const override {
#if BUILDFLAG(IS_MAC)
    if (params_->mode == Mode::kUploadFolder) {
      return l10n_util::GetStringUTF16(IDS_SELECT_UPLOAD_FOLDER_BUTTON_TITLE);
    }
    return params_->mode == Mode::kSave ? u"Save" : u"Open";  // macOS panels
#else
    // GTK's file chooser (select_file_dialog_linux_gtk.cc): its stock
    // buttons, the upload-folder one included.
    return params_->mode == Mode::kSave ? u"Save" : u"Open";
#endif
  }
  bool blocks_page() const override { return false; }

  std::string Problem(const DialogAnswer& answer) const override {
    if (!answer.accept) {
      return {};
    }
    const auto& files = answer.files;
    if (files.empty()) {
      return "pick a file (files)";
    }
    switch (params_->mode) {
      case Mode::kOpen:
      case Mode::kOpenMultiple:
        if (params_->mode == Mode::kOpen && files.size() > 1) {
          return "this chooser takes one file";
        }
        for (const auto& f : files) {
          if (!f.IsAbsolute() || !base::PathExists(f) || base::DirectoryExists(f)) {
            return "not a file: " + f.AsUTF8Unsafe();
          }
        }
        return {};
      case Mode::kUploadFolder:
      case Mode::kOpenDirectory:
        if (files.size() != 1 || !base::DirectoryExists(files[0])) {
          return "this chooser takes one folder";
        }
        return {};
      case Mode::kSave:
        if (files.size() != 1 || !files[0].IsAbsolute() ||
            !base::DirectoryExists(files[0].DirName())) {
          return "this chooser takes one path in an existing folder";
        }
        return {};
    }
    return {};
  }

  void Answer(const DialogAnswer& answer) override {
    if (answered_) {
      return;
    }
    answered_ = true;
    auto listener = std::move(listener_);
    base::WeakPtr<Tab> tab = tab_->GetWeakPtr();
    const Mode mode = params_->mode;
    tab_->DropDialog(this);
    if (!answer.accept || answer.files.empty()) {
      listener->FileSelectionCanceled();
      return;
    }
    if (mode == Mode::kUploadFolder) {
      const base::FilePath dir = answer.files[0];
      base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE, {base::MayBlock()}, base::BindOnce(&ListFiles, dir),
          base::BindOnce(
              [](base::WeakPtr<Tab> tab,
                 scoped_refptr<content::FileSelectListener> listener,
                 base::FilePath dir, std::vector<base::FilePath> files) {
                if (!tab) {
                  listener->FileSelectionCanceled();
                  return;
                }
                tab->SetDialog(std::make_unique<UploadConfirm>(
                    tab.get(), std::move(listener), std::move(files), dir));
              },
              tab, std::move(listener), dir));
      return;
    }
    listener->FileSelected(NativeFiles(answer.files), base::FilePath(), mode);
  }

 protected:
  void AddJson(base::DictValue& json) const override {
    const char* mode = "open";
    switch (params_->mode) {
      case Mode::kOpen:
        mode = "open";
        break;
      case Mode::kOpenMultiple:
        mode = "open_multiple";
        break;
      case Mode::kUploadFolder:
        mode = "folder";
        break;
      case Mode::kOpenDirectory:
        mode = "directory";
        break;
      case Mode::kSave:
        mode = "save";
        break;
    }
    json.Set("mode", mode);
    base::ListValue types;
    for (const auto& t : params_->accept_types) {
      types.Append(base::UTF16ToUTF8(t));
    }
    json.Set("types", std::move(types));
  }

 private:
  const raw_ptr<Tab> tab_;
  scoped_refptr<content::FileSelectListener> listener_;
  blink::mojom::FileChooserParamsPtr params_;
  bool answered_ = false;
};

}  // namespace

void RunFileChooser(Tab* tab,
                    content::RenderFrameHost* render_frame_host,
                    scoped_refptr<content::FileSelectListener> listener,
                    const blink::mojom::FileChooserParams& params) {
  // FileSelectHelper::RunFileChooserOnUIThread: only for the visible tab,
  // one chooser at a time.
  if (tab->contents()->GetVisibility() != content::Visibility::VISIBLE ||
      tab->dialog()) {
    listener->FileSelectionCanceled();
    return;
  }
  tab->SetDialog(
      std::make_unique<FileChooser>(tab, std::move(listener), params.Clone()));
}

void EnumerateDirectory(scoped_refptr<content::FileSelectListener> listener,
                        const base::FilePath& path) {
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock()}, base::BindOnce(&ListFiles, path),
      base::BindOnce(
          [](scoped_refptr<content::FileSelectListener> listener,
             base::FilePath path, std::vector<base::FilePath> files) {
            listener->FileSelected(NativeFiles(files), path, Mode::kUploadFolder);
          },
          std::move(listener), path));
}

}  // namespace airframe
