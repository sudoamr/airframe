#ifndef AIRSIDE_BROWSER_BROWSER_CLIENT_H_
#define AIRSIDE_BROWSER_BROWSER_CLIENT_H_

#include <memory>
#include <string>
#include <vector>

#include "content/public/browser/content_browser_client.h"
#include "services/device/public/cpp/geolocation/buildflags.h"
#include "services/network/public/mojom/ssl_config.mojom-forward.h"

namespace airframe {
class BluetoothDelegate;
}

namespace airframe {

// The browser process's view of content. Identity (user agent, client hints,
// languages) goes through the same code Chrome uses.
class BrowserClient : public content::ContentBrowserClient {
 public:
  BrowserClient();
  BrowserClient(const BrowserClient&) = delete;
  BrowserClient& operator=(const BrowserClient&) = delete;
  ~BrowserClient() override;

  // Chrome's user-agent metadata: brands Chromium + Google Chrome + GREASE in
  // Chrome's order, full versions, platform, architecture.
  static blink::UserAgentMetadata UserAgentMetadata();

  // Chrome's default language list (TODO: follow the system, as Chrome does
  // on first run).
  static constexpr char kAcceptLanguages[] = "en-US,en";

  // content::ContentBrowserClient:
  std::unique_ptr<content::BrowserMainParts> CreateBrowserMainParts(
      bool is_integration_test) override;
  std::string GetProduct() override;
  std::string GetUserAgent() override;
  blink::UserAgentMetadata GetUserAgentMetadata() override;
  std::string GetAcceptLangs(content::BrowserContext* context) override;
  // Shared and service workers' navigator.languages: the page's.
  void UpdateRendererPreferencesForWorker(
      content::BrowserContext* browser_context,
      blink::RendererPreferences* out_prefs) override;
  // The default audio device's label in the install's language.
  void LocalizeAudioDeviceInfos(content::BrowserContext* browser_context,
                                blink::WebMediaDeviceInfoArray& infos) override;
  bool ShouldReuseAnyExistingProcessForNewMainFrameSiteInstance(
      content::BrowserContext* browser_context,
      const GURL& site_instance_original_url) override;
  bool CanBrowserContextUseSpareRenderProcessHost(
      content::BrowserContext* browser_context) override;
  void AppendExtraCommandLineSwitches(base::CommandLine* command_line,
                                      int child_process_id) override;
  bool OverrideRendererHostReceiver(
      content::RenderProcessHost* render_process_host,
      mojo::GenericPendingReceiver& receiver) override;
  static network::mojom::SSLConfigPtr ChromeSSLConfig();
  content::BluetoothDelegate* GetBluetoothDelegate() override;
#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
  // The device service's location provider asks macOS through it.
  device::GeolocationSystemPermissionManager*
  GetGeolocationSystemPermissionManager() override;
#endif
  content::WebAuthenticationDelegate* GetWebAuthenticationDelegate() override;
  // Presentation API: Chrome's delegate over mocks/media_router.
  content::ControllerPresentationServiceDelegate*
  GetControllerPresentationServiceDelegate(content::WebContents* web_contents) override;
  // Built-in AI: mocks/ai_models (no models downloaded yet).
  void BindAIManager(content::BrowserContext* browser_context,
                     base::SupportsUserData* context_user_data,
                     content::RenderFrameHost* rfh,
                     mojo::PendingReceiver<blink::mojom::AIManager> receiver) override;
  void BindTranslationManager(
      content::RenderProcessHost* process_host,
      content::BrowserContext* browser_context,
      base::SupportsUserData* context_user_data,
      const url::Origin& origin,
      mojo::PendingReceiver<blink::mojom::TranslationManager> receiver) override;
  void BindLanguageDetectionDriver(
      content::BrowserContext* browser_context,
      base::SupportsUserData* context_user_data,
      mojo::PendingReceiver<language_detection::mojom::ContentLanguageDetectionDriver>
          receiver) override;
  std::unique_ptr<content::AuthenticatorRequestClientDelegate>
  GetWebAuthenticationRequestDelegate(
      content::RenderFrameHost* render_frame_host) override;
  void RegisterBrowserInterfaceBindersForFrame(
      content::RenderFrameHost* render_frame_host,
      mojo::BinderMapWithContext<content::RenderFrameHost*>* map) override;
  // HTTP authentication and the navigation throttles Chrome adds, as far as
  // Airframe has them (http_auth.h).
  std::unique_ptr<content::LoginDelegate> CreateLoginDelegate(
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
      content::LoginDelegate::LoginAuthRequiredCallback auth_required_callback)
      override;
  void CreateThrottlesForNavigation(
      content::NavigationThrottleRegistry& registry) override;
  bool CanCreateWindow(content::RenderFrameHost* opener,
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
                       bool* no_javascript_access) override;
  bool HandleExternalProtocol(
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
      mojo::PendingRemote<network::mojom::URLLoaderFactory>* out_factory) override;
  void RegisterBrowserInterfaceBindersForServiceWorker(
      content::BrowserContext* browser_context,
      const content::ServiceWorkerVersionBaseInfo& service_worker_version_info,
      mojo::BinderMapWithContext<const content::ServiceWorkerVersionBaseInfo&>* map)
      override;
  // Web preferences as Chrome's client sets them: its default fonts, and the
  // color scheme of a regular profile with the default theme (follows macOS).
  void OverrideWebPreferences(content::WebContents* web_contents,
                              content::SiteInstance& main_frame_site,
                              blink::web_pref::WebPreferences* prefs) override;
  bool OverrideWebPreferencesAfterNavigation(
      content::WebContents* web_contents,
      content::SiteInstance& main_frame_site,
      blink::web_pref::WebPreferences* prefs) override;
  bool WebPreferencesNeedUpdateForColorRelatedStateChanges(
      content::WebContents& web_contents,
      const content::SiteInstance& main_frame_site) const override;
  void ConfigureNetworkContextParams(
      content::BrowserContext* context,
      bool in_memory,
      const base::FilePath& relative_partition_path,
      network::mojom::NetworkContextParams* network_context_params,
      cert_verifier::mojom::CertVerifierCreationParams*
          cert_verifier_creation_params) override;
  std::vector<base::FilePath> GetNetworkContextsParentDirectory() override;
  std::unique_ptr<content::WebContentsViewDelegate> GetWebContentsViewDelegate(
      content::WebContents* web_contents) override;
  // The clipboard (clipboard.h): each profile's copies are its own.
  void IsClipboardPasteAllowedByPolicy(
      const content::ClipboardEndpoint& source,
      const content::ClipboardEndpoint& destination,
      const ui::ClipboardMetadata& metadata,
      content::ClipboardPasteData clipboard_paste_data,
      IsClipboardPasteAllowedCallback callback) override;
  void IsClipboardCopyAllowedByPolicy(
      const content::ClipboardEndpoint& source,
      const ui::ClipboardMetadata& metadata,
      const content::ClipboardPasteData& data,
      IsClipboardCopyAllowedCallback callback) override;
  // Network debugging (network/proxy.h): a tab's requests and WebSockets
  // pass through it, as through webRequest's proxy.
  void WillCreateURLLoaderFactory(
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
      bool is_for_network_service) override;
  bool WillInterceptWebSocket(content::RenderFrameHost* frame) override;
  void CreateWebSocket(
      content::RenderFrameHost* frame,
      WebSocketFactory factory,
      const GURL& url,
      const net::SiteForCookies& site_for_cookies,
      const std::optional<std::string>& user_agent,
      mojo::PendingRemote<network::mojom::WebSocketHandshakeClient>
          handshake_client,
      WebSocketOptions options) override;
  bool ShouldForceDownloadResource(content::BrowserContext* browser_context,
                                   const GURL& url,
                                   const std::string& mime_type) override;

 private:
  std::unique_ptr<BluetoothDelegate> bluetooth_delegate_;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_BROWSER_CLIENT_H_
