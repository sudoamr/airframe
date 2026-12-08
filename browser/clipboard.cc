#include "airside/browser/clipboard.h"

#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/supports_user_data.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/web_contents.h"
#include "airside/browser/tab.h"
#include "ui/base/clipboard/clipboard.h"
#include "ui/base/clipboard/clipboard_buffer.h"
#include "ui/base/clipboard/clipboard_format_type.h"
#include "ui/base/clipboard/clipboard_metadata.h"
#include "ui/base/clipboard/clipboard_sequence_number_token.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/gfx/codec/png_codec.h"

namespace airframe {

namespace {

const char kStoreKey[] = "airside-clipboard";

// A profile's clipboard: what its pages copied last.
struct Store : base::SupportsUserData::Data {
  Store() {
    static int last = 0;
    id = ++last;
  }
  int id = 0;
  content::ClipboardPasteData data;
  // The clipboard's sequence number when the copy being written began: a
  // copy's formats come one by one, then the clipboard commits them (and
  // its number changes).
  std::optional<ui::ClipboardSequenceNumberToken> writing;
};

// The profile whose copy the clipboard holds (Store::id); 0: none.
int g_last_writer = 0;

Store* StoreFor(content::BrowserContext* context) {
  if (!context) {
    return nullptr;
  }
  auto* store = static_cast<Store*>(context->GetUserData(kStoreKey));
  if (!store) {
    auto made = std::make_unique<Store>();
    store = made.get();
    context->SetUserData(kStoreKey, std::move(made));
  }
  return store;
}

ui::ClipboardSequenceNumberToken ClipboardNumber() {
  return ui::Clipboard::GetForCurrentThread()->GetSequenceNumber(
      ui::ClipboardBuffer::kCopyPaste);
}

std::vector<uint8_t> PngOf(const content::ClipboardPasteData& data) {
  if (!data.png.empty() || data.bitmap.drawsNothing()) {
    return data.png;
  }
  return gfx::PNGCodec::EncodeBGRASkBitmap(data.bitmap,
                                           /*discard_transparency=*/false)
      .value_or(std::vector<uint8_t>());
}

// The tab tells its owner what was copied once the copy's formats are in.
void ReportCopy(content::WebContents* contents) {
  Tab* tab = Tab::FromWebContents(contents);
  if (tab) {
    tab->ClipboardWritten();
  }
}

}  // namespace

void OnClipboardCopy(const content::ClipboardEndpoint& source,
                     const ui::ClipboardFormatType& type,
                     const content::ClipboardPasteData& data) {
  Store* store = StoreFor(source.browser_context());
  if (!store) {
    return;
  }
  const ui::ClipboardSequenceNumberToken number = ClipboardNumber();
  if (store->writing != number) {
    store->data = content::ClipboardPasteData();
    store->writing = number;
  }
  if (!data.bitmap.drawsNothing()) {
    store->data.png = PngOf(data);
  }
  content::ClipboardPasteData copy = data;
  copy.bitmap = SkBitmap();
  store->data.Merge(std::move(copy));
  g_last_writer = store->id;
  ReportCopy(source.web_contents());
}

void OnClipboardPaste(const content::ClipboardEndpoint& destination,
                      const ui::ClipboardMetadata& metadata,
                      content::ClipboardPasteData& data) {
  Store* store = StoreFor(destination.browser_context());
  if (!store || store->id == g_last_writer) {
    return;  // its own copy, as Chrome's clipboard gives it
  }
  // Another profile's copy: this profile's own last one instead.
  const ui::ClipboardFormatType& type = metadata.format_type;
  const content::ClipboardPasteData& own = store->data;
  content::ClipboardPasteData out;
  if (type == ui::ClipboardFormatType::PlainTextType()) {
    out.text = own.text;
  } else if (type == ui::ClipboardFormatType::HtmlType()) {
    out.html = own.html;
  } else if (type == ui::ClipboardFormatType::SvgType()) {
    out.svg = own.svg;
  } else if (type == ui::ClipboardFormatType::RtfType()) {
    out.rtf = own.rtf;
  } else if (type == ui::ClipboardFormatType::PngType() ||
             type == ui::ClipboardFormatType::BitmapType()) {
    out.png = own.png;
  } else if (type == ui::ClipboardFormatType::DataTransferCustomType()) {
    out.custom_data = own.custom_data;
  }
  data = std::move(out);
}

void WriteClipboardText(content::WebContents* contents,
                        const std::u16string& text,
                        bool copied) {
  Store* store = StoreFor(contents->GetBrowserContext());
  {
    ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
    writer.WriteText(text);
  }
  store->data = content::ClipboardPasteData();
  store->data.text = text;
  store->writing.reset();
  g_last_writer = store->id;
  if (copied) {
    ReportCopy(contents);
  }
}

base::DictValue ReadClipboard(content::WebContents* contents) {
  Store* store = StoreFor(contents->GetBrowserContext());
  base::DictValue d;
  if (!store) {
    return d;
  }
  const content::ClipboardPasteData& data = store->data;
  if (!data.text.empty()) {
    d.Set("text", data.text);
  }
  if (!data.html.empty()) {
    d.Set("html", data.html);
  }
  if (!data.png.empty()) {
    d.Set("png", base::Base64Encode(data.png));
  }
  return d;
}

}  // namespace airframe
