#!/usr/bin/env python3
"""Checks of the downloaded components, for CI (.github/workflows/supply-chain.yml).

    tools/check_deps.py hosted [dependencies.lock]
        espressif/esp_hosted must stay at 3.1.x from the component registry. It
        talks to the ESP32-C6's factory firmware, which we never update (there
        is no way back if that fails), so another minor version may not fit it.

    tools/check_deps.py licenses SBOM.spdx
        Every licence named in the SBOM (SPDX 2.2 tag/value, from
        `esp-idf-sbom create`) must be on the list below. A new component under a
        new licence then stops CI until someone has looked at it.

Plain Python, no packages needed: it runs in the ESP-IDF container and on a PC.

Words: a component is a library in ESP-IDF's sense, a folder with its own
CMakeLists.txt. main/idf_component.yml lists the ones we download from
Espressif's component registry, and dependencies.lock pins their exact
versions. An SBOM ("software bill of materials") lists every package that went
into the firmware, with its version and licence; tools/sbom.sh prepares it.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

HOSTED = "espressif/esp_hosted"
HOSTED_MINOR = "3.1"

# The licences of the firmware today. Add one only after reading it: the
# firmware as a whole is published under MIT, and libssh's LGPL is the only
# copyleft part (linked from its own component, so it can be replaced).
ALLOWED = {"Apache-2.0", "BSD-3-Clause", "ISC", "LGPL-2.1-only", "MIT"}

# Packages that may name no licence (NOASSERTION): ESP-IDF and Espressif's own
# components (esp-idf-sbom knows the licence of the ESP-IDF package as a whole,
# Apache-2.0, but not of each component in it) and this repository's own
# components (REUSE.toml gives their licence by path).
ESPRESSIF = "Organization: Espressif Systems"


def lock_entry(text, name):
    """The lines of one component in dependencies.lock, as {key: value}.

    The file is YAML written by the component manager: a component is a line
    "  name:" and its plain keys follow, indented by four spaces. Reading just
    that avoids needing a YAML package."""
    entry, inside = {}, False
    for line in text.splitlines():
        if re.fullmatch(r"  \S.*:", line):
            inside = line.strip()[:-1] == name
        elif inside and line.startswith("    ") and not line.startswith("     "):
            key, _, value = line.strip().partition(":")
            entry[key] = value.strip().strip("'\"")
        elif inside and line.startswith("      type:"):  # the type of "source:"
            entry["source.type"] = line.split(":", 1)[1].strip()
        elif not line.startswith(" "):
            inside = False
    return entry


def check_hosted(lock):
    """The `hosted` check; 0 if esp_hosted is where it must be, 1 otherwise."""
    entry = lock_entry(Path(lock).read_text(encoding="utf-8"), HOSTED)
    version = entry.get("version", "")
    if not version:
        print(f"{lock}: {HOSTED} is missing")
        return 1
    print(f"{HOSTED} {version}, source: {entry.get('source.type', '?')}")
    if version.split(".")[:2] != HOSTED_MINOR.split("."):
        print(f"{HOSTED} must stay at {HOSTED_MINOR}.x to fit the ESP32-C6's firmware; ask the owner before moving it")
        return 1
    if entry.get("source.type") != "service":
        print(f"{HOSTED} must come from the component registry, not from a git or local copy")
        return 1
    return 0


def spdx_packages(path):
    """The packages of an SPDX tag/value file: a list of {tag: first value}."""
    packages, current = [], None
    for line in Path(path).read_text(encoding="utf-8").splitlines():
        tag, _, value = line.partition(": ")
        if tag == "PackageName":
            current = {"PackageName": value}
            packages.append(current)
        elif current is not None and tag.startswith(("Package", "SPDXID")):
            current.setdefault(tag, value)
    return packages


def licence_ids(expression):
    """The licence names in an SPDX expression, without AND/OR/WITH and brackets."""
    words = expression.replace("(", " ").replace(")", " ").split()
    return {w for w in words if w not in ("AND", "OR", "WITH")} - {"NOASSERTION", "NONE"}


def own_components():
    """The SBOM names of this repository's own components, which may name no licence."""
    names = {"component-main"}
    for folder in ("components", "bootloader_components"):
        names |= {f"component-{p.name}" for p in (ROOT / folder).iterdir() if p.is_dir()}
    return names


def check_licenses(sbom):
    """The `licenses` check: prints every package that is not plainly fine; 0 if none has a problem."""
    packages = spdx_packages(sbom)
    if not packages:
        print(f"{sbom}: no packages")
        return 1
    ours = own_components()
    verdicts = {}  # SPDXID: (licence text, problem or "")
    for p in packages:
        stated = [p.get(t, "NOASSERTION") for t in ("PackageLicenseDeclared", "PackageLicenseConcluded")]
        ids = set().union(*(licence_ids(s) for s in stated))
        name, spdxid = p["PackageName"], p.get("SPDXID", "")
        if ids:
            bad = sorted(ids - ALLOWED)
            verdicts[spdxid] = (" AND ".join(sorted(ids)), f"not on the list: {', '.join(bad)}" if bad else "")
        elif p.get("PackageSupplier", "").startswith(ESPRESSIF) or name in ours or name.startswith("project-"):
            verdicts[spdxid] = ("none named, accepted", "")
        else:
            verdicts[spdxid] = ("none named", "no licence and not from ESP-IDF or this repository")
    # A submodule or subpackage (a library copied inside a component) is judged
    # by the component that holds it: micro-ecc in the bootloader, libssh's
    # own sources in david-cermak/libssh.
    for line in Path(sbom).read_text(encoding="utf-8").splitlines():
        m = re.fullmatch(r"Relationship: (\S+) DEPENDS_ON (SPDXRef-SUB(?:MODULE|PACKAGE)-\S+)", line)
        if m and verdicts.get(m.group(2), ("", ""))[0] == "none named" and m.group(1) in verdicts:
            verdicts[m.group(2)] = ("none named, part of " + m.group(1).removeprefix("SPDXRef-"), verdicts[m.group(1)][1])
    failed = 0
    for p in packages:
        text, problem = verdicts[p.get("SPDXID", "")]
        if problem or text != "none named, accepted":
            print(f"{p['PackageName']} {p.get('PackageVersion', '')}: {text}" + (f"  <-- {problem}" if problem else ""))
        failed += bool(problem)
    print(f"{len(packages)} packages, {failed} with a licence problem; allowed: {', '.join(sorted(ALLOWED))}")
    return 1 if failed else 0


def main(argv):
    if len(argv) >= 1 and argv[0] == "hosted" and len(argv) <= 2:
        return check_hosted(argv[1] if len(argv) == 2 else ROOT / "dependencies.lock")
    if len(argv) == 2 and argv[0] == "licenses":
        return check_licenses(argv[1])
    print(__doc__.strip())
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
