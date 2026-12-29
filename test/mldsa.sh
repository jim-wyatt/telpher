#!/usr/bin/env bash
# Test components/mldsa on the PC: the ML-DSA-65 signature check, built from the
# same C files as the component, with memory checks on.
#   test/mldsa.sh        our own cases (test/mldsa_test.c) and Wycheproof's vectors
#   test/mldsa.sh acvp   the same with NIST's vectors, for a new version of the library
# Wycheproof is a collection of signatures made to trip up verifiers (C2SP,
# Apache-2.0). The vectors are 1.7 and 3.1 MB, so they are not in this repository:
# they are downloaded once, from a fixed commit, into ~/.cache/telpher, and
# their SHA-256 is checked on every run. Needs only gcc and python3, no firmware build.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; l="$here/.."; b="$(mktemp -d)"; trap 'rm -rf "$b"' EXIT
c="$l/components/mldsa"
python3 - "${1:-wycheproof}" "${XDG_CACHE_HOME:-$HOME/.cache}/telpher" >"$b/vectors" <<'P'
import hashlib, json, os, pathlib, sys, time, urllib.request

WYCHEPROOF = "https://raw.githubusercontent.com/C2SP/wycheproof/7a325932231bd7a724c791c8b0d65ea4d6d2f435/testvectors_v1/"
ACVP = ("https://raw.githubusercontent.com/usnistgov/ACVP-Server/975de31eb83d87039ec88934fdc47d8c312b892d/"  # v1.1.0.43
        "gen-val/json-files/ML-DSA-sigVer-FIPS204/")

def load(url, digest):
    """The JSON file at url, from the cache if it is there. Only with this SHA-256."""
    kept = pathlib.Path(sys.argv[2]) / f"{digest[:16]}.json"
    data = kept.read_bytes() if kept.exists() else b""
    for wait in (0, 2, 10):
        if data:
            break
        time.sleep(wait)
        try:
            with urllib.request.urlopen(url, timeout=30) as r:
                data = r.read()
        except OSError as e:
            print(f"{url}: {e}", file=sys.stderr)
    if hashlib.sha256(data).hexdigest() != digest:
        sys.exit(f"FAIL {url}: " + (f"not the expected file; if {kept} is there, delete it" if data else "can't be downloaded"))
    if not kept.exists():
        kept.parent.mkdir(parents=True, exist_ok=True)
        new = kept.with_suffix(f".{os.getpid()}")  # renamed when complete: two runs may do this at once
        new.write_bytes(data)
        new.replace(kept)
    return json.loads(data)

def line(name, valid, *fields):
    print(name, "valid" if valid else "invalid", *(f or "-" for f in fields))

if sys.argv[1] == "wycheproof":
    d = load(WYCHEPROOF + "mldsa_65_verify_test.json", "1ca235f61928421a173a171780beb00264ae9155dc33c52a11e1766cc7979034")
    for g in d["testGroups"]:
        for t in g["tests"]:
            line(f"wycheproof-{t['tcId']}", t["result"] == "valid", g["publicKey"], t["msg"], t.get("ctx", ""), t["sig"])
elif sys.argv[1] == "acvp":
    # Of NIST's groups, the one our function is for: ML-DSA-65 with a context, not pre-hashed
    answers = load(ACVP + "expectedResults.json", "e1d84ef1b2f35196278ab0b0ed6a46ec62cc03d2dfa92c564199e1999bfb8ea6")
    passed = {t["tcId"]: t["testPassed"] for g in answers["testGroups"] for t in g["tests"]}
    for g in load(ACVP + "prompt.json", "e2cba4589389756fa0bea1a7e6837138bf0a81f9d14234c9ee8f6d33caa1654e")["testGroups"]:
        if (g["parameterSet"], g["signatureInterface"], g.get("preHash")) == ("ML-DSA-65", "external", "pure"):
            for t in g["tests"]:
                line(f"acvp-{t['tcId']}", passed[t["tcId"]], t["pk"], t["message"], t["context"], t["signature"])
else:
    sys.exit("usage: test/mldsa.sh [acvp]")
P
# Plain char is unsigned on the ESP32-P4 and signed on a PC: test it the way the board has it.
cc=(gcc -funsigned-char -O1 -g -Wall -Wextra "-fsanitize=address,undefined" -fno-sanitize-recover=all
    -I"$c/include" -I"$c" -I"$c/mldsa" -DLIBFUZZER_DIR="\"$here/libfuzzer\"")
# With the library's normal memory setting, and with the one that needs less stack
for v in normal low; do
    def=(); [[ $v == low ]] && def=(-DMLD_CONFIG_REDUCE_RAM)
    "${cc[@]}" "${def[@]}" "$here/mldsa_test.c" "$c/mldsa_verify.c" "$c"/mldsa/src/*.c "$c"/mldsa/src/fips202/*.c -o "$b/$v" &
done
wait
for v in normal low; do echo "$v memory setting:"; "$b/$v" "$b/vectors"; done
