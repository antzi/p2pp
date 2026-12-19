#ifndef PEERIA_COMMON_PLACEMENT_H
#define PEERIA_COMMON_PLACEMENT_H

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

struct WorkerInfo {
    std::string id; /* stable worker node id */
    double weight = 1.0;
    std::string host;
    std::string provider;
    std::string asn;
    std::string region;
    std::string role = "content"; /* comma-separated roles; subset match */
    bool healthy = true;

    std::string failureDomain() const;
    bool hasRole(const std::string &wanted) const;
};

struct PlacementChoice {
    size_t worker_index = 0;
    std::string worker_id;
    std::string failure_domain;
    double score = 0.0;
};

/* Deterministic weighted rendezvous-hash score in (0, +inf). */
double placementScore(const std::string &collection_id,
                      const WorkerInfo &worker);

/* Select preferred healthy workers for a collection. When
   require_distinct_domains is set, the first pass selects at most one worker
   per failure domain; if not enough distinct domains exist, remaining slots
   are filled from the remaining candidates in score order. */
std::vector<PlacementChoice> selectReplicas(
    const std::string &collection_id,
    const std::vector<WorkerInfo> &workers,
    size_t replica_count,
    bool require_distinct_domains = true,
    const std::string &required_role = "content");

} // namespace catalog
} // namespace peeria

#endif
