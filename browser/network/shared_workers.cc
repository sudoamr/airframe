#include "airside/browser/network/shared_workers.h"

namespace airframe {

SharedWorkers::SharedWorkers(content::SharedWorkerService* service) {
  observation_.Observe(service);
  service->EnumerateSharedWorkers(this);  // any there already
}

SharedWorkers::~SharedWorkers() = default;

std::vector<content::GlobalRenderFrameHostId> SharedWorkers::ClientsOf(
    int process_id,
    const url::Origin& origin) const {
  std::vector<content::GlobalRenderFrameHostId> clients;
  for (const auto& [token, worker] : workers_) {
    if (worker.process_id == process_id && worker.origin == origin) {
      clients.insert(clients.end(), worker.clients.begin(),
                     worker.clients.end());
    }
  }
  return clients;
}

void SharedWorkers::OnWorkerCreated(
    const blink::SharedWorkerToken& token,
    content::ChildProcessId worker_process_id,
    const url::Origin& security_origin,
    const base::UnguessableToken& dev_tools_token) {
  Worker& worker = workers_[token];
  worker.process_id = worker_process_id.GetUnsafeValue();
  worker.origin = security_origin;
}

void SharedWorkers::OnBeforeWorkerDestroyed(
    const blink::SharedWorkerToken& token) {
  workers_.erase(token);
}

void SharedWorkers::OnClientAdded(const blink::SharedWorkerToken& token,
                                  content::GlobalRenderFrameHostId client) {
  workers_[token].clients.insert(client);
}

void SharedWorkers::OnClientRemoved(const blink::SharedWorkerToken& token,
                                    content::GlobalRenderFrameHostId client) {
  if (auto it = workers_.find(token); it != workers_.end()) {
    it->second.clients.erase(client);
  }
}

}  // namespace airframe
