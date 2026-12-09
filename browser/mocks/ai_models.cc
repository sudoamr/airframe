// MOCK (see browser/mocks/README.md and ai_models.h).

#include "airside/browser/mocks/ai_models.h"

#include <string>
#include <string_view>
#include <vector>

#include "base/containers/fixed_flat_set.h"
#include "base/feature_list.h"
#include "base/no_destructor.h"
#include "base/strings/strcat.h"
#include "base/strings/string_util.h"
#include "components/language_detection/content/common/language_detection.mojom.h"
#include "components/soda/constants.h"
#include "media/base/media_switches.h"
#include "media/mojo/mojom/speech_recognizer.mojom.h"
#include "components/on_device_translation/public/language_pack.h"
#include "components/on_device_translation/public/supported_languages.h"
#include "components/on_device_translation/translation_manager_util.h"
#include "content/public/browser/global_routing_id.h"
#include "content/public/browser/render_frame_host.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/bindings/remote_set.h"
#include "services/network/public/mojom/permissions_policy/permissions_policy_feature.mojom.h"
#include "services/on_device_model/public/mojom/download_observer.mojom.h"
#include "third_party/blink/public/common/features.h"
#include "third_party/blink/public/mojom/ai/ai_language_model.mojom.h"
#include "third_party/blink/public/mojom/ai/ai_manager.mojom.h"
#include "third_party/blink/public/mojom/ai/ai_semantic_embedder.mojom.h"
#include "third_party/blink/public/mojom/ai/ai_summarizer.mojom.h"
#include "third_party/blink/public/mojom/on_device_translation/translation_manager.mojom.h"

namespace airframe::mocks {

namespace {

using blink::mojom::ModelAvailabilityCheckResult;

// Chrome reports download progress normalized to this many units
// (optimization_guide's on_device_model_download_progress_manager.h; Blink
// checks it).
constexpr uint64_t kNormalizedDownloadProgressMax = 0x10000;

// AILanguageModel / AISummarizer::GetEnabledLanguageBaseCodes
// (chrome/browser/ai/ai_language_model.cc, ai_summarizer.cc): the "langs"
// feature param default, "en,es,ja,de,fr", for both.
constexpr auto kEnabledLanguageBaseCodes =
    base::MakeFixedFlatSet<std::string_view>({"en", "es", "ja", "de", "fr"});

// language::ExtractBaseLanguage.
std::string_view BaseLanguage(std::string_view code) {
  return code.substr(0, code.find_first_of("-_"));
}

bool Enabled(const blink::mojom::AILanguageCodePtr& language) {
  return !language || kEnabledLanguageBaseCodes.contains(BaseLanguage(language->code));
}

bool AllEnabled(const std::vector<blink::mojom::AILanguageCodePtr>& languages) {
  return std::ranges::all_of(languages, [](const auto& l) { return Enabled(l); });
}

// AIManager::CheckAndFixLanguages with GetLanguages, for each API.
bool LanguagesSupported(const blink::mojom::AISummarizerCreateOptionsPtr& options) {
  return !options ||
         (AllEnabled(options->expected_input_languages) &&
          AllEnabled(options->expected_context_languages) &&
          (!options->output_language || options->output_language->code.empty() ||
           Enabled(options->output_language)));
}

bool LanguagesSupported(const blink::mojom::AILanguageModelCreateOptionsPtr& options) {
  if (!options) {
    return true;
  }
  for (const auto* list : {&options->expected_inputs, &options->expected_outputs}) {
    if (!list->has_value()) {
      continue;
    }
    for (const auto& expected : list->value()) {
      if (expected->languages && !AllEnabled(*expected->languages)) {
        return false;
      }
    }
  }
  return true;
}

// ai_manager.cc HasInvalidOutputTypes / HasMultimodalInputCapabilities.
bool HasInvalidOutputTypes(const blink::mojom::AILanguageModelCreateOptionsPtr& options) {
  if (!options || !options->expected_outputs) {
    return false;
  }
  for (const auto& expected : *options->expected_outputs) {
    switch (expected->type) {
      case blink::mojom::AILanguageModelPromptType::kText:
      case blink::mojom::AILanguageModelPromptType::kToolCall:
        break;
      case blink::mojom::AILanguageModelPromptType::kImage:
      case blink::mojom::AILanguageModelPromptType::kAudio:
      case blink::mojom::AILanguageModelPromptType::kToolResponse:
        return true;
    }
  }
  return false;
}

bool HasMultimodalInput(const blink::mojom::AILanguageModelCreateOptionsPtr& options) {
  if (!options || !options->expected_inputs) {
    return false;
  }
  for (const auto& expected : *options->expected_inputs) {
    if (expected->type == blink::mojom::AILanguageModelPromptType::kImage ||
        expected->type == blink::mojom::AILanguageModelPromptType::kAudio) {
      return true;
    }
  }
  return false;
}

// Gemini Nano: one model for the Prompt and Summarizer APIs. Once a page has
// started the download, Chrome answers "downloading" everywhere.
bool g_model_download_started = false;

ModelAvailabilityCheckResult ModelAvailability() {
  return g_model_download_started ? ModelAvailabilityCheckResult::kDownloading
                                  : ModelAvailabilityCheckResult::kDownloadable;
}

// A started download: progress 0 so far. Keeps the page's create() pending.
template <typename Client>
void StartDownload(mojo::PendingRemote<Client> client,
                   mojo::PendingRemote<on_device_model::mojom::DownloadObserver> monitor,
                   mojo::RemoteSet<Client>& clients,
                   mojo::RemoteSet<on_device_model::mojom::DownloadObserver>& monitors) {
  g_model_download_started = true;
  clients.Add(std::move(client));
  if (monitor) {
    mojo::Remote<on_device_model::mojom::DownloadObserver> remote(std::move(monitor));
    remote->OnDownloadProgressUpdate(0, kNormalizedDownloadProgressMax);
    monitors.Add(remote.Unbind());
  }
}

// ---- AIManager (Chrome: chrome/browser/ai/ai_manager.cc) ----------------------

class AIManagerMock : public blink::mojom::AIManager {
 public:
  static AIManagerMock& Get() {
    static base::NoDestructor<AIManagerMock> manager;
    return *manager;
  }

