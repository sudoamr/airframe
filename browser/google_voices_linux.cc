#include "airside/browser/google_voices_engine.h"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "content/public/browser/tts_controller.h"
#include "content/public/browser/tts_utterance.h"
#include "airside/browser/google_voices.h"

namespace airframe {

namespace {

constexpr char kEngineId[] = "google-network-speech";

}  // namespace

// Chrome's Google voices (network voices: Chrome sends the text to Google and
// plays the audio). A server has no audio device: an utterance starts and
// ends at a speaking pace, with no sound.
struct GoogleVoices::Speaker {
  int utterance_id = -1;
  base::WeakPtrFactory<Speaker> weak_factory{this};
};

GoogleVoices::GoogleVoices() : speaker_(std::make_unique<Speaker>()) {}
GoogleVoices::~GoogleVoices() = default;

// static
void GoogleVoices::Install() {
  static base::NoDestructor<GoogleVoices> engine;
  content::TtsController::GetInstance()->SetTtsEngineDelegate(engine.get());
}

void GoogleVoices::GetVoices(content::BrowserContext* browser_context,
                             const GURL& source_url,
                             std::vector<content::VoiceData>* out_voices) {
  for (const GoogleVoice& v : kGoogleVoices) {
    content::VoiceData voice;
    voice.name = v.name;
    voice.lang = v.lang;
    voice.engine_id = kEngineId;
    voice.remote = v.remote;
    voice.native = false;
    if (v.start) {
      voice.events.insert(content::TTS_EVENT_START);
    }
    if (v.end) {
      voice.events.insert(content::TTS_EVENT_END);
    }
    if (v.error) {
      voice.events.insert(content::TTS_EVENT_ERROR);
    }
    out_voices->push_back(std::move(voice));
  }
}

void GoogleVoices::Speak(content::TtsUtterance* utterance,
                         const content::VoiceData& voice) {
  const int id = utterance->GetId();
  const int length = static_cast<int>(utterance->GetText().size());
  const double rate = std::clamp(utterance->GetContinuousParameters().rate > 0
                                     ? utterance->GetContinuousParameters().rate
                                     : 1.0,
                                 0.1, 10.0);
  speaker_->utterance_id = id;
  content::TtsController::GetInstance()->OnTtsEvent(id, content::TTS_EVENT_START,
                                                     0, -1, std::string());
  // About 14 characters a second at rate 1.
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<Speaker> speaker, int id, int length) {
            if (!speaker || speaker->utterance_id != id) {
              return;
            }
            speaker->utterance_id = -1;
            content::TtsController::GetInstance()->OnTtsEvent(
                id, content::TTS_EVENT_END, length, 0, std::string());
          },
          speaker_->weak_factory.GetWeakPtr(), id, length),
      base::Milliseconds(length * 70 / rate + 300));
}

void GoogleVoices::Stop(content::TtsUtterance* utterance) {
  speaker_->utterance_id = -1;
}
void GoogleVoices::Pause(content::TtsUtterance* utterance) {}
void GoogleVoices::Resume(content::TtsUtterance* utterance) {}

// Language packs are a ChromeOS notion.
void GoogleVoices::UninstallLanguageRequest(content::BrowserContext*,
                                            const std::string&,
                                            const std::string&,
                                            int,
                                            bool) {}
void GoogleVoices::InstallLanguageRequest(content::BrowserContext*,
                                          const std::string&,
                                          const std::string&,
                                          int) {}
void GoogleVoices::LanguageStatusRequest(content::BrowserContext*,
                                         const std::string&,
                                         const std::string&,
                                         int) {}
void GoogleVoices::LoadBuiltInTtsEngine(content::BrowserContext*) {}
bool GoogleVoices::IsBuiltInTtsEngineInitialized(content::BrowserContext*) {
  return true;
}

}  // namespace airframe
