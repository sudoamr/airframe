#include "tewaza/common/content_client.h"

#include "base/memory/ref_counted_memory.h"
#include "content/public/common/webplugininfo.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/base/resource/resource_bundle.h"

namespace tewaza {

ContentClient::ContentClient() = default;
ContentClient::~ContentClient() = default;

std::u16string ContentClient::GetLocalizedString(int message_id) {
  return l10n_util::GetStringUTF16(message_id);
}

std::string_view ContentClient::GetDataResource(
    int resource_id,
    ui::ResourceScaleFactor scale_factor) {
  return ui::ResourceBundle::GetSharedInstance().GetRawDataResourceForScale(
      resource_id, scale_factor);
}

scoped_refptr<base::RefCountedMemory> ContentClient::GetDataResourceBytes(
    int resource_id) {
  return ui::ResourceBundle::GetSharedInstance().LoadDataResourceBytes(
      resource_id);
}

std::string ContentClient::GetDataResourceString(int resource_id) {
  return ui::ResourceBundle::GetSharedInstance().LoadDataResourceString(
      resource_id);
}

gfx::Image& ContentClient::GetNativeImageNamed(int resource_id) {
  return ui::ResourceBundle::GetSharedInstance().GetNativeImageNamed(
      resource_id);
}

void ContentClient::AddPlugins(std::vector<content::WebPluginInfo>* plugins) {
  // A PDF entry, so Blink reports a PDF viewer the way Chrome's does:
  // navigator.pdfViewerEnabled, and the spec's fixed five-plugin list.
  content::WebPluginInfo pdf;
  pdf.name = u"PDF Viewer";
  pdf.path = base::FilePath(FILE_PATH_LITERAL("internal-pdf-viewer"));
  pdf.desc = u"Portable Document Format";
  pdf.type = content::WebPluginInfo::PLUGIN_TYPE_BROWSER_PLUGIN;
  for (const char* type : {"application/pdf", "text/pdf"}) {
    content::WebPluginMimeType mime(type, "pdf", "Portable Document Format");
    pdf.mime_types.push_back(mime);
  }
  plugins->push_back(pdf);
}

}  // namespace tewaza
