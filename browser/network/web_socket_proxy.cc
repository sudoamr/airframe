// A tab's WebSockets (proxy.h): logged with their messages, and held,
// blocked or failed by the tab's rules and breakpoints. The socket and its
// data pipes pass through here; the page sees the same socket.

#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/functional/bind.h"
#include "base/strings/string_util.h"
#include "base/strings/string_view_util.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/base/net_errors.h"
#include "net/http/http_request_headers.h"
#include "services/network/public/mojom/websocket.mojom.h"
#include "airside/browser/network/body_pump.h"
#include "airside/browser/network/edits.h"
#include "airside/browser/network/proxy.h"
#include "airside/browser/network/tab_network.h"
#include "airside/browser/tab.h"

namespace airframe {

namespace {

// What a message shows of itself in the log.
constexpr size_t kMaxLoggedMessage = 64 * 1024;

using MessageType = network::mojom::WebSocketMessageType;

// The bytes of one direction, cut into messages as the socket's calls say
// how long each frame is (the bytes and the calls come apart).
class Messages {
 public:
  using Logged = base::RepeatingCallback<
      void(bool text, std::string data, size_t size, bool truncated)>;

  explicit Messages(Logged logged) : logged_(std::move(logged)) {}

  void Frame(bool fin, MessageType type, uint64_t length) {
    frames_.push_back({fin, type, length});
    Attribute();
  }

  void Bytes(base::span<const uint8_t> bytes) {
    unclaimed_.append(base::as_string_view(bytes));
    Attribute();
  }

 private:
  struct Frame_ {
    bool fin;
    MessageType type;
    uint64_t remaining;
  };

  void Attribute() {
    while (!frames_.empty()) {
      Frame_& frame = frames_.front();
      if (frame.type != MessageType::CONTINUATION) {
        text_ = frame.type == MessageType::TEXT;
      }
      const size_t take = static_cast<size_t>(
          std::min<uint64_t>(frame.remaining, unclaimed_.size()));
      const size_t room = kMaxLoggedMessage - std::min(kMaxLoggedMessage,
                                                       message_.size());
      message_.append(unclaimed_, 0, std::min(take, room));
      size_ += take;
      unclaimed_.erase(0, take);
      frame.remaining -= take;
      if (frame.remaining > 0) {
        return;  // more bytes to come
      }
      const bool fin = frame.fin;
      frames_.pop_front();
      if (fin) {
        logged_.Run(text_, std::move(message_), size_, size_ > kMaxLoggedMessage);
        message_.clear();
        size_ = 0;
      }
    }
  }

