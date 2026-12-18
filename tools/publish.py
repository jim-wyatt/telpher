#!/usr/bin/env python3
"""Build the cyberdeck, sign it, and upload it for the Tab5's `update` command.

    tools/publish.py "what is new"            to the server in the settings file
    tools/publish.py --to DIR "what is new"   into a folder on this computer
    tools/publish.py --key                    make the signing key (once)

Run it in a shell where `idf.py` works.

Settings file: ~/.config/tab5/publish, one line: the arguments for ssh, e.g.
    -i ~/.ssh/some-key user@host
The files go into cyberdeck/ in that user's home folder.

The signing key is ~/.config/tab5/cyberdeck-signing.pem. Whoever has it can
put any program on the Tab5: it never leaves this computer. Its public half is
compiled into the app (main/update_key.h), so a new key only takes effect once
the app has been flashed over USB.
"""
import argparse
import base64
import hashlib
import os
import pathlib
import re
import shlex
import subprocess
import sys
import time

PROJECT = pathlib.Path(__file__).resolve().parent.parent
HEADER = PROJECT / "main/update_key.h"
CONFIG = pathlib.Path.home() / ".config/tab5"
KEY = CONFIG / "cyberdeck-signing.pem"
SLOT = 0x4F0000  # partitions.csv


def openssl(*args):
    return subprocess.run(["openssl", *map(str, args)], check=True, stdout=subprocess.PIPE).stdout


def public_key():
    return openssl("pkey", "-in", KEY, "-pubout", "-outform", "DER")[-32:]  # the key is the end of it


def write_header():
    rows = [", ".join(f"0x{b:02x}" for b in public_key()[i : i + 16]) for i in (0, 16)]
    HEADER.write_text(
        "// The public half of the key that signs updates, made by `tools/publish.py --key`.\n"
        "// Not a secret: it can only check signatures. To publish updates of your own,\n"
        "// make your own key and flash the app once over USB.\n"
        "#pragma once\n\n#include <stdint.h>\n\n"
        "static const uint8_t UPDATE_KEY[32] = {\n    " + ",\n    ".join(rows) + ",\n};\n"
    )
    HEADER.chmod(0o644)
    (PROJECT / "main/update.c").touch()  # it looks for the file only when compiled


def make_key():
    if KEY.exists():
        sys.exit(f"{KEY} exists already; not replacing it")
    CONFIG.mkdir(mode=0o700, parents=True, exist_ok=True)
    os.umask(0o077)
    openssl("genpkey", "-algorithm", "ed25519", "-out", KEY)
    write_header()
    print(f"Made {KEY} and {HEADER}.\nNow flash the app over USB once: idf.py flash")


def header_key():
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})\b", HEADER.read_text()))


def signed_manifest(image, version, note, key=None):
    text = (
        f"tab5-cyberdeck-update 1\nversion {version}\nsize {len(image)}\n"
        f"sha256 {hashlib.sha256(image).hexdigest()}\nnote {note}\n"
    ).encode()
    tmp = CONFIG / "to-sign"
    tmp.write_bytes(text)  # openssl can't sign from a pipe with this kind of key
    try:
        sig = openssl("pkeyutl", "-sign", "-rawin", "-inkey", key or KEY, "-in", tmp)
    finally:
        tmp.unlink()
    return text + b"sig " + base64.b64encode(sig) + b"\n"


def build(version):
    log = PROJECT / "build.log"
    env = dict(os.environ, CYBERDECK_VERSION=version)
    with log.open("w") as f:
        if subprocess.run(["idf.py", "-C", PROJECT, "reconfigure", "build"], env=env, stdout=f, stderr=f).returncode:
            print("\n".join(log.read_text().splitlines()[-30:]))
            sys.exit(f"The build failed (full log: {log})")
    image = (PROJECT / "build/cyberdeck.bin").read_bytes()
    # esp_app_desc_t follows the image and segment headers (24 + 8 bytes)
    if image[48:80].split(b"\0")[0].decode() != version:
        sys.exit("The image doesn't carry the version it should")
    if len(image) > SLOT:
        sys.exit(f"The image is too large: {len(image)} of {SLOT} bytes")
    return image


# Both files are uploaded first, and only replace the old ones if they arrived
# complete: after a broken connection `cat` sees an ordinary end of file.
STORE = 'umask 077; mkdir -p cyberdeck && cat > cyberdeck/{0}.new && [ "$(wc -c < cyberdeck/{0}.new)" -eq {1} ]'
SWITCH = "cd cyberdeck && mv image.new image && mv manifest.new manifest"


def main():
    p = argparse.ArgumentParser(description="Publish a wireless update of the cyberdeck.")
    p.add_argument("--key", action="store_true", help="make the signing key")
    p.add_argument("--to", metavar="DIR", help="write into this folder instead of uploading")
    p.add_argument("note", nargs="?", help="what is new, shown on the Tab5 (80 characters)")
    a = p.parse_args()
    if a.key:
        return make_key()
    if not a.note or len(a.note) > 80 or not a.note.isascii() or not a.note.isprintable():
        p.error("say what is new, in up to 80 plain characters")
    if not KEY.exists():
        sys.exit("No signing key yet: tools/publish.py --key")
    if not HEADER.exists():
        write_header()
    if header_key() != public_key():
        sys.exit(f"{HEADER} belongs to another signing key: the Tab5 would refuse this update")
    settings = CONFIG / "publish"
    if not a.to and not settings.exists():
        sys.exit(f"Where to? Put the arguments for ssh into {settings}, or use --to DIR")

    version = time.strftime("%Y%m%d.%H%M%S", time.gmtime())
    print(f"Building {version}...", flush=True)
    image = build(version)
    files = {"image": image, "manifest": signed_manifest(image, version, a.note)}
    if a.to:
        out = pathlib.Path(a.to)
        out.mkdir(parents=True, exist_ok=True)
        for name, data in files.items():
            (out / f"{name}.new").write_bytes(data)
            (out / f"{name}.new").replace(out / name)
    else:
        ssh = ["ssh", "-o", "BatchMode=yes"] + [os.path.expanduser(x) for x in shlex.split(settings.read_text())]
        for name, data in files.items():
            subprocess.run([*ssh, STORE.format(name, len(data))], input=data, check=True)
        subprocess.run([*ssh, SWITCH], check=True)
    # The next build over USB gets a version of its own again
    (PROJECT / "CMakeLists.txt").touch()
    print(f"Published {version}, {len(image) / 1024:.0f} KB. On the Tab5: update")


if __name__ == "__main__":
    main()
