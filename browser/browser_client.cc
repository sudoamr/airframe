#include "airside/browser/browser_client.h"

#include "third_party/blink/public/mojom/cpu_performance.mojom-shared.h"
#include "base/strings/string_number_conversions.h"
#include "components/embedder_support/user_agent_utils.h"
#include "base/version_info/version_info.h"
#include "content/public/browser/web_contents_view_delegate.h"
#include "net/http/http_util.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "airside/app/paths.h"
#include "airside/browser/browser_main_parts.h"
#include "airside/browser/clipboard.h"
#include "airside/browser/view_delegate.h"
#include "third_party/blink/public/common/user_agent/user_agent_metadata.h"

#include "base/containers/extend.h"
#include "base/feature_list.h"
#include "net/base/features.h"
#include "net/cert/x509_util.h"
#include "net/net_buildflags.h"
#include "services/network/public/mojom/ssl_config.mojom.h"
#if BUILDFLAG(CHROME_ROOT_STORE_SUPPORTED)
#include "net/cert/internal/trust_store_chrome.h"
#endif

#include "airside/common/version.h"
#include "base/strings/utf_string_conversions.h"
#include "content/public/browser/web_contents.h"
#include "airside/browser/bluetooth.h"
#include "airside/browser/media_device_labels.h"
#include "airside/browser/web_share.h"
#include "airside/browser/badging.h"
#include "airside/browser/profile.h"
#include "airside/app/host_config.h"
#include "airside/browser/safe_storage.h"
#include "airside/browser/skp_capture.h"
#include "airside/app/paths.h"
#include "airside/common/switches.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/common/content_switches.h"
#include "third_party/blink/public/common/switches.h"
#include "ui/base/clipboard/clipboard_metadata.h"
#include "ui/base/ui_base_switches.h"
#include "services/device/public/mojom/time_zone_monitor.mojom.h"
#include "airside/browser/webauthn.h"
#include "airside/browser/mocks/platform_authenticator.h"
#include "airside/browser/mocks/ai_models.h"
#include "airside/browser/mocks/media_router.h"
#include "media/mojo/mojom/speech_recognizer.mojom.h"
#include "components/language_detection/content/common/language_detection.mojom.h"
#include "third_party/blink/public/mojom/ai/ai_manager.mojom.h"
#include "third_party/blink/public/mojom/on_device_translation/translation_manager.mojom.h"
#include "content/public/browser/authenticator_request_client_delegate.h"
#include "base/no_destructor.h"
#include "airside/browser/http_auth.h"
#include "airside/browser/popups.h"
#include "content/public/common/window_container_type.mojom.h"
#include "airside/browser/external_protocol.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/login_delegate.h"
#include "net/http/http_response_headers.h"
#include "content/public/browser/service_worker_version_base_info.h"
#include "mojo/public/cpp/bindings/binder_map.h"
#include "airside/browser/font_defaults.h"
#include "third_party/icu/source/common/unicode/uchar.h"
#include "third_party/icu/source/common/unicode/uscript.h"
#include "third_party/blink/public/common/web_preferences/web_preferences.h"
#include "third_party/blink/public/mojom/css/preferred_color_scheme.mojom.h"
#include "ui/gfx/font_list.h"
#include "ui/native_theme/native_theme.h"
#include "build/build_config.h"
#include "airside/text/buildflags.h"
#if BUILDFLAG(AIRSIDE_PERSONA)
#include "airside/persona/ablate.h"
#include "airside/persona/platform.h"
#include "third_party/blink/public/common/renderer_preferences/renderer_preferences.h"
#include "ui/base/pointer/pointer_device.h"
#endif
#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
#include "services/device/public/cpp/geolocation/geolocation_system_permission_manager.h"
#endif

#include "airside/browser/network/proxy.h"
#include "services/network/public/mojom/http_raw_headers.mojom.h"
#include "services/network/public/mojom/websocket.mojom.h"

