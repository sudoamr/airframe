#include "tewaza/browser/google_voices_mac.h"

#import <AVFoundation/AVFoundation.h>

#include <algorithm>

#include "base/no_destructor.h"
#include "base/strings/sys_string_conversions.h"
#include "content/public/browser/tts_utterance.h"
#include "tewaza/browser/google_voices.h"

// Reports the synthesizer's progress as the Google voices' events.
@interface TewazaGoogleVoiceDelegate : NSObject <AVSpeechSynthesizerDelegate>
@property(nonatomic) int utteranceId;
@property(nonatomic) int textLength;
@end

@implementation TewazaGoogleVoiceDelegate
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

namespace tewaza {

namespace {

constexpr char kEngineId[] = "google-network-speech";

}  // namespace

struct GoogleVoices::Speaker {
  AVSpeechSynthesizer* __strong synthesizer = [[AVSpeechSynthesizer alloc] init];
  TewazaGoogleVoiceDelegate* __strong delegate = [[TewazaGoogleVoiceDelegate alloc] init];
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

}  // namespace tewaza
