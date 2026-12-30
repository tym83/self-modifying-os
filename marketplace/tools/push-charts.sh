#!/usr/bin/env bash
# Pushes the charts of a staged catalog for clusters without Cozystack, and
# prints each with its digest.
#
#   push-charts.sh <staged catalog> <version> <oci://registry/path>
#
# The workbench is left out, because it orders the others through Cozystack.
set -euo pipefail

catalog="${1:?say where the staged catalog is}"
version="${2:?say which version: vX.Y.Z}"
registry="${3:?say where the charts go}"
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp}"' EXIT

for chart in selfos selfos-handbook selfos-lab; do
  helm package "${catalog}/packages/apps/${chart}" --version "${version#v}" --destination "${tmp}" >/dev/null
  # PLAIN_HTTP=yes is for a registry on this computer, in a test.
  digest="$(helm push "${tmp}/${chart}-${version#v}.tgz" "${registry}" ${PLAIN_HTTP:+--plain-http} 2>&1 | sed -n 's/^Digest: //p')"
  [ -n "${digest}" ] || { echo "${chart} was not pushed" >&2; exit 1; }
  echo "${registry#oci://}/${chart}@${digest}"
done
