#ifndef AIRSIDE_BROWSER_NETWORK_SHARED_WORKERS_H_
#define AIRSIDE_BROWSER_NETWORK_SHARED_WORKERS_H_

#include <map>
#include <set>
#include <vector>

#include "base/scoped_observation.h"
#include "content/public/browser/global_routing_id.h"
#include "content/public/browser/shared_worker_service.h"
#include "third_party/blink/public/common/tokens/tokens.h"
#include "url/origin.h"

namespace airframe {

// A profile's shared workers and the frames they serve (their clients), so
// a shared worker's requests can go to the tabs it serves (proxy.cc). The
// profile owns it, and drops it before its storage partitions.
class SharedWorkers : public content::SharedWorkerService::Observer {
 public:
  explicit SharedWorkers(content::SharedWorkerService* service);
  SharedWorkers(const SharedWorkers&) = delete;
  SharedWorkers& operator=(const SharedWorkers&) = delete;
  ~SharedWorkers() override;

  // The frames served by the shared workers of `origin` in process
  // `process_id`.
  std::vector<content::GlobalRenderFrameHostId> ClientsOf(
      int process_id,
      const url::Origin& origin) const;

  // content::SharedWorkerService::Observer:
  void OnWorkerCreated(const blink::SharedWorkerToken& token,
                       content::ChildProcessId worker_process_id,
                       const url::Origin& security_origin,
                       const base::UnguessableToken& dev_tools_token) override;
  void OnBeforeWorkerDestroyed(const blink::SharedWorkerToken& token) override;
  void OnClientAdded(const blink::SharedWorkerToken& token,
                     content::GlobalRenderFrameHostId client) override;
  void OnClientRemoved(const blink::SharedWorkerToken& token,
                       content::GlobalRenderFrameHostId client) override;

 private:
  struct Worker {
    int process_id = -1;
    url::Origin origin;
    std::set<content::GlobalRenderFrameHostId> clients;
  };

  std::map<blink::SharedWorkerToken, Worker> workers_;
  base::ScopedObservation<content::SharedWorkerService,
                          content::SharedWorkerService::Observer>
      observation_{this};
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_NETWORK_SHARED_WORKERS_H_
