#ifndef AIRSIDE_BROWSER_GOOGLE_VOICES_ENGINE_H_
#define AIRSIDE_BROWSER_GOOGLE_VOICES_ENGINE_H_

#include <memory>
#include <string>
#include <vector>

#include "content/public/browser/tts_controller.h"

namespace airframe {

// Chrome's "Google ..." speech voices (its Google Network Speech component
// extension): the same voices, generated from that extension's manifest, as
// a content TtsEngineDelegate. Chrome sends their text to Google's speech
// servers; here macOS speaks it in the voice's language. Like Chrome's, they
// report only start, end and error.
class GoogleVoices : public content::TtsEngineDelegate {
 public:
  GoogleVoices();
  GoogleVoices(const GoogleVoices&) = delete;
  GoogleVoices& operator=(const GoogleVoices&) = delete;
  ~GoogleVoices() override;

  // Registers with content's TtsController.
  static void Install();

  // content::TtsEngineDelegate:
  void GetVoices(content::BrowserContext* browser_context,
                 const GURL& source_url,
                 std::vector<content::VoiceData>* out_voices) override;
  void Speak(content::TtsUtterance* utterance,
             const content::VoiceData& voice) override;
  void Stop(content::TtsUtterance* utterance) override;
  void Pause(content::TtsUtterance* utterance) override;
  void Resume(content::TtsUtterance* utterance) override;
  void UninstallLanguageRequest(content::BrowserContext*, const std::string&,
                                const std::string&, int, bool) override;
  void InstallLanguageRequest(content::BrowserContext*, const std::string&,
                              const std::string&, int) override;
  void LanguageStatusRequest(content::BrowserContext*, const std::string&,
                             const std::string&, int) override;
  void LoadBuiltInTtsEngine(content::BrowserContext*) override;
  bool IsBuiltInTtsEngineInitialized(content::BrowserContext*) override;

 private:
  struct Speaker;
  std::unique_ptr<Speaker> speaker_;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_GOOGLE_VOICES_ENGINE_H_