  Logged logged_;
  std::deque<Frame_> frames_;
  std::string unclaimed_;
  std::string message_;
  size_t size_ = 0;
  bool text_ = true;
};

base::DictValue HeadersJson(
    const std::vector<network::mojom::HttpHeaderPtr>& headers) {
  base::DictValue dict;
  for (const auto& header : headers) {
    std::string value = header->value;
    if (const std::string* earlier = dict.FindString(header->name)) {
      value = *earlier + "\n" + value;
    }
    dict.Set(header->name, value);
  }
  return dict;
}

class WebSocketProxy : public network::mojom::WebSocketHandshakeClient,
                       public network::mojom::WebSocket,
                       public network::mojom::WebSocketClient,
                       public HeldRequest,
                       public RouteUser {
 public:
  WebSocketProxy(content::BrowserContext* context,
                 base::WeakPtr<TabNetwork> tab,
                 bool main_frame,
                 content::ContentBrowserClient::WebSocketFactory factory,
                 const GURL& url,
                 std::vector<network::mojom::HttpHeaderPtr> headers,
                 mojo::PendingRemote<network::mojom::WebSocketHandshakeClient>
                     handshake_client)
      : RouteUser(context),
        tab_(std::move(tab)),
        main_frame_(main_frame),
        factory_(std::move(factory)),
        url_(url),
        headers_(std::move(headers)),
        page_handshake_(std::move(handshake_client)),
        received_(base::BindRepeating(&WebSocketProxy::OnMessage,
                                      base::Unretained(this), "received")),
        sent_(base::BindRepeating(&WebSocketProxy::OnMessage,
                                  base::Unretained(this), "sent")) {
    // The page lets go of the handshake once the socket is open.
    page_handshake_.set_disconnect_handler(base::BindOnce(
        &WebSocketProxy::OnHandshakeGone, base::Unretained(this)));
  }
  WebSocketProxy(const WebSocketProxy&) = delete;
  WebSocketProxy& operator=(const WebSocketProxy&) = delete;
  ~WebSocketProxy() override {
    if (tab_ && held_) {
      tab_->Unhold(id_);
    }
  }

  void Start() {
    start_ = base::TimeTicks::Now();
    id_ = TabNetwork::NewId("r_");
    plan_ = tab_->PlanFor(url_, "GET", "websocket");
    base::DictValue request = RequestJson();
    request.Set("time", base::Time::Now().InSecondsFSinceUnixEpoch());
    if (!plan_.rules.empty()) {
      base::ListValue rules;
      for (const std::string& rule : plan_.rules) {
        rules.Append(rule);
      }
      request.Set("rules", std::move(rules));
    }
    Emit(base::DictValue()
             .Set("type", "network.request")
             .Set("request", std::move(request)));
    if (std::optional<base::TimeDelta> timeout =
            tab_->BreakpointFor(url_, "GET", "websocket", /*response=*/false)) {
      held_ = true;
      tab_->Hold(id_, this, *timeout);
      return;
    }
    Proceed(Edits());
  }

  // HeldRequest:
  base::DictValue PausedJson() const override {
    return base::DictValue()
        .Set("id", id_)
        .Set("stage", "request")
        .Set("request", RequestJson());
  }

  void Resume(Edits edits, const std::string& by) override {
    held_ = false;
    Proceed(std::move(edits));
  }

  // network::mojom::WebSocketHandshakeClient:
  void OnOpeningHandshakeStarted(
      network::mojom::WebSocketHandshakeRequestPtr request) override {
    Emit(base::DictValue()
             .Set("type", "network.sent")
             .Set("id", id_)
             .Set("headers", HeadersJson(request->headers)));
    page_handshake_->OnOpeningHandshakeStarted(std::move(request));
  }

  void OnFailure(const std::string& message,
                 int32_t net_error,
                 int32_t response_code) override {
    Failed(net_error, message);
    page_handshake_->OnFailure(message, net_error, response_code);
  }

  void OnConnectionEstablished(
      mojo::PendingRemote<network::mojom::WebSocket> socket,
      mojo::PendingReceiver<network::mojom::WebSocketClient> client_receiver,
      network::mojom::WebSocketHandshakeResponsePtr response,
      mojo::ScopedDataPipeConsumerHandle readable,
      mojo::ScopedDataPipeProducerHandle writable) override {
    Emit(base::DictValue()
             .Set("type", "network.response")
             .Set("id", id_)
             .Set("status", response->status_code)
             .Set("status_text", response->status_text)
             .Set("headers", HeadersJson(response->headers))
             .Set("protocol", "websocket")
             .Set("remote", response->remote_endpoint.ToString()));
    network_socket_.Bind(std::move(socket));
    network_socket_.set_disconnect_handler(
        base::BindOnce(&WebSocketProxy::Close, base::Unretained(this)));
    network_client_.Bind(std::move(client_receiver));
    network_client_.set_disconnect_handler(
        base::BindOnce(&WebSocketProxy::Close, base::Unretained(this)));
    mojo::PendingRemote<network::mojom::WebSocket> page_socket;
    page_socket_.Bind(page_socket.InitWithNewPipeAndPassReceiver());
    page_socket_.set_disconnect_handler(
        base::BindOnce(&WebSocketProxy::Close, base::Unretained(this)));
    mojo::PendingReceiver<network::mojom::WebSocketClient> page_client =
        page_client_.BindNewPipeAndPassReceiver();
    page_client_.set_disconnect_handler(
        base::BindOnce(&WebSocketProxy::Close, base::Unretained(this)));

    // Received: the network's pipe into one the page reads.
    mojo::ScopedDataPipeProducerHandle to_page;
    mojo::ScopedDataPipeConsumerHandle page_reads;
    // Sent: one the page writes into the network's.
    mojo::ScopedDataPipeProducerHandle page_writes;
    mojo::ScopedDataPipeConsumerHandle from_page;
    if (mojo::CreateDataPipe(BodyPipeSize(), to_page, page_reads) !=
            MOJO_RESULT_OK ||
        mojo::CreateDataPipe(BodyPipeSize(), page_writes, from_page) !=
            MOJO_RESULT_OK) {
      page_handshake_->OnFailure("", net::ERR_INSUFFICIENT_RESOURCES, -1);
      Close();
      return;
    }
    in_pump_ = std::make_unique<BodyPump>(
        std::move(readable), std::move(to_page), std::string(),
        base::BindRepeating(&Messages::Bytes, base::Unretained(&received_)),
        base::DoNothing());
    out_pump_ = std::make_unique<BodyPump>(
        std::move(from_page), std::move(writable), std::string(),
        base::BindRepeating(&Messages::Bytes, base::Unretained(&sent_)),
        base::DoNothing());
    page_handshake_->OnConnectionEstablished(
        std::move(page_socket), std::move(page_client), std::move(response),
        std::move(page_reads), std::move(page_writes));
  }

  // network::mojom::WebSocket (from the page):
  void SendMessage(MessageType type, uint64_t data_length) override {
    sent_.Frame(/*fin=*/true, type, data_length);
    network_socket_->SendMessage(type, data_length);
  }
  void StartReceiving() override { network_socket_->StartReceiving(); }
  void StartClosingHandshake(uint16_t code, const std::string& reason) override {
    network_socket_->StartClosingHandshake(code, reason);
  }

  // network::mojom::WebSocketClient (from the network):
  void OnDataFrame(bool fin, MessageType type, uint64_t data_length) override {
    received_.Frame(fin, type, data_length);
    page_client_->OnDataFrame(fin, type, data_length);
  }
  void OnDropChannel(bool was_clean,
                     uint16_t code,
                     const std::string& reason) override {
    Emit(base::DictValue()
             .Set("type", "network.done")
             .Set("id", id_)
             .Set("ms", (base::TimeTicks::Now() - start_).InMillisecondsF())
             .Set("close_code", code)
             .Set("close_reason", reason));
    done_ = true;
    page_client_->OnDropChannel(was_clean, code, reason);
  }
  void OnClosingHandshake() override { page_client_->OnClosingHandshake(); }

 private:
  base::DictValue RequestJson() const {
    net::HttpRequestHeaders headers;
    for (const auto& header : headers_) {
      headers.SetHeader(header->name, header->value);
    }
    base::DictValue header_json;
    for (const auto& [name, value] : headers.GetHeaderVector()) {
      header_json.Set(name, value);
    }
    return base::DictValue()
        .Set("id", id_)
        .Set("url", url_.spec())
        .Set("method", "GET")
        .Set("type", "websocket")
        .Set("frame", main_frame_ ? "main" : "sub")
        .Set("headers", std::move(header_json));
  }

  void Emit(base::DictValue event) {
    if (tab_) {
      tab_->Emit(std::move(event));
    }
  }

  void Proceed(Edits extra) {
    plan_.Add(extra);
    int error = 0;
    if (plan_.request.fails()) {
      error = plan_.request.net_error();
    } else if (std::optional<ThrottlePreset> preset =
                   ThrottlePresetNamed(plan_.request.throttle);
               preset && preset->offline) {
      error = net::ERR_INTERNET_DISCONNECTED;
    }
    if (error) {
      // As Chrome fails a socket it can't open.
      Failed(error, std::string());
      page_handshake_->OnFailure(
          "Error in connection establishment: net::" +
              net::ErrorToShortString(error),
          error, -1);
      Close();
      return;
    }
    for (const auto& [name, value] : plan_.request.headers) {
      std::erase_if(headers_, [&](const network::mojom::HttpHeaderPtr& h) {
        return base::EqualsCaseInsensitiveASCII(h->name, name);
      });
      if (value) {
        headers_.push_back(network::mojom::HttpHeader::New(name, *value));
      }
    }
    std::vector<network::mojom::HttpHeaderPtr> headers;
    for (const auto& header : headers_) {
      headers.push_back(header.Clone());
    }
    std::move(factory_).Run(plan_.request.url.value_or(url_), std::move(headers),
                            handshake_.BindNewPipeAndPassRemote(),
                            mojo::NullRemote(), mojo::NullRemote());
    handshake_.set_disconnect_handler(base::BindOnce(
        &WebSocketProxy::OnHandshakeGone, base::Unretained(this)));
  }

  // RouteUser: open or opening, it fails as when the network goes away;
  // held, it isn't out yet, and goes over the new route.
  void DropRoute() override {
    if (closing_ || (!network_socket_.is_bound() && !handshake_.is_bound())) {
      return;
    }
    Failed(net::ERR_NETWORK_CHANGED, std::string());
    if (page_client_.is_bound()) {
      page_client_->OnDropChannel(/*was_clean=*/false, 1006, std::string());
    } else {
      page_handshake_->OnFailure(
          "Error in connection establishment: net::ERR_NETWORK_CHANGED",
          net::ERR_NETWORK_CHANGED, -1);
    }
    Close();
  }

  void OnHandshakeGone() {
    if (!network_socket_.is_bound()) {
      Close();  // it failed or went before it opened
    }
  }

  void OnMessage(const char* direction,
                 bool text,
                 std::string data,
                 size_t size,
                 bool truncated) {
    base::DictValue event;
    event.Set("type", "network.ws");
    event.Set("id", id_);
    event.Set("dir", direction);
    event.Set("opcode", text ? "text" : "binary");
    event.Set("size", static_cast<double>(size));
    if (text && base::IsStringUTF8(data)) {
      event.Set("data", std::move(data));
    } else {
      event.Set("data_base64", base::Base64Encode(data));
    }
    if (truncated) {
      event.Set("truncated", true);
    }
    event.Set("time", base::Time::Now().InSecondsFSinceUnixEpoch());
    Emit(std::move(event));
  }

  void Failed(int error, const std::string& message) {
    if (done_) {
      return;
    }
    done_ = true;
    base::DictValue event;
    event.Set("type", "network.failed");
    event.Set("id", id_);
    event.Set("ms", (base::TimeTicks::Now() - start_).InMillisecondsF());
    event.Set("error", net::ErrorToShortString(error));
    if (!message.empty()) {
      event.Set("message", message);
    }
    if (plan_.request.block) {
      event.Set("blocked", true);
    }
    Emit(std::move(event));
  }

  void Close() {
    if (closing_) {
      return;
    }
    closing_ = true;
    if (!done_ && start_ != base::TimeTicks()) {
      done_ = true;
      Emit(base::DictValue()
               .Set("type", "network.done")
               .Set("id", id_)
               .Set("ms", (base::TimeTicks::Now() - start_).InMillisecondsF()));
    }
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(FROM_HERE, this);
  }

  base::WeakPtr<TabNetwork> tab_;
  const bool main_frame_;
  content::ContentBrowserClient::WebSocketFactory factory_;
  GURL url_;
  std::vector<network::mojom::HttpHeaderPtr> headers_;
  std::string id_;
  NetworkPlan plan_;
  base::TimeTicks start_;
  bool held_ = false;
  bool done_ = false;
  bool closing_ = false;
  mojo::Remote<network::mojom::WebSocketHandshakeClient> page_handshake_;
  mojo::Receiver<network::mojom::WebSocketHandshakeClient> handshake_{this};
  mojo::Remote<network::mojom::WebSocket> network_socket_;
  mojo::Receiver<network::mojom::WebSocket> page_socket_{this};
  mojo::Receiver<network::mojom::WebSocketClient> network_client_{this};
  mojo::Remote<network::mojom::WebSocketClient> page_client_;
  Messages received_;
  Messages sent_;
  std::unique_ptr<BodyPump> in_pump_;
  std::unique_ptr<BodyPump> out_pump_;
};

}  // namespace

bool WillProxyWebSocket(content::RenderFrameHost* frame) {
  return frame && Tab::FromWebContents(
                      content::WebContents::FromRenderFrameHost(frame));
}

void ProxyWebSocket(
    content::RenderFrameHost* frame,
    content::ContentBrowserClient::WebSocketFactory factory,
    const GURL& url,
    const std::optional<std::string>& user_agent,
    mojo::PendingRemote<network::mojom::WebSocketHandshakeClient>
        handshake_client) {
  // The headers content adds when no one intercepts (websocket_connector_impl.cc).
  std::vector<network::mojom::HttpHeaderPtr> headers;
  if (user_agent) {
    headers.push_back(network::mojom::HttpHeader::New(
        net::HttpRequestHeaders::kUserAgent, *user_agent));
  }
  Tab* tab = frame ? Tab::FromWebContents(
                         content::WebContents::FromRenderFrameHost(frame))
                   : nullptr;
  if (!tab || !tab->network()) {
    std::move(factory).Run(url, std::move(headers), std::move(handshake_client),
                           mojo::NullRemote(), mojo::NullRemote());
    return;
  }
  // Owns itself: goes when the socket closes.
  auto* proxy = new WebSocketProxy(
      frame->GetBrowserContext(), tab->network()->GetWeakPtr(),
      !frame->GetParentOrOuterDocument(),
      std::move(factory), url, std::move(headers), std::move(handshake_client));
  proxy->Start();
}

}  // namespace airframe
