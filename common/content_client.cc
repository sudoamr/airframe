#include "tewaza/common/content_client.h"

#include <optional>

#include "base/memory/ref_counted_memory.h"
#include "base/apple/bundle_locations.h"
#include "build/build_config.h"
#include "content/public/common/cdm_info.h"
#include "content/public/common/webplugininfo.h"
#include "media/cdm/cdm_host_file.h"
#include "media/media_buildflags.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/base/resource/resource_bundle.h"
#include "tewaza/common/widevine_cdm.h"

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

void ContentClient::AddContentDecryptionModules(
    std::vector<content::CdmInfo>* cdms,
    std::vector<media::CdmHostFilePath>* cdm_host_file_paths) {
#if BUILDFLAG(IS_LINUX)
  // Widevine has to be loaded before the zygote is locked down, so it is
  // registered here, which every process asks (Chrome's
  // AddSoftwareSecureWidevine, cdm_registration.cc).
  if (cdms) {
    if (std::optional<content::CdmInfo> widevine = FindWidevineCdm()) {
      cdms->push_back(std::move(*widevine));
    }
  }
#endif
  // On the Mac, Widevine is registered by the browser (browser/widevine.cc). Here,
  // the files the CDM verifies its host by, as Chrome's AddCdmHostFilePaths
  // (chrome/common/media/cdm_host_file_path.cc) lists them on Mac: the
  // framework binary and its signature in the framework's Resources.
#if BUILDFLAG(ENABLE_CDM_HOST_VERIFICATION) && BUILDFLAG(IS_MAC)
  if (cdm_host_file_paths) {
    const base::FilePath framework = base::apple::FrameworkBundlePath();
    cdm_host_file_paths->emplace_back(
        framework.Append("Tewaza Framework"),
        framework.Append("Resources").Append("Tewaza Framework.sig"));
  }
#endif
}

}  // namespace tewaza
