#include "placement.h"
#include "catalog_protocol.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <sstream>

#include <sodium.h>

namespace peeria {
namespace catalog {

std::string WorkerInfo::failureDomain() const
{
    std::ostringstream out;
    if (!host.empty()) out << "host=" << host;
    if (!provider.empty()) out << "|provider=" << provider;
    if (!asn.empty()) out << "|asn=" << asn;
    if (!region.empty()) out << "|region=" << region;
    std::string s = out.str();
    if (s.empty())
        s = "worker=" + id;
    return s;
}

bool WorkerInfo::hasRole(const std::string &wanted) const
{
    if (wanted.empty())
        return true;
    size_t start = 0;
    while (start <= role.size()) {
        size_t comma = role.find(',', start);
        std::string token = role.substr(
            start, comma == std::string::npos ? std::string::npos : comma - start);
        while (!token.empty() && token.front() == ' ')
            token.erase(token.begin());
        while (!token.empty() && token.back() == ' ')
            token.pop_back();
        if (token == wanted)
            return true;
        if (comma == std::string::npos)
            break;
        start = comma + 1;
    }
    return false;
}

double placementScore(const std::string &collection_id,
                      const WorkerInfo &worker)
{
    if (!(worker.weight > 0.0) || std::isnan(worker.weight) ||
        std::isinf(worker.weight))
        return 0.0;
    std::string key = "peeria-placement-v1\n";
    key += collection_id;
    key.push_back('\n');
    key += worker.id;
    uint8_t digest[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(digest,
                       reinterpret_cast<const unsigned char *>(key.data()),
                       static_cast<unsigned long long>(key.size()));
    uint64_t x = 0;
    for (int i = 0; i < 8; ++i)
        x = (x << 8) | digest[i];
    /* Uniform in (0, 1), avoiding log endpoints. */
    const long double denom = 18446744073709551616.0L; /* 2^64 */
    long double u = (static_cast<long double>(x) + 0.5L) / denom;
    if (u <= 0.0L)
        u = 1e-30L;
    if (u >= 1.0L)
        u = 1.0L - 1e-30L;
    long double score = static_cast<long double>(worker.weight) / (-std::log(u));
    return static_cast<double>(score);
}

std::vector<PlacementChoice> selectReplicas(
    const std::string &collection_id,
    const std::vector<WorkerInfo> &workers,
    size_t replica_count,
    bool require_distinct_domains,
    const std::string &required_role)
{
    std::vector<PlacementChoice> candidates;
    candidates.reserve(workers.size());
    for (size_t i = 0; i < workers.size(); ++i) {
        const WorkerInfo &w = workers[i];
        if (!w.healthy || w.id.empty() || !w.hasRole(required_role))
            continue;
        const double score = placementScore(collection_id, w);
        if (!(score > 0.0))
            continue;
        PlacementChoice c;
        c.worker_index = i;
        c.worker_id = w.id;
        c.failure_domain = w.failureDomain();
        c.score = score;
        candidates.push_back(std::move(c));
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const PlacementChoice &a, const PlacementChoice &b) {
                  if (a.score != b.score)
                      return a.score > b.score;
                  return a.worker_id < b.worker_id;
              });

    std::vector<PlacementChoice> result;
    if (replica_count == 0)
        return result;
    std::vector<bool> used(candidates.size(), false);
    if (require_distinct_domains) {
        std::set<std::string> domains;
        for (size_t i = 0; i < candidates.size() && result.size() < replica_count;
             ++i) {
            if (domains.count(candidates[i].failure_domain))
                continue;
            domains.insert(candidates[i].failure_domain);
            used[i] = true;
            result.push_back(candidates[i]);
        }
    }
    for (size_t i = 0; i < candidates.size() && result.size() < replica_count;
         ++i) {
        if (used[i])
            continue;
        used[i] = true;
        result.push_back(candidates[i]);
    }
    return result;
}

} // namespace catalog
} // namespace peeria
