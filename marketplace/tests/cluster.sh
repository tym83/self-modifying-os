#!/usr/bin/env bash
# Installs the charts into a kind cluster, as INSTALL.md does, into a namespace
# that enforces the restricted Pod Security level, and checks what a person gets:
# a page behind a password, on which real kernels rebuild each other.
#
#   cluster.sh <directory with machine.tar.zst and site.tar.zst>
#
# Needs docker, kind, kubectl and helm. Meant for a machine of GitHub Actions.
# What the machine printed, and pictures of the page, go to evidence/.
set -euo pipefail

images=$(cd "$1" && pwd)
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../.." && pwd)
work=$(mktemp -d)
export KUBECONFIG=$work/kind.conf
mkdir -p evidence
k() { kubectl --context kind-selfos-test -n selfos "$@"; }
say() { printf '\n== %s\n' "$*"; }
fail() { echo "FAIL: $*" >&2; exit 1; }
trouble() {
	local code=$?
	[ "$code" = 0 ] && return
	set +e
	say "what there was when it failed"
	k get pods,events -o wide
	k describe pods | tail -60
	k logs deployment/demo --tail=60
	exit "$code"
}
trap trouble EXIT

say "a cluster, and a namespace that enforces the restricted level"
kind create cluster --name selfos-test --wait 5m
for name in machine site; do
	zstd -dq "$images/$name.tar.zst" -o "$work/$name.tar"
	kind load image-archive "$work/$name.tar" --name selfos-test
	rm "$work/$name.tar"
done
kubectl create namespace selfos
kubectl label namespace selfos pod-security.kubernetes.io/enforce=restricted
"$root/marketplace/tools/stage.sh" "$work/catalog"
apps=$work/catalog/selfos/packages/apps

say "the three charts, packed as a release packs them"
for chart in selfos selfos-handbook selfos-lab; do
	helm package "$apps/$chart" --version 0.1.0 --destination "$work/charts" >/dev/null
done
helm install demo "$work/charts/selfos-0.1.0.tgz" -n selfos --wait --timeout 5m
helm install selfos-handbook "$work/charts/selfos-handbook-0.1.0.tgz" -n selfos --wait --timeout 5m
helm install selfos-lab "$work/charts/selfos-lab-0.1.0.tgz" -n selfos --wait --timeout 5m
k get pods -o wide
k get pod -l app.kubernetes.io/instance=demo -o jsonpath='{.items[0].spec.containers[0].resources}{"\n"}'
k port-forward service/demo 8080:80 >/dev/null &
k port-forward service/selfos-handbook 8081:80 >/dev/null &
k port-forward service/selfos-lab 8082:80 >/dev/null &
curl -fsSL --retry 20 --retry-all-errors --retry-delay 1 http://127.0.0.1:8081/ | grep -o '<title>.*</title>'
curl -fsSL --retry 20 --retry-all-errors --retry-delay 1 http://127.0.0.1:8082/ | grep -o '<title>.*</title>'

say "the password"
password=$(k get secret demo-credentials -o jsonpath='{.data.password}' | base64 -d)
code() { curl -s --retry 20 --retry-connrefused --retry-delay 1 -o /dev/null -w '%{http_code}' "$@"; }
[ "$(code http://127.0.0.1:8080/)" = 401 ] || fail "the page opens without a password"
[ "$(code -u "visitor:x$password" http://127.0.0.1:8080/api/state)" = 401 ] || fail "a wrong password is accepted"
[ "$(code -u "visitor:$password" http://127.0.0.1:8080/)" = 200 ] || fail "the password does not open the page"
[ "$(code -u "visitor:$password" -d scenario=crash http://127.0.0.1:8080/api/run)" = 415 ] || fail "a form of another site can start a run"

look() { # name
	docker run --rm --network host --user "$(id -u):$(id -g)" -e HOME=/tmp -e PASSWORD="$password" -e NAME="$1" \
		-v "$here:/tests:ro" -v "$PWD/evidence:/evidence" -w /tmp mcr.microsoft.com/playwright:v1.66.1-noble \
		bash -c 'npm install --silent --no-fund --no-audit --prefix /tmp playwright@1.66.1 >/dev/null && cp /tests/look.mjs /tmp/ && node /tmp/look.mjs'
}

say "all three kernels are rebuilt"
(sleep 100; look during) >"$work/look" 2>&1 &
looking=$!
"$root/marketplace/tools/measure.py" http://127.0.0.1:8080 visitor "$password" --minutes 60
wait "$looking" || { cat "$work/look"; fail "the page did not show the run"; }
cat "$work/look"
curl -fsS -u "visitor:$password" http://127.0.0.1:8080/api/log >evidence/cycle.log
curl -fsS -u "visitor:$password" http://127.0.0.1:8080/api/state >evidence/cycle.json
look after

say "a kernel that crashes is taken back, in a second run"
"$root/marketplace/tools/measure.py" http://127.0.0.1:8080 visitor "$password" --minutes 45 --scenario crash --expect 1,1,1 --faults
curl -fsS -u "visitor:$password" http://127.0.0.1:8080/api/log >evidence/crash.log

say "a command typed on the page: time halts, graph takes over"
curl -fsS -u "visitor:$password" -H 'Content-Type: application/json' -d '{"console":1,"text":"halt"}' http://127.0.0.1:8080/api/type
for _ in $(seq 120); do
	curl -fsS -u "visitor:$password" http://127.0.0.1:8080/api/log >"$work/log"
	grep -q 'TAKEOVER kernel=graph peer=time gen=. start rc=' "$work/log" && break
	sleep 1
done
grep -E 'visitor|HALT kernel=time|SILENT kernel=graph peer=time|TAKEOVER kernel=graph peer=time' "$work/log" | tail -5
grep -q 'TAKEOVER kernel=graph peer=time gen=. start rc=' "$work/log" || fail "nobody took over"

say "an upgrade keeps the password"
helm upgrade demo "$work/charts/selfos-0.1.0.tgz" -n selfos --set idleMinutes=5 --wait --timeout 5m >/dev/null
[ "$(k get secret demo-credentials -o jsonpath='{.data.password}' | base64 -d)" = "$password" ] || fail "the password changed"

say "removal"
for r in demo selfos-handbook selfos-lab; do helm uninstall "$r" -n selfos --wait >/dev/null; done
k get all,secrets,configmaps
[ -z "$(k get deployments,services,secrets -o name)" ] || fail "something is left"
trap - EXIT
say "everything held"
