#!/usr/bin/env bash
# Runs the machine's image with limits and says what it used.
#
#   limits.sh <processors> <memory> [measure.py arguments...]
#
# Needs Docker with cgroup v2, and the image under its local name.
set -euo pipefail

cpus=${1:?processors} memory=${2:?memory}
shift 2
here=$(cd "$(dirname "$0")" && pwd)
name=selfos-limits
docker run -d --name "$name" --cpus "$cpus" --memory "$memory" --memory-swap "$memory" --read-only --tmpfs /tmp \
  --cap-drop ALL --security-opt no-new-privileges -e SELFOS_PASSWORD=test -p 127.0.0.1:8080:8080 \
  "${IMAGE:-ghcr.io/tym83/self-modifying-os/machine:dev}" >/dev/null
status=0
"$here/measure.py" http://127.0.0.1:8080 visitor test --minutes 75 "$@" || status=$?

group=/sys/fs/cgroup$(cut -d: -f3 "/proc/$(docker inspect -f '{{.State.Pid}}' "$name")/cgroup")
used() { awk '$1 == "usage_usec" {print $2}' "$group/cpu.stat"; }
echo "memory.peak $(cat "$group/memory.peak")"
cat "$group/cpu.stat" "$group/memory.events"
grep -E '^(anon|file|shmem|file_mapped|file_dirty) ' "$group/memory.stat"
docker exec "$name" sh -c 'du -k --max-depth=2 /data 2>/dev/null | sort -n | tail; du -k /data/run/ram' || true
before=$(used)
sleep 60
echo "after the rounds: $((($(used) - before) / 600000)) % of one processor"
docker logs "$name" 2>&1 | tail -5
exit "$status"
