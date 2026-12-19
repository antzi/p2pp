#!/bin/bash
# Redesign-only validation suite (not part of routine CI).
# Covers catalog/collection teardown resilience, worker directory controls and
# burst catalog publishing without post torrents.
# Usage: scripts/validate-redesign.sh [path/to/p2ppd]
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
P2PPD="${1:-$REPO_ROOT/build/server/p2ppd}"
if [ ! -x "$P2PPD" ]; then
    echo "usage: $0 /path/to/p2ppd (binary not executable: $P2PPD)" >&2
    exit 2
fi

echo "== redesign validation: catalog_sync =="
python3 "$REPO_ROOT/tests/multi_peer/run.py" --p2ppd "$P2PPD" --scenario catalog_sync

echo "== redesign validation: worker_pool =="
python3 "$REPO_ROOT/tests/multi_peer/run.py" --p2ppd "$P2PPD" --scenario worker_pool

echo "== redesign validation: catalog_pex =="
python3 "$REPO_ROOT/tests/multi_peer/run.py" --p2ppd "$P2PPD" --scenario catalog_pex

echo "== redesign validation: auto-deployed worker pool =="
python3 "$REPO_ROOT/tests/multi_peer/validation_workers.py"     --p2ppd "$P2PPD"     --worker-pool-script "$REPO_ROOT/scripts/peeria-worker-pool.py"

echo "== redesign validation: external command provisioner =="
python3 "$REPO_ROOT/tests/multi_peer/validation_provider_command.py" \
    --p2ppd "$P2PPD" \
    --worker-pool-script "$REPO_ROOT/scripts/peeria-worker-pool.py" \
    --mock-provisioner "$REPO_ROOT/tests/multi_peer/mock_local_provisioner.py"

echo "== redesign validation: live provider credential rotation =="
python3 "$REPO_ROOT/tests/multi_peer/validation_provider_rotation.py" \
    --p2ppd "$P2PPD" \
    --worker-pool-script "$REPO_ROOT/scripts/peeria-worker-pool.py" \
    --mock-provisioner "$REPO_ROOT/tests/multi_peer/mock_local_provisioner.py"

echo "== redesign validation: hetzner VPS provisioner (mock API) =="
python3 "$REPO_ROOT/tests/multi_peer/validation_provider_hetzner.py" \
    --p2ppd "$P2PPD" \
    --worker-pool-script "$REPO_ROOT/scripts/peeria-worker-pool.py" \
    --hetzner-provisioner "$REPO_ROOT/scripts/provisioner-hetzner.py"

echo "== redesign validation: multi-provider worker pool =="
python3 "$REPO_ROOT/tests/multi_peer/validation_provider_multiprovider.py" \
    --p2ppd "$P2PPD" \
    --worker-pool-script "$REPO_ROOT/scripts/peeria-worker-pool.py" \
    --mock-provisioner "$REPO_ROOT/tests/multi_peer/mock_local_provisioner.py"

echo "== redesign validation: digitalocean VPS provisioner (mock API) =="
python3 "$REPO_ROOT/tests/multi_peer/validation_provider_digitalocean.py" \
    --p2ppd "$P2PPD" \
    --worker-pool-script "$REPO_ROOT/scripts/peeria-worker-pool.py" \
    --digitalocean-provisioner "$REPO_ROOT/scripts/provisioner-digitalocean.py"

echo "== redesign validation: nomad provisioner (mock API) =="
python3 "$REPO_ROOT/tests/multi_peer/validation_provider_nomad.py" \
    --p2ppd "$P2PPD" \
    --worker-pool-script "$REPO_ROOT/scripts/peeria-worker-pool.py" \
    --nomad-provisioner "$REPO_ROOT/scripts/provisioner-nomad.py"

echo "== redesign validation: kubernetes provisioner (mock kubectl) =="
python3 "$REPO_ROOT/tests/multi_peer/validation_provider_k8s.py" \
    --p2ppd "$P2PPD" \
    --worker-pool-script "$REPO_ROOT/scripts/peeria-worker-pool.py" \
    --k8s-provisioner "$REPO_ROOT/scripts/provisioner-k8s.py" \
    --mock-kubectl "$REPO_ROOT/tests/multi_peer/mock_kubectl.py"

echo "== redesign validation: auto-scaled worker pool =="
python3 "$REPO_ROOT/tests/multi_peer/validation_workers_autoscale.py" \
    --p2ppd "$P2PPD" \
    --worker-pool-script "$REPO_ROOT/scripts/peeria-worker-pool.py"

echo "== redesign validation: catalog burst scale =="
python3 "$REPO_ROOT/tests/multi_peer/validation_burst.py" --p2ppd "$P2PPD" --posts 150

if command -v docker >/dev/null 2>&1 && \
   docker image inspect "${PEERIA_WORKER_IMAGE:-peeria-worker:validation}" >/dev/null 2>&1; then
    echo "== redesign validation: docker provisioner =="
    python3 "$REPO_ROOT/tests/multi_peer/validation_provider_docker.py" \
        --p2ppd "$P2PPD" \
        --worker-pool-script "$REPO_ROOT/scripts/peeria-worker-pool.py" \
        --docker-provisioner "$REPO_ROOT/scripts/provisioner-docker.py" \
        --image "${PEERIA_WORKER_IMAGE:-peeria-worker:validation}"
else
    echo "skipping docker provider validation (docker CLI or worker image unavailable; set PEERIA_WORKER_IMAGE)"
fi

echo "redesign validation: all checks passed"
