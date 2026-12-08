#ifndef AIRSIDE_COMMON_CONTENT_CLIENT_H_
#define AIRSIDE_COMMON_CONTENT_CLIENT_H_

#include <string>
#include <string_view>
#include <vector>

#include "content/public/common/content_client.h"

namespace airframe {

// Shared by every process: localized strings and resources (Blink's user
// agent stylesheets, error pages, ...) come from airframe.pak.
class ContentClient : public content::ContentClient {
 public:
  ContentClient();
  ContentClient(const ContentClient&) = delete;
  ContentClient& operator=(const ContentClient&) = delete;
  ~ContentClient() override;

  // content::ContentClient:
  std::u16string GetLocalizedString(int message_id) override;
  std::string_view GetDataResource(
      int resource_id,
      ui::ResourceScaleFactor scale_factor) override;
  scoped_refptr<base::RefCountedMemory> GetDataResourceBytes(
      int resource_id) override;
  std::string GetDataResourceString(int resource_id) override;
  gfx::Image& GetNativeImageNamed(int resource_id) override;
  void AddPlugins(std::vector<content::WebPluginInfo>* plugins) override;
  void AddContentDecryptionModules(
      std::vector<content::CdmInfo>* cdms,
      std::vector<media::CdmHostFilePath>* cdm_host_file_paths) override;
};

}  // namespace airframe

#endif  // AIRSIDE_COMMON_CONTENT_CLIENT_H_
