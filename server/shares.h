#ifndef AIRSIDE_SERVER_SHARES_H_
#define AIRSIDE_SERVER_SHARES_H_

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/threading/sequence_bound.h"
#include "base/threading/thread.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "airside/server/request_handler.h"
#include "airside/server/relay_link.h"

namespace airside::server {

class Acme;
class Clients;
class Server;
class ShareStream;
class Tabs;

// Share links (docs/sharing.md, docs/api.md "Share links"): one-time links
// that open one tab, live, in any browser (a phone), through the person's
// own relay. Here:
//
// * Sharing's settings (sharing.status, sharing.configure): the relay's
//   address and token, the hostname, and the relay link (relay_link.h)
//   kept open while it's on.
// * The hostname's certificate from Let's Encrypt (acme.h), answered
//   through the relay's port 80, kept in <home>/sharing and renewed.
// * The links (share.create, share.list, share.revoke; tab.show with
//   `link`), what a browser may open with one (OpenShare), and its view of
//   the tab (OpenStream: the viewer's messages, filtered).
//
// A link opens one tab and nothing else; the first browser to open it is
// the only one that can (a cookie), unless `uses` lets another take it
// over. It ends on Done, the show's Done or dismissal, share.revoke, its
// expiry, the tab closing, or the server stopping.
class Shares {
 public:
  using EmitCallback = base::RepeatingCallback<void(base::DictValue event)>;

  Shares(const base::FilePath& home,
         Tabs* tabs,
         Clients* clients,
         EmitCallback emit);
  Shares(const Shares&) = delete;
  Shares& operator=(const Shares&) = delete;
  ~Shares();

  // The share listener (server.h); sharing starts once it's there.
  void SetServer(Server* server);
  // Ends every link and the relay link, before the server goes.
  void Shutdown();

  // share.*, sharing.*.
  static bool Handles(const std::string& method);
  void Call(const std::string& method,
            const base::DictValue& params,
            ResultCallback callback);
  // tab.show with `link` (true or {ttl, uses}): the show, and a link to it
  // in its `link`.
  void ShowWithLink(const base::DictValue& params, ResultCallback callback);
  // Every event the server sends (a tab closed, a show ended).
  void OnEvent(const base::DictValue& event);
  // sharing.status: for the hello state too.
  base::DictValue Status() const;

  // The share listener (RequestHandler).
  RequestHandler::ShareAccess Open(const std::string& token,
                                   const std::string& cookie,
                                   bool page,
                                   const std::string& peer);
  std::unique_ptr<Stream> OpenStream(const std::string& token,
                                     const std::string& cookie,
                                     const std::string& peer,
                                     RequestHandler::SendCallback send,
                                     base::OnceClosure ended);

  // From a link's stream (ShareStream).
  void OnStreamHello(const std::string& share_id);
  void OnStreamDone(const std::string& share_id);
  void OnStreamGone(const std::string& share_id, ShareStream* stream);
  base::WeakPtr<Shares> AsWeakPtrForStream();
  Tabs* tabs() const { return tabs_; }
  Clients* clients() const { return clients_; }

 private:
  struct Share;
  struct Settings {
    bool enabled = false;
    std::string relay;     // host[:port]
    std::string token;     // ar1.…
    std::string hostname;  // links' host
    bool staging = false;  // Let's Encrypt's staging CA (tests)
  };
  struct Certificate {
    std::string state = "none";  // none, requesting, valid, error
    std::string hostname;
    bool staging = false;
    base::Time expires;
    std::string error;
    std::string chain_pem;
    std::string key_pem;
  };

  Result Configure(const base::DictValue& params);
  Result Create(const base::DictValue& params, const std::string& show_id);
  Result Revoke(const base::DictValue& params);
  base::ListValue List() const;
  // Why links can't be made now, or "".
  std::string NotReady() const;
  base::DictValue ShareJson(const Share& share) const;
  // Ends it (`reason`: done, dismissed, revoked, expired, closed), and its
  // browser's view; hands the page back to the agent if the link took it.
  void End(const std::string& share_id, const std::string& reason);
  Share* FindByToken(const std::string& token);

  void Load();
  void Save();
  // Starts or stops the relay link and the certificate for the settings.
  void Apply();
  void OnLinkState(RelayLink::State state, std::string message);
  // A certificate if there's none for the hostname, or it ends within 30
  // days.
  void MaybeRenew(bool force);
  void OnCertificate(std::string hostname,
                     bool staging,
                     std::string error,
                     std::string chain_pem,
                     std::string key_pem,
                     std::string account_key_pem,
                     base::Time expires);
  void OnChallenge(std::string token, std::string key_authorization);
  void EmitStatus();
  std::string Hostname() const;

  const base::FilePath dir_;  // <home>/sharing
  const raw_ptr<Tabs> tabs_;
  const raw_ptr<Clients> clients_;
  const EmitCallback emit_;
  raw_ptr<Server> server_ = nullptr;
  scoped_refptr<base::SequencedTaskRunner> file_runner_;

  Settings settings_;
  Certificate certificate_;
  std::array<std::string, 2> account_key_;  // production, staging (PEM)
  std::unique_ptr<RelayLink> link_;
  std::string link_state_ = "off";
  std::string link_message_;
  double link_since_ = 0;
  base::Time next_try_;  // a failed certificate is tried again then
  base::RepeatingTimer renew_timer_;

  base::Thread acme_thread_;
  base::SequenceBound<Acme> acme_;

  std::map<std::string, std::unique_ptr<Share>> shares_;  // by id
  // Links that ended, by token: why, for a browser that opens one later.
  std::map<std::string, std::string> ended_;
  int next_id_ = 1;
  base::WeakPtrFactory<Shares> weak_factory_{this};
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_SHARES_H_