  void Bind(content::RenderFrameHost* rfh,
            mojo::PendingReceiver<blink::mojom::AIManager> receiver) {
    receivers_.Add(this, std::move(receiver),
                   rfh ? rfh->GetGlobalId() : content::GlobalRenderFrameHostId());
  }

  // blink::mojom::AIManager:
  void CanCreateLanguageModel(blink::mojom::AILanguageModelCreateOptionsPtr options,
                              CanCreateLanguageModelCallback callback) override {
    if (PolicyBlocked(network::mojom::PermissionsPolicyFeature::kLanguageModel)) {
      return;
    }
    if (HasInvalidOutputTypes(options) ||
        (HasMultimodalInput(options) &&
         !base::FeatureList::IsEnabled(blink::features::kAIPromptAPIMultimodalInput)) ||
        (options && options->tools && !options->tools->empty() &&
         !base::FeatureList::IsEnabled(blink::features::kAIPromptAPIToolUse))) {
      std::move(callback).Run(
          ModelAvailabilityCheckResult::kUnavailableModelAdaptationNotAvailable);
      return;
    }
    if (!LanguagesSupported(options)) {
      std::move(callback).Run(ModelAvailabilityCheckResult::kUnavailableUnsupportedLanguage);
      return;
    }
    std::move(callback).Run(ModelAvailability());
  }

  void CreateLanguageModel(
      mojo::PendingRemote<blink::mojom::AIManagerCreateLanguageModelClient> client,
      blink::mojom::AILanguageModelCreateOptionsPtr options,
      mojo::PendingRemote<on_device_model::mojom::DownloadObserver> monitor) override {
    if (PolicyBlocked(network::mojom::PermissionsPolicyFeature::kLanguageModel)) {
      return;
    }
    if (!LanguagesSupported(options)) {
      receivers_.ReportBadMessage("Unsupported language options");
      return;
    }
    StartDownload(std::move(client), std::move(monitor), language_model_clients_,
                  monitors_);
  }

  void CanCreateSummarizer(blink::mojom::AISummarizerCreateOptionsPtr options,
                           CanCreateSummarizerCallback callback) override {
    if (PolicyBlocked(network::mojom::PermissionsPolicyFeature::kSummarizer)) {
      return;
    }
    if (!LanguagesSupported(options)) {
      std::move(callback).Run(ModelAvailabilityCheckResult::kUnavailableUnsupportedLanguage);
      return;
    }
    std::move(callback).Run(ModelAvailability());
  }

