#!/usr/bin/env python3
"""Fetch one component from Espressif's registry, exactly as dependencies.lock pins it.

    uv run --no-project --with idf-component-manager==3.1.2 \
        tools/fetch_component.py esphome/libsodium managed_components/esphome__libsodium

For CI jobs that need a component's source but not the firmware build: they no
longer have to wait for the build to hand it over. The download is checked with
the component manager's own hash against component_hash in dependencies.lock,
so it is the same code the firmware build uses, or the job fails.
"""

import io
import json
import sys
import urllib.request
import zipfile
from pathlib import Path

from idf_component_tools.hash_tools.calculate import hash_dir

REGISTRY = "https://components.espressif.com/api/components/"


def locked(name: str, lock: Path) -> tuple[str, str]:
    """Version and component_hash of name in dependencies.lock (a small YAML file)."""
    version = digest = None
    inside = False
    for line in lock.read_text().splitlines():
        if line.startswith("  ") and not line.startswith("   "):
            inside = line.strip() == f"{name}:"
        elif inside and line.strip().startswith("version:"):
            version = line.split(":", 1)[1].strip()
        elif inside and line.strip().startswith("component_hash:"):
            digest = line.split(":", 1)[1].strip()
    if not version or not digest:
        sys.exit(f"{name} is not in {lock}")
    return version, digest


def main() -> None:
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    name, dest = sys.argv[1], Path(sys.argv[2])
    version, digest = locked(name, Path("dependencies.lock"))

    with urllib.request.urlopen(REGISTRY + name, timeout=60) as r:  # noqa: S310 (fixed https URL)
        info = json.load(r)
    url = next((v["url"] for v in info["versions"] if v["version"] == version), None)
    if not url or not url.startswith("https://"):
        sys.exit(f"{name} {version}: no https download in the registry")
    with urllib.request.urlopen(url, timeout=120) as r:  # noqa: S310
        data = r.read()

    dest.mkdir(parents=True, exist_ok=False)
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        for member in z.namelist():  # nothing may land outside dest
            target = (dest / member).resolve()
            if not target.is_relative_to(dest.resolve()):
                sys.exit(f"{name}: unsafe path in the archive: {member}")
        z.extractall(dest)

    got = hash_dir(str(dest), exclude=["CHECKSUMS.json"])
    if got != digest:
        sys.exit(f"{name} {version}: hash {got} is not the locked {digest}")
    print(f"{name} {version}: hash matches dependencies.lock")


if __name__ == "__main__":
    main()
