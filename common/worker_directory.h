#ifndef PEERIA_COMMON_WORKER_DIRECTORY_H
#define PEERIA_COMMON_WORKER_DIRECTORY_H

#include "catalog_protocol.h"
#include "placement.h"

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

struct WorkerEntry {
    std::string id;
    std::string identity_pk; /* optional independent worker identity */
    std::string device_pk;
    std::string device_cert; /* restricted serve-* certificate */
    std::vector<std::string> endpoints;
    std::string roles = "content";
    std::string host;
    std::string provider;
    std::string asn;
    std::string region;
    double weight = 1.0;
    uint64_t capacity_bytes = 0;
    std::string status = "online"; /* online | draining | offline */
};

struct WorkerDirectory {
    int version = 1;
    std::string identity; /* genesis root identity, 64 hex */
    uint64_t epoch = 0;
    uint64_t updated_at = 0;
    std::vector<WorkerEntry> workers;
    std::string hash; /* sha256 of canonical directory payload */
    AuthFields auth;
};

bool validateWorkerDirectory(const WorkerDirectory &directory,
                             std::string &error);
std::string workerDirectoryPayload(const WorkerDirectory &directory);
std::string computeWorkerDirectoryHash(const WorkerDirectory &directory);

/* Normalize/sort/validate/hash a directory and produce canonical envelope
   signing bytes without signing. */
bool prepareWorkerDirectory(WorkerDirectory &directory, uint64_t now,
                            std::string &signing_bytes, std::string &error);

/* Sign a directory with a control-capable device/root key. Workers are
   sorted by id for deterministic content addressing. */
bool buildWorkerDirectory(WorkerDirectory &directory,
                          const uint8_t signing_sk[64],
                          uint64_t now,
                          std::string &error);
std::string buildWorkerDirectoryJson(const WorkerDirectory &directory);
bool parseWorkerDirectoryJson(const std::string &raw, WorkerDirectory &out,
                              std::string &error);

bool verifyWorkerDirectory(const WorkerDirectory &directory, uint64_t now,
                           uint64_t skew_seconds, std::string &error);

/* Convert directory entries into placement inputs. Only status=online
   entries are marked healthy. */
std::vector<WorkerInfo> workerDirectoryToPlacement(
    const WorkerDirectory &directory);

} // namespace catalog
} // namespace peeria

#endif
