#include "airside/browser/google_voices_engine.h"

#import <AVFoundation/AVFoundation.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "base/no_destructor.h"
#include "base/strings/sys_string_conversions.h"
#include "content/public/browser/tts_utterance.h"
#include "airside/browser/google_voices.h"
#include "airside/browser/install.h"
#include "airside/browser/profile.h"

// Reports the synthesizer's progress as the Google voices' events.
@interface AirframeGoogleVoiceDelegate : NSObject <AVSpeechSynthesizerDelegate>
@property(nonatomic) int utteranceId;
@property(nonatomic) int textLength;
@end

@implementation AirframeGoogleVoiceDelegate
@synthesize utteranceId = _utteranceId;
@synthesize textLength = _textLength;
- (void)speechSynthesizer:(AVSpeechSynthesizer*)synthesizer
    didStartSpeechUtterance:(AVSpeechUtterance*)utterance {
  content::TtsController::GetInstance()->OnTtsEvent(
      self.utteranceId, content::TTS_EVENT_START, 0, -1, std::string());
}

- (void)speechSynthesizer:(AVSpeechSynthesizer*)synthesizer
    didFinishSpeechUtterance:(AVSpeechUtterance*)utterance {
  content::TtsController::GetInstance()->OnTtsEvent(
      self.utteranceId, content::TTS_EVENT_END, self.textLength, 0, std::string());
}
@end

namespace airframe {

namespace {

constexpr char kEngineId[] = "google-network-speech";

// The macOS voices a page can see, as they come on a Mac nobody added voices
// to: only default-quality voices (enhanced and premium ones, and Personal
// Voice, are downloads or a person's own).
struct NativeVoice {
  std::string name;
  std::string language;
  bool stock;
};

const std::map<std::string, NativeVoice>& NativeVoices() {
  static const base::NoDestructor<std::map<std::string, NativeVoice>> voices([] {
    std::map<std::string, NativeVoice> map;
    for (AVSpeechSynthesisVoice* voice in AVSpeechSynthesisVoice.speechVoices) {
      if (!voice.name || !voice.identifier) {
        continue;
      }
      bool personal = false;
      if (@available(macOS 14.0, *)) {
        personal =
            (voice.voiceTraits & AVSpeechSynthesisVoiceTraitIsPersonalVoice) != 0;
      }
      map[base::SysNSStringToUTF8(voice.identifier)] = {
          base::SysNSStringToUTF8(voice.name),
          base::SysNSStringToUTF8(voice.language),
          voice.quality == AVSpeechSynthesisVoiceQualityDefault && !personal};
    }
    return map;
  }());
  return *voices;
}

// Rewrites the Mac voices content listed (content/browser/speech/tts_mac.mm)
// as that code would list them on a stock Mac set to the install's language:
// no added voices; names that repeat get the language in the Mac's language,
// "Eddy (Englisch (USA))"; that language's default voice first (no person
// picked another in Spoken Content).
void ListNativeVoicesAsInstall(const Install& install,
                               std::vector<content::VoiceData>* voices) {
  const std::string first_language =
      install.AcceptLanguages().substr(0, install.AcceptLanguages().find(','));
  NSLocale* mac_locale = [NSLocale
      localeWithLocaleIdentifier:base::SysUTF8ToNSString(first_language)];
  AVSpeechSynthesisVoice* default_voice = [AVSpeechSynthesisVoice
      voiceWithLanguage:base::SysUTF8ToNSString(first_language)];
  const std::string default_id =
      default_voice ? base::SysNSStringToUTF8(default_voice.identifier) : "";

  const auto& natives = NativeVoices();
  std::vector<content::VoiceData> kept;
  std::map<std::string, int> name_counts;
  for (content::VoiceData& voice : *voices) {
    if (!voice.native) {
      continue;
    }
    auto it = natives.find(voice.native_voice_identifier);
    if (it == natives.end() || !it->second.stock) {
      continue;
    }
    voice.name = it->second.name;
    voice.lang = it->second.language;
    ++name_counts[voice.name];
    kept.push_back(std::move(voice));
  }
  // Sorted by name as content sorts them (before any suffix, so voices that
  // share a name stay in macOS's order), then the default voice first.
  std::ranges::stable_sort(kept, [](const content::VoiceData& a,
                                    const content::VoiceData& b) {
    return [base::SysUTF8ToNSString(a.name)
               compare:base::SysUTF8ToNSString(b.name)] == NSOrderedAscending;
  });
  for (content::VoiceData& voice : kept) {
    if (name_counts[voice.name] > 1) {
      NSString* language = [mac_locale
          localizedStringForLocaleIdentifier:base::SysUTF8ToNSString(voice.lang)];
      voice.name = base::SysNSStringToUTF8([NSString
          stringWithFormat:@"%@ (%@)", base::SysUTF8ToNSString(voice.name),
                           language]);
    }
  }
  auto default_it = std::ranges::find_if(kept, [&](const auto& voice) {
    return voice.native_voice_identifier == default_id;
  });
  if (default_it != kept.end()) {
    std::rotate(kept.begin(), default_it, default_it + 1);
  }
  std::vector<content::VoiceData> others;
  for (content::VoiceData& voice : *voices) {
    if (!voice.native) {
      others.push_back(std::move(voice));
    }
  }
  *voices = std::move(kept);
  for (content::VoiceData& voice : others) {
    voices->push_back(std::move(voice));
  }
}

}  // namespace

struct GoogleVoices::Speaker {
  AVSpeechSynthesizer* __strong synthesizer = [[AVSpeechSynthesizer alloc] init];
  AirframeGoogleVoiceDelegate* __strong delegate = [[AirframeGoogleVoiceDelegate alloc] init];
  Speaker() { synthesizer.delegate = delegate; }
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
  // Content listed this machine's voices; a page sees its install's Mac's.
  if (browser_context) {
    ListNativeVoicesAsInstall(
        Profile::FromBrowserContext(browser_context)->install(), out_voices);
  }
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
  NSString* text = base::SysUTF8ToNSString(utterance->GetText());
  AVSpeechUtterance* speech = [AVSpeechUtterance speechUtteranceWithString:text];
  speech.voice = [AVSpeechSynthesisVoice
      voiceWithLanguage:base::SysUTF8ToNSString(voice.lang)];
  const content::UtteranceContinuousParameters& params =
      utterance->GetContinuousParameters();
  // Web Speech rate 1 is normal speed; pitch and volume in [0, 2] and [0, 1].
  if (params.rate > 0) {
    speech.rate = std::clamp<float>(AVSpeechUtteranceDefaultSpeechRate * params.rate,
                                    AVSpeechUtteranceMinimumSpeechRate,
                                    AVSpeechUtteranceMaximumSpeechRate);
  }
  if (params.pitch >= 0) {
    speech.pitchMultiplier = std::clamp<float>(params.pitch, 0.5f, 2.0f);
  }
  if (params.volume >= 0) {
    speech.volume = std::clamp<float>(params.volume, 0.0f, 1.0f);
  }
  speaker_->delegate.utteranceId = utterance->GetId();
  speaker_->delegate.textLength = static_cast<int>(utterance->GetText().size());
  [speaker_->synthesizer speakUtterance:speech];
}

void GoogleVoices::Stop(content::TtsUtterance* utterance) {
  [speaker_->synthesizer stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
}

void GoogleVoices::Pause(content::TtsUtterance* utterance) {
  [speaker_->synthesizer pauseSpeakingAtBoundary:AVSpeechBoundaryImmediate];
}

void GoogleVoices::Resume(content::TtsUtterance* utterance) {
  [speaker_->synthesizer continueSpeaking];
}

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
