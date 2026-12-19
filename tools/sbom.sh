#!/bin/sh
# An SBOM ("software bill of materials") lists every library built into the
# firmware, with its version, origin and licence. CI makes one in
# .github/workflows/supply-chain.yml and checks the licences with
# tools/check_deps.py. Some downloaded components carry no SBOM entry of their
# own or a wrong one, so we keep ours in tools/sbom/.
#
# Puts our SBOM entries (tools/sbom/<component>.yml) into the downloaded
# components, where esp-idf-sbom looks for them. It reads a "manifests" entry
# only from a component and only for a folder path it can match exactly, so a
# file of ours cannot point into managed_components/ ("../" is not resolved).
# The copies are lost when the component manager downloads a component again:
# run this before every `esp-idf-sbom create`.
set -eu
cd "$(dirname "$0")/.."
for f in tools/sbom/*.yml; do
    dest=managed_components/$(basename "$f" .yml)
    [ -d "$dest" ] || { echo "$dest is missing: build once first" >&2; exit 1; }
    cp "$f" "$dest/sbom.yml"
done
