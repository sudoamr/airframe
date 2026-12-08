// MOCK (see browser/mocks/README.md).
//
// Replaces: Chrome's built-in AI (chrome/browser/ai's AIManager over the
// optimization guide's on-device model, chrome/browser/on_device_translation,
// the language detection model), whose models (Gemini Nano, TranslateKit and
// its language packs, the language detection model) come from Google's
// component updater.
// With: the answers of a Chrome that has not downloaded any of them yet, as
// most users' Chrome: Chrome's own option and language checks, then
// "downloadable". create() after a user gesture starts a download that is
// still going (pending, progress 0), as a large model download on a slow line.
// Chrome's language lists are linked from //components or copied with their
// source named.
// Drop when: Airframe ships the models (component updater + Chrome's AI
// manager).

#ifndef AIRSIDE_BROWSER_MOCKS_AI_MODELS_H_
#define AIRSIDE_BROWSER_MOCKS_AI_MODELS_H_

#include "components/language_detection/content/common/language_detection.mojom-forward.h"
#include "media/mojo/mojom/speech_recognizer.mojom-forward.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "third_party/blink/public/mojom/ai/ai_manager.mojom-forward.h"
#include "third_party/blink/public/mojom/on_device_translation/translation_manager.mojom-forward.h"

namespace content {
class RenderFrameHost;
}

namespace airframe::mocks {

// LanguageModel, Summarizer (and the APIs Chrome doesn't expose).
void BindAIManager(content::RenderFrameHost* render_frame_host,
                   mojo::PendingReceiver<blink::mojom::AIManager> receiver);
// Translator.
void BindTranslationManager(
    mojo::PendingReceiver<blink::mojom::TranslationManager> receiver);
// LanguageDetector.
void BindLanguageDetectionDriver(
    mojo::PendingReceiver<language_detection::mojom::ContentLanguageDetectionDriver>
        receiver);

// SpeechRecognition.available()/install() with processLocally (Chrome's
// on-device speech recognition model, SODA).
void BindOnDeviceSpeechRecognition(
    mojo::PendingReceiver<media::mojom::OnDeviceSpeechRecognition> receiver);

}  // namespace airframe::mocks

#endif  // AIRSIDE_BROWSER_MOCKS_AI_MODELS_H_