  void CreateSummarizer(
      mojo::PendingRemote<blink::mojom::AIManagerCreateSummarizerClient> client,
      blink::mojom::AISummarizerCreateOptionsPtr options,
      mojo::PendingRemote<on_device_model::mojom::DownloadObserver> monitor) override {
    if (PolicyBlocked(network::mojom::PermissionsPolicyFeature::kSummarizer)) {
      return;
    }
    if (!LanguagesSupported(options)) {
      receivers_.ReportBadMessage("Unsupported language options");
      return;
    }
    StartDownload(std::move(client), std::move(monitor), summarizer_clients_,
                  monitors_);
  }

  // Chrome doesn't expose LanguageModel.params; nothing asks.
  void GetLanguageModelParams(GetLanguageModelParamsCallback callback) override {
    std::move(callback).Run(nullptr);
  }

  // Writer, Rewriter, Proofreader, the semantic embedder and decision models
  // are behind features Chrome doesn't enable; Blink doesn't expose them.
  void CanCreateWriter(blink::mojom::AIWriterCreateOptionsPtr options,
                       CanCreateWriterCallback callback) override {
    std::move(callback).Run(ModelAvailabilityCheckResult::kUnavailableFeatureNotEnabled);
  }
  void CreateWriter(mojo::PendingRemote<blink::mojom::AIManagerCreateWriterClient>,
                    blink::mojom::AIWriterCreateOptionsPtr,
                    mojo::PendingRemote<on_device_model::mojom::DownloadObserver>) override {
    receivers_.ReportBadMessage("Feature not enabled");
  }
  void CanCreateRewriter(blink::mojom::AIRewriterCreateOptionsPtr options,
                         CanCreateRewriterCallback callback) override {
    std::move(callback).Run(ModelAvailabilityCheckResult::kUnavailableFeatureNotEnabled);
  }
  void CreateRewriter(mojo::PendingRemote<blink::mojom::AIManagerCreateRewriterClient>,
                      blink::mojom::AIRewriterCreateOptionsPtr,
                      mojo::PendingRemote<on_device_model::mojom::DownloadObserver>) override {
    receivers_.ReportBadMessage("Feature not enabled");
  }
  void CanCreateProofreader(blink::mojom::AIProofreaderCreateOptionsPtr options,
                            CanCreateProofreaderCallback callback) override {
    std::move(callback).Run(ModelAvailabilityCheckResult::kUnavailableFeatureNotEnabled);
  }
  void CreateProofreader(
      mojo::PendingRemote<blink::mojom::AIManagerCreateProofreaderClient>,
      blink::mojom::AIProofreaderCreateOptionsPtr,
      mojo::PendingRemote<on_device_model::mojom::DownloadObserver>) override {
    receivers_.ReportBadMessage("Feature not enabled");
  }
  void CanCreateSemanticEmbedder(blink::mojom::AISemanticEmbedderCreateOptionsPtr options,
                                 CanCreateSemanticEmbedderCallback callback) override {
    std::move(callback).Run(ModelAvailabilityCheckResult::kUnavailableFeatureNotEnabled);
  }
  void CreateSemanticEmbedder(
      mojo::PendingRemote<blink::mojom::AIManagerCreateSemanticEmbedderClient>,
      blink::mojom::AISemanticEmbedderCreateOptionsPtr,
      mojo::PendingRemote<on_device_model::mojom::DownloadObserver>) override {
    receivers_.ReportBadMessage("Feature not enabled");
  }
  void GetSupportedEmbeddingSpaces(GetSupportedEmbeddingSpacesCallback callback) override {
    std::move(callback).Run({});
  }
  void CanCreateDecisionModel(blink::mojom::AIDecisionModelCreateOptionsPtr options,
                              CanCreateDecisionModelCallback callback) override {
    std::move(callback).Run(ModelAvailabilityCheckResult::kUnavailableFeatureNotEnabled);
  }
  void CreateDecisionModel(
      mojo::PendingRemote<blink::mojom::AIManagerCreateDecisionModelClient>,
      blink::mojom::AIDecisionModelCreateOptionsPtr,
      mojo::PendingRemote<on_device_model::mojom::DownloadObserver>) override {
    receivers_.ReportBadMessage("Feature not enabled");
  }

 private:
  friend class base::NoDestructor<AIManagerMock>;
  AIManagerMock() = default;

