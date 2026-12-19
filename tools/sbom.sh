#!/bin/sh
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