namespace airframe {

BrowserClient::BrowserClient() = default;
BrowserClient::~BrowserClient() = default;

std::unique_ptr<content::BrowserMainParts> BrowserClient::CreateBrowserMainParts(
    bool is_integration_test) {
  return std::make_unique<BrowserMainParts>();
}

std::string BrowserClient::GetProduct() {
  return embedder_support::GetProductAndVersion();
}

std::string BrowserClient::GetUserAgent() {
#if BUILDFLAG(AIRSIDE_PERSONA)
  // The persona (airside/persona/README.md): Chrome on Windows' or macOS's
  // reduced User-Agent.
  if (airside::persona::Off("ua")) {
    return embedder_support::GetUserAgent();
  }
  return embedder_support::BuildUserAgentFromOSAndProduct(
      airside::persona::kUserAgentPlatform,
      embedder_support::GetProductAndVersion());
#else
  return embedder_support::GetUserAgent();
#endif
}

// static
blink::UserAgentMetadata BrowserClient::UserAgentMetadata() {
  blink::UserAgentMetadata metadata = embedder_support::GetUserAgentMetadata();
  // Chrome's branded build adds "Google Chrome"; same generator, same seed.
  const std::string major_string = version_info::GetMajorVersionNumber();
  int major = 0;
  base::StringToInt(major_string, &major);
  // The engine's own version: we claim exactly what we are (claiming another
  // build than the engine's is what anti-detect classifiers look for).
  const std::string full(version_info::GetVersionNumber());
  metadata.brand_version_list = embedder_support::GenerateBrandVersionList(
      major, "Google Chrome", major_string,
      blink::UserAgentBrandVersionType::kMajorVersion);
  metadata.brand_full_version_list = embedder_support::GenerateBrandVersionList(
      major, "Google Chrome", full,
      blink::UserAgentBrandVersionType::kFullVersion);
#if BUILDFLAG(AIRSIDE_PERSONA)
  // The persona: what Chrome on Windows 11 24H2 (x64) or macOS on Apple
  // Silicon (arm) sends.
  if (airside::persona::Off("ua")) {
    return metadata;
  }
  metadata.platform = airside::persona::kPlatform;
  metadata.platform_version = airside::persona::kPlatformVersion;
  // Task 71's ablation runs: another OS release (15.0.0 is Windows 23H2).
  if (const char* version = getenv("AIRSIDE_PERSONA_PLATFORM_VERSION")) {
    metadata.platform_version = version;
  }
  metadata.architecture = airside::persona::kArchitecture;
  metadata.bitness = airside::persona::kBitness;
  metadata.wow64 = false;
  metadata.model = std::string();
#endif
  return metadata;
}

blink::UserAgentMetadata BrowserClient::GetUserAgentMetadata() {
  return UserAgentMetadata();
}

std::optional<int> BrowserClient::GetCpuPerformanceTierOverride(
    content::BrowserContext* browser_context) {
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
  // The Mac persona: navigator.cpuPerformance as Chrome rates an Apple M1
  // Pro (cpu_performance.cc: Apple silicon is kUltra), not this machine's
  // cores (task 75; Clearcote checks it against hardwareConcurrency).
  if (!airside::persona::Off("cores")) {
    return static_cast<int>(blink::mojom::PerformanceTier::kUltra);
  }
#endif
#if BUILDFLAG(AIRSIDE_WIN_TEXT)
  // The Windows persona: its 12 threads are Chrome's high tier
  // (GetTierFromCores), not this machine's cores (task 79).
  if (!airside::persona::Off("cores")) {
    return static_cast<int>(blink::mojom::PerformanceTier::kHigh);
  }
#endif
  return std::nullopt;
}

std::unique_ptr<content::WebContentsViewDelegate>
BrowserClient::GetWebContentsViewDelegate(content::WebContents* web_contents) {
  return CreateViewDelegate(web_contents);
}

void BrowserClient::IsClipboardPasteAllowedByPolicy(
    const content::ClipboardEndpoint& source,
    const content::ClipboardEndpoint& destination,
    const ui::ClipboardMetadata& metadata,
    content::ClipboardPasteData clipboard_paste_data,
    IsClipboardPasteAllowedCallback callback) {
  OnClipboardPaste(destination, metadata, clipboard_paste_data);
  std::move(callback).Run(std::move(clipboard_paste_data));
}

void BrowserClient::IsClipboardCopyAllowedByPolicy(
    const content::ClipboardEndpoint& source,
    const ui::ClipboardMetadata& metadata,
    const content::ClipboardPasteData& data,
    IsClipboardCopyAllowedCallback callback) {
  OnClipboardCopy(source, metadata.format_type, data);
  std::move(callback).Run(metadata.format_type, data, std::nullopt);
}

bool BrowserClient::ShouldForceDownloadResource(
    content::BrowserContext* browser_context,
    const GURL& url,
    const std::string& mime_type) {
  // No PDF viewer yet: a PDF opened in a tab downloads instead of rendering
  // as an empty plugin page.
  return mime_type == "application/pdf" || mime_type == "text/pdf";
}

std::string BrowserClient::GetAcceptLangs(content::BrowserContext* context) {
  return Profile::FromBrowserContext(context)->install().AcceptLanguages();
}

#if BUILDFLAG(AIRSIDE_PERSONA)
void BrowserClient::UpdateRendererPreferencesForWorker(
    content::BrowserContext* browser_context,
    blink::RendererPreferences* out_prefs) {
  content::ContentBrowserClient::UpdateRendererPreferencesForWorker(
      browser_context, out_prefs);
  // The persona (task 79): Chrome gives shared and service workers the
  // pages' accept languages (renderer_preferences_util); without this their
  // navigator.languages is the bare locale ("en-US" against the page's
  // "en-US,en"), which task 77's test page flags.
  if (!airside::persona::Off("workerlangs")) {
    out_prefs->accept_languages = GetAcceptLangs(browser_context);
  }
}
#endif

void BrowserClient::LocalizeAudioDeviceInfos(
    content::BrowserContext* browser_context,
    blink::WebMediaDeviceInfoArray& infos) {
  airframe::LocalizeAudioDeviceInfos(
      Profile::FromBrowserContext(browser_context)->install().Locale(), infos);
}

void BrowserClient::AppendExtraCommandLineSwitches(
    base::CommandLine* command_line,
    int child_process_id) {
  // Every process logs where the browser does: the host's home and log file
  // (airframe_config_t), when it gave them.
  const HostConfig& config = GetHostConfig();
  if (!config.home.empty()) {
    command_line->AppendSwitchPath(switches::kHome, config.home);
  }
  if (!config.log_file.empty()) {
    command_line->AppendSwitchPath(switches::kLogFile, config.log_file);
  }
#if BUILDFLAG(AIRSIDE_PERSONA)
  // The persona's WebGL lists KHR_parallel_shader_compile, as ANGLE on
  // Direct3D 11 and on Metal do: ANGLE's Vulkan backend has it too, off
  // unless asked (airside/persona/webgl.h).
  if (command_line->GetSwitchValueASCII(::switches::kProcessType) ==
      ::switches::kGpuProcess) {
    command_line->AppendSwitchASCII("enable-angle-features",
                                    "enableParallelCompileAndLink");
  }
#endif
  if (command_line->GetSwitchValueASCII(::switches::kProcessType) !=
      ::switches::kRendererProcess) {
    return;
  }
  content::RenderProcessHost* host =
      content::RenderProcessHost::FromID(child_process_id);
  if (!host) {
    return;
  }
  // A renderer only ever serves one profile: it runs as that profile's
  // install (install.h). Chrome's UI language is ICU's default locale there.
  const Install& install =
      Profile::FromBrowserContext(host->GetBrowserContext())->install();
  command_line->AppendSwitchASCII(::switches::kLang, install.Locale());
  if (!install.region.empty()) {
    command_line->AppendSwitchASCII(switches::kMacRegion, install.region);
  }
  // A stock Mac's fonts: none the person installed (patch 0006).
  command_line->AppendSwitch(blink::switches::kSystemFontsOnly);
  // Debug: the page's draw commands as .skp (tab.capture_skp).
  if (SkpCaptureEnabled()) {
    command_line->AppendSwitch(switches::kSkpCapture);
  }
  if (install.cores) {
    command_line->AppendSwitchASCII(switches::kMachineCores,
                                    base::NumberToString(install.cores));
  }
  if (install.memory_gb) {
    command_line->AppendSwitchASCII(
        switches::kMachineMemoryMb,
        base::NumberToString(int64_t{install.memory_gb} * 1024));
  }
}

bool BrowserClient::OverrideRendererHostReceiver(
    content::RenderProcessHost* render_process_host,
    mojo::GenericPendingReceiver& receiver) {
  if (receiver.interface_name() ==
      device::mojom::TimeZoneMonitor::Name_) {
    auto typed = receiver.As<device::mojom::TimeZoneMonitor>();
    Profile* profile =
        Profile::FromBrowserContext(render_process_host->GetBrowserContext());
    if (profile->install().timezone.empty()) {
      receiver = mojo::GenericPendingReceiver(std::move(typed));
      return false;
    }
    return profile->BindTimeZoneMonitor(std::move(typed));
  }
  return false;
}

// The SSL config Chrome starts every network context with (//chrome's
// SSLConfigServiceManager): Encrypted Client Hello on, and the TLS Trust
// Anchor IDs of the compiled-in Chrome Root Store, so the ClientHello carries
// the trust_anchors extension (0xca34) like Chrome's.
network::mojom::SSLConfigPtr BrowserClient::ChromeSSLConfig() {
  auto config = network::mojom::SSLConfig::New();
  config->ech_enabled = true;
#if BUILDFLAG(CHROME_ROOT_STORE_SUPPORTED)
  if (base::FeatureList::IsEnabled(net::features::kTLSTrustAnchorIDs)) {
    std::vector<std::vector<uint8_t>> ids;
    if (base::FeatureList::IsEnabled(net::features::kNonMtcTrustAnchorIDs)) {
      base::Extend(ids, net::TrustStoreChrome::GetTrustAnchorIDsFromCompiledInRootStore());
    }
    if (base::FeatureList::IsEnabled(net::features::kVerifyMTCs)) {
      base::Extend(ids, net::TrustStoreChrome::GetTrustedMtcCaIDsFromCompiledInRootStore());
    }
    config->trust_anchor_ids =
        net::x509_util::EncodeTlsRequestedTrustAnchorIDList(std::move(ids));
  }
#endif
  return config;
}

namespace {

// chrome_content_browser_client.cc GetPreferredColorScheme(), for a regular
// profile: pages follow the browser's color mode, which with the default
// ("system") theme is the Mac's: the install's appearance. The root
// scrollbar follows the toolbar, dark exactly when the browser is.
blink::mojom::PreferredColorScheme ChromeColorScheme(
    const content::WebContents& web_contents) {
  return Profile::FromBrowserContext(
             const_cast<content::WebContents&>(web_contents)
                 .GetBrowserContext())
                 ->install()
                 .dark()
             ? blink::mojom::PreferredColorScheme::kDark
             : blink::mojom::PreferredColorScheme::kLight;
}

bool ApplyChromeColorScheme(const content::WebContents& web_contents,
                            blink::web_pref::WebPreferences* prefs) {
  const auto scheme = ChromeColorScheme(web_contents);
  const bool changed = prefs->preferred_color_scheme != scheme ||
                       prefs->preferred_root_scrollbar_color_scheme != scheme;
  prefs->preferred_color_scheme = scheme;
  prefs->preferred_root_scrollbar_color_scheme = scheme;
  return changed;
}

// prefs_tab_helper.cc's GetScriptOfBrowserLocale: the primary script of a
// Chrome UI locale.
UScriptCode ScriptOfLocale(const std::string& locale) {
  if (locale == "zh-CN") {
    return USCRIPT_SIMPLIFIED_HAN;
  }
  if (locale == "zh-TW") {
    return USCRIPT_TRADITIONAL_HAN;
  }
  if (locale == "ko") {
    return USCRIPT_HANGUL;
  }
  if (locale == "ja") {
    return USCRIPT_JAPANESE;
  }
  UScriptCode code = USCRIPT_INVALID_CODE;
  UErrorCode err = U_ZERO_ERROR;
  uscript_getCode(locale.c_str(), &code, 1, &err);
  return U_FAILURE(err) ? USCRIPT_INVALID_CODE : code;
}

// prefs_tab_helper.cc: Chrome's default fonts for its UI locale, from its
// locale_settings resource and that locale's translation (generated into
// font_defaults.h at build time). Chrome registers no per-script default
// for the locale's own script, so such text uses the common script's fonts.
void ApplyChromeFonts(blink::web_pref::WebPreferences* prefs,
                      const std::string& locale) {
  const UScriptCode locale_script = ScriptOfLocale(locale);
  for (const FontDefault& font : kChromeFontDefaults) {
    std::string value = font.value;
    for (const LocaleFontDefault& translated : kChromeLocaleFontDefaults) {
      if (locale == translated.locale &&
          std::string_view(font.family) == translated.font.family &&
          std::string_view(font.script) == translated.font.script) {
        value = translated.font.value;
      }
    }
    const std::string_view kind = font.family;
    blink::web_pref::ScriptFontFamilyMap* map =
        kind == "standard"     ? &prefs->standard_font_family_map
        : kind == "fixed"      ? &prefs->fixed_font_family_map
        : kind == "serif"      ? &prefs->serif_font_family_map
        : kind == "sans_serif" ? &prefs->sans_serif_font_family_map
        : kind == "cursive"    ? &prefs->cursive_font_family_map
        : kind == "fantasy"    ? &prefs->fantasy_font_family_map
                               : &prefs->math_font_family_map;
    if (u_getPropertyValueEnum(UCHAR_SCRIPT, font.script) == locale_script) {
      map->erase(font.script);
      continue;
    }
    if (value.starts_with(',')) {
      value = gfx::FontList::FirstAvailableOrFirst(value);
    }
    (*map)[font.script] = base::UTF8ToUTF16(value);
  }
  prefs->minimum_logical_font_size = kChromeMinimumLogicalFontSize;
  for (const LocaleFontSize& size : kChromeLocaleMinimumLogicalFontSize) {
    if (locale == size.locale) {
      prefs->minimum_logical_font_size = size.size;
    }
  }
}

}  // namespace

void BrowserClient::OverrideWebPreferences(content::WebContents* web_contents,
                                           content::SiteInstance& main_frame_site,
                                           blink::web_pref::WebPreferences* prefs) {
  ApplyChromeFonts(prefs, Profile::FromBrowserContext(
                              web_contents->GetBrowserContext())
                              ->install()
                              .Locale());
  ApplyChromeColorScheme(*web_contents, prefs);
  const Install& install =
      Profile::FromBrowserContext(web_contents->GetBrowserContext())->install();
  // intl.charset_default for the install's locale (IDS_DEFAULT_ENCODING).
  prefs->default_encoding = install.DefaultEncoding();
  // A stock Mac's accessibility settings, not this Mac's: content reads them
  // from macOS (prefers-reduced-motion, -transparency, -contrast, inverted
  // colors, smooth scrolling); parity/install-inputs.txt.
  prefs->prefers_reduced_motion = false;
  prefs->prefers_reduced_transparency = false;
  prefs->inverted_colors = false;
  prefs->enable_scroll_animator = true;
  prefs->preferred_contrast = blink::mojom::PreferredContrast::kNoPreference;
#if BUILDFLAG(AIRSIDE_PERSONA)
  // The persona has a mouse or trackpad (a server has no input device, so
  // content finds none): pointer: fine, hover: hover, as a desktop or laptop.
  if (airside::persona::Off("pointer")) {
    return;
  }
  prefs->available_pointer_types = ui::POINTER_TYPE_FINE;
  prefs->primary_pointer_type = blink::mojom::PointerType::kPointerFineType;
  prefs->available_hover_types = ui::HOVER_TYPE_HOVER;
  prefs->primary_hover_type = blink::mojom::HoverType::kHoverHoverType;
#endif
}

bool BrowserClient::OverrideWebPreferencesAfterNavigation(
    content::WebContents* web_contents,
    content::SiteInstance& main_frame_site,
    blink::web_pref::WebPreferences* prefs) {
  return ApplyChromeColorScheme(*web_contents, prefs);
}

bool BrowserClient::WebPreferencesNeedUpdateForColorRelatedStateChanges(
    content::WebContents& web_contents,
    const content::SiteInstance& main_frame_site) const {
  const auto& prefs = web_contents.GetOrCreateWebPreferences();
  const auto scheme = ChromeColorScheme(web_contents);
  return prefs.preferred_color_scheme != scheme ||
         prefs.preferred_root_scrollbar_color_scheme != scheme;
}

content::BluetoothDelegate* BrowserClient::GetBluetoothDelegate() {
  if (!bluetooth_delegate_) {
    bluetooth_delegate_ = std::make_unique<BluetoothDelegate>();
  }
  return bluetooth_delegate_.get();
}

#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
// As chrome/browser/chrome_content_browser_client.cc. Without it the device
// service gets none, and the platform location provider CHECKs on the first
// position request.
device::GeolocationSystemPermissionManager*
BrowserClient::GetGeolocationSystemPermissionManager() {
  return device::GeolocationSystemPermissionManager::GetInstance();
}
#endif

content::WebAuthenticationDelegate* BrowserClient::GetWebAuthenticationDelegate() {
  static base::NoDestructor<WebAuthnDelegate> delegate;
  return delegate.get();
}

content::ControllerPresentationServiceDelegate*
BrowserClient::GetControllerPresentationServiceDelegate(
    content::WebContents* web_contents) {
  return mocks::PresentationDelegateFor(web_contents);
}

void BrowserClient::BindAIManager(
    content::BrowserContext* browser_context,
    base::SupportsUserData* context_user_data,
    content::RenderFrameHost* rfh,
    mojo::PendingReceiver<blink::mojom::AIManager> receiver) {
  mocks::BindAIManager(rfh, std::move(receiver));
}

void BrowserClient::BindTranslationManager(
    content::RenderProcessHost* process_host,
    content::BrowserContext* browser_context,
    base::SupportsUserData* context_user_data,
    const url::Origin& origin,
    mojo::PendingReceiver<blink::mojom::TranslationManager> receiver) {
  mocks::BindTranslationManager(std::move(receiver));
}

void BrowserClient::BindLanguageDetectionDriver(
    content::BrowserContext* browser_context,
    base::SupportsUserData* context_user_data,
    mojo::PendingReceiver<language_detection::mojom::ContentLanguageDetectionDriver>
        receiver) {
  mocks::BindLanguageDetectionDriver(std::move(receiver));
}

std::unique_ptr<content::AuthenticatorRequestClientDelegate>
BrowserClient::GetWebAuthenticationRequestDelegate(
    content::RenderFrameHost* render_frame_host) {
  if (mocks::UsePlatformAuthenticatorMock()) {
    return mocks::CreatePasskeyRequestDelegate(render_frame_host);
  }
  return content::ContentBrowserClient::GetWebAuthenticationRequestDelegate(
      render_frame_host);
}

// As chrome_browser_interface_binders.cc on macOS.
void BrowserClient::RegisterBrowserInterfaceBindersForFrame(
    content::RenderFrameHost* render_frame_host,
    mojo::BinderMapWithContext<content::RenderFrameHost*>* map) {
#if BUILDFLAG(IS_MAC)
  // Web Share is on in Chrome on the Mac, Windows, ChromeOS, Android; not
  // Linux (runtime_enabled_features.json5 WebShare).
  map->Add<blink::mojom::ShareService>(&WebShare::Create);
#endif
  map->Add<blink::mojom::BadgeService>(&Badging::BindFrame);
  // chrome_browser_interface_binders.cc BindOnDeviceSpeechRecognitionHandler.
  map->Add<media::mojom::OnDeviceSpeechRecognition>(base::BindRepeating(
      [](content::RenderFrameHost*,
         mojo::PendingReceiver<media::mojom::OnDeviceSpeechRecognition> receiver) {
        mocks::BindOnDeviceSpeechRecognition(std::move(receiver));
      }));
}

std::unique_ptr<content::LoginDelegate> BrowserClient::CreateLoginDelegate(
    const net::AuthChallengeInfo& auth_info,
    content::WebContents* web_contents,
    content::BrowserContext* browser_context,
    const content::GlobalRequestID& request_id,
    bool is_request_for_primary_main_frame_navigation,
    bool is_request_for_navigation,
    const GURL& url,
    scoped_refptr<net::HttpResponseHeaders> response_headers,
    bool first_auth_attempt,
    bool do_not_prompt_for_login,
    content::GuestPageHolder* guest_page_holder,
    content::LoginDelegate::LoginAuthRequiredCallback auth_required_callback) {
  return airframe::CreateLoginDelegate(
      auth_info, web_contents, request_id,
      is_request_for_primary_main_frame_navigation, url,
      std::move(response_headers), do_not_prompt_for_login,
      std::move(auth_required_callback));
}

// Chrome's list: chrome_content_browser_client_navigation_throttles.cc.
void BrowserClient::CreateThrottlesForNavigation(
    content::NavigationThrottleRegistry& registry) {
  AddLoginNavigationThrottle(registry);
}

// ChromeContentBrowserClient::CanCreateWindow, for a regular tab.
bool BrowserClient::CanCreateWindow(
    content::RenderFrameHost* opener,
    const GURL& opener_url,
    const GURL& opener_top_level_frame_url,
    const url::Origin& source_origin,
    content::mojom::WindowContainerType container_type,
    const GURL& target_url,
    const content::Referrer& referrer,
    const std::string& frame_name,
    WindowOpenDisposition disposition,
    const blink::mojom::WindowFeatures& features,
    bool user_gesture,
    bool opener_suppressed,
    bool* no_javascript_access) {
  *no_javascript_access = false;
  // Background windows are for extensions.
  if (container_type == content::mojom::WindowContainerType::BACKGROUND) {
    return false;
  }
  return airframe::CanCreateWindow(opener, opener_top_level_frame_url,
                                 source_origin, target_url, referrer, frame_name,
                                 disposition, features, user_gesture,
                                 opener_suppressed);
}

// ChromeContentBrowserClient::HandleExternalProtocol.
bool BrowserClient::HandleExternalProtocol(
    const GURL& url,
    base::RepeatingCallback<content::WebContents*()> web_contents_getter,
    content::FrameTreeNodeId frame_tree_node_id,
    content::NavigationUIData* navigation_data,
    bool is_primary_main_frame,
    bool is_in_fenced_frame_tree,
    network::mojom::WebSandboxFlags sandbox_flags,
    ui::PageTransition page_transition,
    bool has_user_gesture,
    const std::optional<url::Origin>& initiating_origin,
    content::RenderFrameHost* initiator_document,
    const net::IsolationInfo& isolation_info,
    mojo::PendingRemote<network::mojom::URLLoaderFactory>* out_factory) {
  LaunchExternalProtocol(
      url, std::move(web_contents_getter), page_transition, is_primary_main_frame,
      sandbox_flags, has_user_gesture, initiating_origin,
      initiator_document ? initiator_document->GetWeakDocumentPtr()
                         : content::WeakDocumentPtr());
  return true;
}

// As ChromeContentBrowserClient::RegisterBrowserInterfaceBindersForServiceWorker.
void BrowserClient::RegisterBrowserInterfaceBindersForServiceWorker(
    content::BrowserContext* browser_context,
    const content::ServiceWorkerVersionBaseInfo& service_worker_version_info,
    mojo::BinderMapWithContext<const content::ServiceWorkerVersionBaseInfo&>* map) {
  map->Add<blink::mojom::BadgeService>(&Badging::BindServiceWorker);
}

void BrowserClient::ConfigureNetworkContextParams(
    content::BrowserContext* context,
    bool in_memory,
    const base::FilePath& relative_partition_path,
    network::mojom::NetworkContextParams* network_context_params,
    cert_verifier::mojom::CertVerifierCreationParams*
        cert_verifier_creation_params) {
  network_context_params->user_agent = GetUserAgent();
  // "en-US,en;q=0.9", generated the way Chrome generates it.
  network_context_params->accept_language =
      net::HttpUtil::GenerateAcceptLanguageHeader(
          Profile::FromBrowserContext(context)->install().AcceptLanguages());
  network_context_params->enable_zstd = true;
  // On disk as Chrome keeps it (ProfileNetworkContextService): cookies
  // (encrypted at rest), server properties, HSTS, the HTTP cache under
  // ~/Library/Caches. Profiles are never in memory.
  if (!in_memory) {
    Profile* profile = Profile::FromBrowserContext(context);
    const base::FilePath path = context->GetPath();
    auto& files = network_context_params->file_paths =
        network::mojom::NetworkContextFilePaths::New();
    files->http_cache_directory = profile->CacheDir().Append(FILE_PATH_LITERAL("Cache"));
    files->data_directory = path.Append(FILE_PATH_LITERAL("Network"));
    files->unsandboxed_data_path = path;
    files->http_server_properties_file_name =
        base::FilePath(FILE_PATH_LITERAL("Network Persistent State"));
    files->cookie_database_name = base::FilePath(FILE_PATH_LITERAL("Cookies"));
    files->trust_token_database_name = base::FilePath(FILE_PATH_LITERAL("Trust Tokens"));
    files->reporting_and_nel_store_database_name =
        base::FilePath(FILE_PATH_LITERAL("Reporting and NEL"));
    files->transport_security_persister_file_name =
        base::FilePath(FILE_PATH_LITERAL("TransportSecurity"));
    files->sct_auditing_pending_reports_file_name =
        base::FilePath(FILE_PATH_LITERAL("SCT Auditing Pending Reports"));
    files->device_bound_sessions_database_name =
        base::FilePath(FILE_PATH_LITERAL("Device Bound Sessions"));
    network_context_params->cookie_encryption_provider =
        NewCookieEncryptionProvider(GetHomeDir());
    // As Chrome's "On startup: Continue where you left off": the host
    // restores a saved profile's tabs (airframe_tab_history), so their
    // session cookies stay too. A temporary profile is erased anyway.
    const bool restores = !profile->temporary();
    network_context_params->restore_old_session_cookies = restores;
    network_context_params->persist_session_cookies = restores;
  }
  network_context_params->initial_ssl_config = ChromeSSLConfig();
  Profile::FromBrowserContext(context)->ConfigureProxy(network_context_params);
}

std::vector<base::FilePath> BrowserClient::GetNetworkContextsParentDirectory() {
  // As Chrome's: the user data dir and the caches beside it (Library/Caches),
  // which the network service's sandbox lets it write; without the second
  // no profile had an HTTP cache ("Unable to create cache").
  const base::FilePath home = GetHomeDir();
  const base::FilePath caches = Profile::CacheDirFor(home);
  if (caches == home || home.IsParent(caches)) {
    return {home};
  }
  return {home, caches};
}

void BrowserClient::WillCreateURLLoaderFactory(
    content::BrowserContext* browser_context,
    content::RenderFrameHost* frame,
    int render_process_id,
    URLLoaderFactoryType type,
    const url::Origin& request_initiator,
    const net::IsolationInfo& isolation_info,
    std::optional<int64_t> navigation_id,
    ukm::SourceIdObj ukm_source_id,
    network::URLLoaderFactoryBuilder& factory_builder,
    mojo::PendingRemote<network::mojom::TrustedURLLoaderHeaderClient>*
        header_client,
    bool* bypass_redirect_checks,
    bool* disable_secure_dns,
    network::mojom::URLLoaderFactoryOverridePtr* factory_override,
    scoped_refptr<base::SequencedTaskRunner> navigation_response_task_runner,
    bool is_for_network_service) {
  ProxyFactory::MaybeProxy(browser_context, frame, render_process_id, type,
                           request_initiator, factory_builder, header_client,
                           is_for_network_service);
}

bool BrowserClient::WillInterceptWebSocket(content::RenderFrameHost* frame) {
  return WillProxyWebSocket(frame);
}

void BrowserClient::CreateWebSocket(
    content::RenderFrameHost* frame,
    WebSocketFactory factory,
    const GURL& url,
    const net::SiteForCookies& site_for_cookies,
    const std::optional<std::string>& user_agent,
    mojo::PendingRemote<network::mojom::WebSocketHandshakeClient>
        handshake_client,
    WebSocketOptions options) {
  ProxyWebSocket(frame, std::move(factory), url, user_agent,
                 std::move(handshake_client));
}

}  // namespace airframe