  // AIManager::IsPermissionsPolicyBlocked: a renderer asking anyway is bad.
  bool PolicyBlocked(network::mojom::PermissionsPolicyFeature feature) {
    content::RenderFrameHost* rfh =
        content::RenderFrameHost::FromID(receivers_.current_context());
    if (rfh && !rfh->IsFeatureEnabled(feature)) {
      receivers_.ReportBadMessage("Permissions policy disabled");
      return true;
    }
    return false;
  }

  mojo::ReceiverSet<blink::mojom::AIManager, content::GlobalRenderFrameHostId> receivers_;
  mojo::RemoteSet<blink::mojom::AIManagerCreateLanguageModelClient> language_model_clients_;
  mojo::RemoteSet<blink::mojom::AIManagerCreateSummarizerClient> summarizer_clients_;
  mojo::RemoteSet<on_device_model::mojom::DownloadObserver> monitors_;
};

// ---- TranslationManager (Chrome: TranslationManagerImpl over
// //components/on_device_translation's service controller) ------------------

// service_controller.cc SwitchLanguageCodeToIwIfHe / ForChinese.
std::string NormalizeLanguage(std::string_view code) {
  std::string out(code);
  if (out == "he") {
    out = "iw";
  } else if (base::StartsWith(out, "he-")) {
    out = base::StrCat({"iw-", out.substr(3)});
  }
  const std::string lower = base::ToLowerASCII(out);
  if (lower == "zh-cn" || lower == "zh-hans-cn" || lower == "cmn-hans-cn") {
    return "zh";
  }
  if (lower == "zh-tw" || lower == "zh-hant-tw" || lower == "cmn-hant-tw" ||
      lower == "zh-hk" || lower == "zh-hant-hk" || lower == "cmn-hant-hk") {
    return "zh-Hant";
  }
  return out;
}

std::optional<std::string> BestFit(std::string_view code) {
  return on_device_translation::LookupMatchingLocaleByBestFit(
      on_device_translation::kSupportedLanguageCodes, NormalizeLanguage(code));
}

class TranslationManagerMock : public blink::mojom::TranslationManager {
 public:
  static TranslationManagerMock& Get() {
    static base::NoDestructor<TranslationManagerMock> manager;
    return *manager;
  }

  void Bind(mojo::PendingReceiver<blink::mojom::TranslationManager> receiver) {
    receivers_.Add(this, std::move(receiver));
  }

  // blink::mojom::TranslationManager:
  void TranslationAvailable(blink::mojom::TranslatorLanguageCodePtr source_lang,
                            blink::mojom::TranslatorLanguageCodePtr target_lang,
                            TranslationAvailableCallback callback) override {
    std::optional<std::string> source = BestFit(source_lang->code);
    std::optional<std::string> target = BestFit(target_lang->code);
    if (!source || !target ||
        on_device_translation::CalculateRequiredLanguagePacks(*source, *target)
            .empty()) {
      std::move(callback).Run(
          blink::mojom::CanCreateTranslatorResult::kNoNotSupportedLanguage);
      return;
    }
    // OnDeviceTranslationServiceController::CanTranslateImpl with no library
    // and no language pack installed.
    std::move(callback).Run(blink::mojom::CanCreateTranslatorResult::
                                kAfterDownloadLibraryAndLanguagePackNotReady);
  }

  void CreateTranslator(
      mojo::PendingRemote<blink::mojom::TranslationManagerCreateTranslatorClient> client,
      blink::mojom::TranslatorCreateOptionsPtr options) override {
    // The library and language packs start downloading; the translator comes
    // when they are in.
    clients_.Add(std::move(client));
    if (options->observer_remote) {
      mojo::Remote<on_device_model::mojom::DownloadObserver> remote(
          std::move(options->observer_remote));
      remote->OnDownloadProgressUpdate(0, kNormalizedDownloadProgressMax);
      monitors_.Add(remote.Unbind());
    }
  }

 private:
  friend class base::NoDestructor<TranslationManagerMock>;
  TranslationManagerMock() = default;

