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
#include "airside/text/buildflags.h"
#if BUILDFLAG(AIRSIDE_PERSONA)
#include "airside/browser/install.h"
#include "airside/browser/profile.h"
#include "airside/persona/ablate.h"
#endif
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
#include "airside/persona/mac_voices.h"
#endif

namespace airframe {

namespace {

constexpr char kEngineId[] = "google-network-speech";

#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
// The Mac persona's voices (task 75): every macOS voice, as Chrome on macOS
// lists them (local, before Chrome's Google voices; mac_voices.h), whatever
// the install's language: macOS has them all. The default is the system
// voice, Samantha.
void AddMacVoices(std::vector<content::VoiceData>* out_voices) {
  for (const airside::persona::MacVoice& v : airside::persona::kMacVoices) {
    content::VoiceData voice;
    voice.name = v.name;
    voice.lang = v.lang;
    voice.engine_id = kEngineId;
    voice.remote = false;
    voice.native = false;
    // AVSpeechSynthesizer's events, as Chrome on macOS reports them.
    voice.events = {content::TTS_EVENT_START, content::TTS_EVENT_END,
                    content::TTS_EVENT_WORD, content::TTS_EVENT_ERROR};
    out_voices->push_back(std::move(voice));
  }
}
#endif

#if BUILDFLAG(AIRSIDE_WIN_TEXT)
// The Windows persona's own voices: what a stock Windows 11 in the display
// language of the install's locale has, as Chrome on Windows lists them
// (its OneCore voices: local, before Chrome's Google voices, the first the
// default). en-US's are measured; the others are Windows' names for its
// voices in those languages. Other locales get en-US's.
struct WindowsVoice {
  const char* locale;  // the install's Chrome UI locale
  const char* name;
  const char* lang;
};
constexpr WindowsVoice kWindowsVoices[] = {
    {"en-US", "Microsoft David - English (United States)", "en-US"},
    {"en-US", "Microsoft Mark - English (United States)", "en-US"},
    {"en-US", "Microsoft Zira - English (United States)", "en-US"},
    {"en-GB", "Microsoft George - English (United Kingdom)", "en-GB"},
    {"en-GB", "Microsoft Hazel - English (United Kingdom)", "en-GB"},
    {"en-GB", "Microsoft Susan - English (United Kingdom)", "en-GB"},
    {"ja", "Microsoft Ayumi - Japanese (Japan)", "ja-JP"},
    {"ja", "Microsoft Haruka - Japanese (Japan)", "ja-JP"},
    {"ja", "Microsoft Ichiro - Japanese (Japan)", "ja-JP"},
    {"ja", "Microsoft Sayaka - Japanese (Japan)", "ja-JP"},
    {"de", "Microsoft Hedda - German (Germany)", "de-DE"},
    {"de", "Microsoft Katja - German (Germany)", "de-DE"},
    {"de", "Microsoft Stefan - German (Germany)", "de-DE"},
    {"fr", "Microsoft Hortense - French (France)", "fr-FR"},
    {"fr", "Microsoft Julie - French (France)", "fr-FR"},
    {"fr", "Microsoft Paul - French (France)", "fr-FR"},
};

void AddWindowsVoices(content::BrowserContext* browser_context,
                      std::vector<content::VoiceData>* out_voices) {
  std::string locale = "en-US";
  if (browser_context) {
    const std::string install_locale =
        Profile::FromBrowserContext(browser_context)->install().Locale();
    for (const WindowsVoice& v : kWindowsVoices) {
      if (install_locale == v.locale) {
        locale = install_locale;
      }
    }
  }
  for (const WindowsVoice& v : kWindowsVoices) {
    if (locale != v.locale) {
      continue;
    }
    content::VoiceData voice;
    voice.name = v.name;
    voice.lang = v.lang;
    voice.engine_id = kEngineId;
    voice.remote = false;
    voice.native = false;
    // SAPI's events: Chrome on Windows reports words and sentences too.
    voice.events = {content::TTS_EVENT_START, content::TTS_EVENT_END,
                    content::TTS_EVENT_WORD, content::TTS_EVENT_SENTENCE,
                    content::TTS_EVENT_MARKER, content::TTS_EVENT_ERROR};
    out_voices->push_back(std::move(voice));
  }
}
#endif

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
#if BUILDFLAG(AIRSIDE_WIN_TEXT)
  if (!airside::persona::Off("voices")) {
    AddWindowsVoices(browser_context, out_voices);
  }
#elif BUILDFLAG(AIRSIDE_PERSONA_MAC)
  if (!airside::persona::Off("voices")) {
    AddMacVoices(out_voices);
  }
#endif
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
