#ifndef PEERIA_SERVER_WORKER_CONTROLLER_H
#define PEERIA_SERVER_WORKER_CONTROLLER_H

#include "config.h"
#include "json.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class Node;

/* Persistent child-node deployment controller for the primary Peeria Node.

   Apps talk to this controller through authenticated /api/workers/* endpoints
   instead of running provider scripts locally. Provider commands use the same
   JSON stdin/stdout protocol as scripts/peeria-worker-pool.py; provider
   credentials are read from a KEY=VALUE env file on the controller and never
   exposed through the API, argv or audit log. */
class WorkerController {
public:
    WorkerController(Node &node, const ServerConfig &cfg);
    ~WorkerController();

    WorkerController(const WorkerController &) = delete;
    WorkerController &operator=(const WorkerController &) = delete;

    bool start(std::string &error);
    void stop();

    std::string providersJson() const;
    bool instancesJson(std::string &response_json, std::string &error) const;
    bool jobJson(const std::string &id, std::string &response_json,
                 std::string &error) const;
    bool auditJson(size_t limit, std::string &response_json,
                   std::string &error) const;

    bool deploy(const peeria::json::Value &body, std::string &response_json,
                std::string &error);
    bool registerByo(const peeria::json::Value &body, std::string &response_json,
                     std::string &error);
    bool scale(const peeria::json::Value &body, std::string &response_json,
               std::string &error);
    bool drain(const std::string &id, std::string &response_json,
               std::string &error);
    bool remove(const std::string &id, std::string &response_json,
                std::string &error);

private:
    struct Provider {
        std::string id;
        std::string command;
        bool builtin_local = false;
    };
    struct Instance {
        std::string id;
        std::string provider;
        std::string placement_provider;
        std::string state;
        std::string http_url;
        std::string endpoint;
        std::string worker_api_token; /* internal only; never exposed via API/audit */
        std::string identity_pk;
        std::string device_pk;
        std::string device_cert;
        std::string listen_port_host;
        std::string host;
        std::string region;
        std::string asn;
        std::string job_id;
        peeria::json::Value provider_instance;
        int64_t pid = 0;
        int64_t created_at = 0;
        int64_t updated_at = 0;
        int64_t last_health_at = 0;
    };
    struct Job {
        std::string id;
        std::string action;
        std::string provider;
        std::string name_prefix;
        std::string status;
        std::string error;
        int requested = 0;
        int completed = 0;
        int target = 0;
        int64_t created_at = 0;
        int64_t updated_at = 0;
        std::vector<std::string> worker_ids;
        std::vector<std::string> removed_ids;
        peeria::json::Value options;
    };
    struct State {
        uint64_t next_worker_index = 1;
        uint64_t next_job_index = 1;
        bool auto_scale = false;
        int min_workers = 1;
        int max_workers = 4;
        int collections_per_worker = 4;
        int replicas = 1;
        std::vector<Instance> instances;
        std::vector<Job> jobs;
        std::map<std::string, std::vector<std::string>> assignments;
    };

    void run();
    void loadState();
    void saveStateLocked() const;
    void appendAudit(const std::string &event,
                     const std::map<std::string, std::string> &fields = {});
    std::string primaryUrl(const std::string &path) const;
    std::string primaryConnectHost() const;
    int primaryConnectPort() const;
    bool primaryGet(const std::string &path, peeria::json::Value &out,
                    std::string &error) const;
    bool primaryPost(const std::string &path,
                     const peeria::json::Value &body,
                     peeria::json::Value &out, std::string &error) const;

    bool runProvider(const Provider &provider,
                     const peeria::json::Value &payload,
                     peeria::json::Value &result, std::string &error);
    bool provisionLocal(const std::string &worker_id, int listen_port,
                        int dht_port, int http_port, const std::string &name,
                        peeria::json::Value &result, std::string &error);
    bool destroyLocal(const Instance &inst, std::string &error);
    bool destroyProvider(const Instance &inst, std::string &error);
    bool allocatePort(bool udp, int &port, std::string &error) const;

    bool processDeployJob(const std::string &job_id);
    bool processScaleJob(const std::string &job_id);
    bool processByoJob(const std::string &job_id);
    bool provisionOne(const Job &job, const std::string &worker_id,
                      Instance &out, std::string &error);
    bool prepareWorkerEndpoint(Instance &inst, std::string &error);
    bool connectOne(Instance &inst, std::string &error);
    bool removeInstance(const std::string &id, bool drain_only,
                        std::string &error);
    void syncAndAssign(const std::vector<std::string> &worker_ids);
    void maybeAutoScale();
    bool probeWorkerHealth(const Instance &inst, std::string &error) const;
    void healthCheckTick();
    std::string nextWorkerIdLocked();
    Job *findJobLocked(const std::string &id);
    Instance *findInstanceLocked(const std::string &id);
    const Instance *findInstanceLocked(const std::string &id) const;

    Node &m_node;
    ServerConfig m_cfg;
    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_wake = false;
    std::atomic<bool> m_stop{false};
    bool m_started = false;
    std::thread m_thread;
    State m_state;
    size_t m_health_cursor = 0;
    std::vector<Provider> m_providers;
    std::string m_state_path;
    std::string m_audit_path;
};

#endif