  mojo::ReceiverSet<blink::mojom::TranslationManager> receivers_;
  mojo::RemoteSet<blink::mojom::TranslationManagerCreateTranslatorClient> clients_;
  mojo::RemoteSet<on_device_model::mojom::DownloadObserver> monitors_;
};

// ---- LanguageDetector (Chrome: the language detection model from the
// optimization guide) --------------------------------------------------------

class LanguageDetectionMock
    : public language_detection::mojom::ContentLanguageDetectionDriver {
 public:
  static LanguageDetectionMock& Get() {
    static base::NoDestructor<LanguageDetectionMock> driver;
    return *driver;
  }

  void Bind(mojo::PendingReceiver<language_detection::mojom::ContentLanguageDetectionDriver>
                receiver) {
    receivers_.Add(this, std::move(receiver));
  }

  void GetLanguageDetectionModelStatus(
      GetLanguageDetectionModelStatusCallback callback) override {
    std::move(callback).Run(
        language_detection::mojom::LanguageDetectionModelStatus::kAfterDownload);
  }

  // The model is downloading: the answer comes when it's in.
  void GetLanguageDetectionModel(GetLanguageDetectionModelCallback callback) override {
    waiting_.push_back(std::move(callback));
  }

 private:
  friend class base::NoDestructor<LanguageDetectionMock>;
  LanguageDetectionMock() = default;

  mojo::ReceiverSet<language_detection::mojom::ContentLanguageDetectionDriver> receivers_;
  std::vector<GetLanguageDetectionModelCallback> waiting_;
};

// ---- On-device speech recognition (Chrome: OnDeviceSpeechRecognitionImpl,
// chrome/browser/speech/, with SODA from the component updater) -------------

class SpeechRecognitionMock : public media::mojom::OnDeviceSpeechRecognition {
 public:
  static SpeechRecognitionMock& Get() {
    static base::NoDestructor<SpeechRecognitionMock> speech;
    return *speech;
  }

  void Bind(mojo::PendingReceiver<media::mojom::OnDeviceSpeechRecognition> receiver) {
    receivers_.Add(this, std::move(receiver));
  }

  void Available(const std::vector<std::string>& languages,
                 media::mojom::SpeechRecognitionQuality quality,
                 AvailableCallback callback) override {
    std::move(callback).Run(Supported(languages, quality)
                                ? media::mojom::AvailabilityStatus::kDownloadable
                                : media::mojom::AvailabilityStatus::kUnavailable);
  }

  // The language packs start downloading; success comes when they're in.
  void Install(const std::vector<std::string>& languages,
               media::mojom::SpeechRecognitionQuality quality,
               InstallCallback callback) override {
    if (!Supported(languages, quality)) {
      std::move(callback).Run(false);
      return;
    }
    installing_.push_back(std::move(callback));
  }

 private:
  friend class base::NoDestructor<SpeechRecognitionMock>;
  SpeechRecognitionMock() = default;

  // OnDeviceSpeechRecognitionImpl::Available's checks: the quality's model
  // feature, and a SODA language pack for every language.
  static bool Supported(const std::vector<std::string>& languages,
                        media::mojom::SpeechRecognitionQuality quality) {
    if (languages.empty()) {
      return false;
    }
    if (quality == media::mojom::SpeechRecognitionQuality::kConversation &&
        !base::FeatureList::IsEnabled(media::kOnDeviceWebSpeechGeminiNano)) {
      return false;
    }
    if (quality == media::mojom::SpeechRecognitionQuality::kDictation &&
        !base::FeatureList::IsEnabled(media::kOnDeviceWebSpeechSmallExpertModel)) {
      return false;
    }
    if (quality == media::mojom::SpeechRecognitionQuality::kConversation ||
        quality == media::mojom::SpeechRecognitionQuality::kDictation) {
      return true;
    }
    return std::ranges::all_of(languages, [](const std::string& language) {
      return speech::GetLanguageComponentConfigMatchingLanguageSubtag(language)
          .has_value();
    });
  }

  mojo::ReceiverSet<media::mojom::OnDeviceSpeechRecognition> receivers_;
  std::vector<InstallCallback> installing_;
};

}  // namespace

void BindOnDeviceSpeechRecognition(
    mojo::PendingReceiver<media::mojom::OnDeviceSpeechRecognition> receiver) {
  SpeechRecognitionMock::Get().Bind(std::move(receiver));
}

void BindAIManager(content::RenderFrameHost* render_frame_host,
                   mojo::PendingReceiver<blink::mojom::AIManager> receiver) {
  AIManagerMock::Get().Bind(render_frame_host, std::move(receiver));
}

void BindTranslationManager(
    mojo::PendingReceiver<blink::mojom::TranslationManager> receiver) {
  TranslationManagerMock::Get().Bind(std::move(receiver));
}

void BindLanguageDetectionDriver(
    mojo::PendingReceiver<language_detection::mojom::ContentLanguageDetectionDriver>
        receiver) {
  LanguageDetectionMock::Get().Bind(std::move(receiver));
}

}  // namespace airframe::mocks
