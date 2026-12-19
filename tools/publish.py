#!/usr/bin/env python3
"""Build Telpher, sign it, and upload it for the Tab5's `update` command.

    tools/publish.py "what is new"            to the server in the settings file
    tools/publish.py --to DIR "what is new"   into a folder on this computer
    tools/publish.py --key                    make the signing key (once)

Run it in a shell where `idf.py` works.

Settings file: ~/.config/tab5/publish, one line: the arguments for ssh, e.g.
    -i ~/.ssh/some-key user@host
The files go into cyberdeck/ in that user's home folder (the project's first
name, which Tab5s already in use look for).

The signing key is ~/.config/tab5/cyberdeck-signing.pem. Whoever has it can
put any program on the Tab5: it never leaves this computer, and a new one is
encrypted with a passphrase. That is asked for once the build has finished, so
that nothing the build runs (CMake, Python, every tool and library it pulls in)
can see it. Its public half is compiled into the app (main/update_key.h), so a
new key only takes effect once the app has been flashed over USB.

Only a clean git tree is signed: what is on the Tab5 must be what a commit
contains. The commit is printed, and added to ~/.config/tab5/published.log.

How it fits: this runs on your computer, never on the Tab5. The Tab5's
`update` command (main/update.c) fetches both files over SSH, main/manifest.c
checks the manifest's signature against main/update_key.h, and only then is the
image written to flash. docs/updates.md describes the whole way from the
user's side, test/update.sh checks the Tab5's half on the PC.

The signature is Ed25519: a 64-byte proof, made with the private key, that the
manifest is exactly what was signed. Anybody with the public half can check
it, nobody without the private key can make one. The manifest carries the
image's SHA-256, so signing the manifest also covers the image.
"""
import argparse
import base64
import getpass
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
PUB = CONFIG / "cyberdeck-signing.pub"  # its public half: to check the header before a build, without the passphrase
LOG = CONFIG / "published.log"
# The size of one OTA slot ("over the air": one of the two flash areas that each
# hold a whole version of the app, see partitions.csv). A larger image can't be installed.
SLOT = 0x4F0000  # partitions.csv


def openssl(*args, passphrase=None, option="-passin"):
    """Runs openssl. The passphrase goes through a pipe: not into the command line, which every user of this computer can read."""
    if passphrase is None:
        return subprocess.run(["openssl", *map(str, args)], check=True, stdout=subprocess.PIPE).stdout
    r, w = os.pipe()
    try:
        os.write(w, passphrase.encode() + b"\n")
        os.close(w)
        w = None
        return subprocess.run(
            ["openssl", *map(str, args), option, f"fd:{r}"], check=True, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, pass_fds=(r,)
        ).stdout
    finally:
        os.close(r)
        if w is not None:
            os.close(w)


def encrypted(key=None):
    """True if the key file is protected by a passphrase (openssl writes ENCRYPTED in its first line)."""
    return b"ENCRYPTED" in (key or KEY).read_bytes().split(b"\n", 1)[0]


def public_key(passphrase=None):
    """The 32 bytes of the signing key's public half; needs the passphrase if the key is encrypted."""
    return openssl("pkey", "-in", KEY, "-pubout", "-outform", "DER", passphrase=passphrase)[-32:]  # the key is the end of it


def known_public_key():
    """The public key without the passphrase, if there is a way to: None otherwise."""
    if PUB.exists():
        return openssl("pkey", "-pubin", "-in", PUB, "-pubout", "-outform", "DER")[-32:]
    return None if encrypted() else public_key()


def write_header(key=None):
    """Writes main/update_key.h, which compiles the public key into the app."""
    key = key or public_key()
    rows = [", ".join(f"0x{b:02x}" for b in key[i : i + 16]) for i in (0, 16)]
    HEADER.write_text(
        "// The public half of the key that signs updates, made by `tools/publish.py --key`.\n"
        "// Not a secret: it can only check signatures. To publish updates of your own,\n"
        "// make your own key and flash the app once over USB.\n"
        "#pragma once\n\n#include <stdint.h>\n\n"
        "static const uint8_t UPDATE_KEY[32] = {\n    " + ",\n    ".join(rows) + ",\n};\n"
    )
    HEADER.chmod(0o644)


def make_key():
    """Makes a new signing key (--key), its public half, and main/update_key.h. Never replaces one."""
    if KEY.exists():
        sys.exit(f"{KEY} exists already; not replacing it")
    CONFIG.mkdir(mode=0o700, parents=True, exist_ok=True)
    os.umask(0o077)
    print("Choose a passphrase for the signing key. It is asked for every time you publish; there is no way to recover it.")
    passphrase = getpass.getpass("Passphrase: ")
    if len(passphrase) < 12:
        sys.exit("Use at least 12 characters: whoever gets the key file can try out passphrases as fast as their computer allows.")
    if getpass.getpass("Once more: ") != passphrase:
        sys.exit("Those were different. Nothing was made.")
    openssl("genpkey", "-algorithm", "ed25519", "-aes-256-cbc", "-out", KEY, passphrase=passphrase, option="-pass")
    PUB.write_bytes(openssl("pkey", "-in", KEY, "-pubout", passphrase=passphrase))
    write_header(public_key(passphrase))
    print(f"Made {KEY} and {HEADER}.\nNow flash the app over USB once: idf.py flash")


ENCRYPT_HINT = (
    "The signing key is not encrypted: anybody who can read the file can put programs on the Tab5. Encrypt it:\n"
    f"  cd {str(CONFIG).replace(str(pathlib.Path.home()), '~')}\n"
    f"  openssl pkey -in {KEY.name} -aes-256-cbc -out new.pem && mv new.pem {KEY.name}\n"
    "(it asks for the passphrase twice; publish.py then asks for it once the build has finished)"
)


def header_key():
    """The public key that main/update_key.h holds, read back from its C text."""
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})\b", HEADER.read_text()))


def signed_manifest(image, version, note, key=None, passphrase=None):
    """The manifest text for this image, with its signature as the last line.

    main/manifest.c reads exactly this format: change both together.
    """
    text = (
        f"tab5-cyberdeck-update 1\nversion {version}\nsize {len(image)}\n"
        f"sha256 {hashlib.sha256(image).hexdigest()}\nnote {note}\n"
    ).encode()
    tmp = CONFIG / "to-sign"
    tmp.write_bytes(text)  # openssl can't sign from a pipe with this kind of key
    try:
        sig = openssl("pkeyutl", "-sign", "-rawin", "-inkey", key or KEY, "-in", tmp, passphrase=passphrase)
    finally:
        tmp.unlink()
    return text + b"sig " + base64.b64encode(sig) + b"\n"


def git(*args):
    """Runs git in the project; its output, or None if it failed."""
    r = subprocess.run(["git", "-C", PROJECT, *args], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    return r.stdout.strip() if r.returncode == 0 else None


def commit_of_clean_tree():
    """The commit that is checked out, or exit: only what a commit contains is signed."""
    head = git("rev-parse", "HEAD")
    status = git("status", "--porcelain", "--untracked-files=no")  # files git doesn't know don't count: the build only takes listed ones
    if head is None or status is None:
        sys.exit("This is not a git checkout (or git doesn't work): no way to say what would be signed")
    if status:
        sys.exit("The git tree has changes that aren't committed. What the Tab5 runs should be what a commit contains:\n"
                 + status + "\nCommit them first.")
    return head


def ask_and_sign(image, version, note, expected_key):
    """Asks for the key's passphrase (now, after the build), signs, and checks the result against the key in the header."""
    passphrase = None
    for attempt in range(3):
        if encrypted():
            passphrase = getpass.getpass(f"Passphrase of the signing key ({KEY.name}): ")
        try:
            manifest = signed_manifest(image, version, note, passphrase=passphrase)
            if public_key(passphrase) != expected_key:
                sys.exit(f"{HEADER} belongs to another signing key: the Tab5 would refuse this update")
            break
        except subprocess.CalledProcessError:
            if not encrypted() or attempt == 2:
                sys.exit("The key could not be used (wrong passphrase?)")
            print("That did not work, try again.")
    if not PUB.exists():
        PUB.write_bytes(openssl("pkey", "-in", KEY, "-pubout", passphrase=passphrase))
    return manifest


def build(version):
    """Builds the app with this version compiled in; the image's bytes, or exit.

    `reconfigure` is needed because the version is read when CMake configures
    (CMakeLists.txt), and a plain build would keep the old one.
    """
    log = PROJECT / "build.log"
    env = dict(os.environ, TELPHER_VERSION=version)
    with log.open("w") as f:
        if subprocess.run(["idf.py", "-C", PROJECT, "reconfigure", "build"], env=env, stdout=f, stderr=f).returncode:
            print("\n".join(log.read_text().splitlines()[-30:]))
            sys.exit(f"The build failed (full log: {log})")
    image = (PROJECT / "build/telpher.bin").read_bytes()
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
    """Checks everything that can be checked before the build, builds, signs, and stores both files."""
    p = argparse.ArgumentParser(description="Publish a wireless update of Telpher.")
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
    commit = commit_of_clean_tree()
    if not encrypted():
        print(ENCRYPT_HINT, file=sys.stderr)
    if not HEADER.exists():
        if known_public_key() is None:
            sys.exit(f"{HEADER} is missing and the key is encrypted: it can only be rebuilt from {PUB}, which is missing too")
        write_header(known_public_key())
    known = known_public_key()
    if known is not None and header_key() != known:
        sys.exit(f"{HEADER} belongs to another signing key: the Tab5 would refuse this update")
    settings = CONFIG / "publish"
    if not a.to and not settings.exists():
        sys.exit(f"Where to? Put the arguments for ssh into {settings}, or use --to DIR")

    version = time.strftime("%Y%m%d.%H%M%S", time.gmtime())
    print(f"Building {version}...", flush=True)
    image = build(version)
    files = {"image": image, "manifest": ask_and_sign(image, version, a.note, header_key())}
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
    with LOG.open("a") as f:
        f.write(f"{version} {commit} {hashlib.sha256(image).hexdigest()} {a.note}\n")
    print(f"Published {version}, {len(image) / 1024:.0f} KB, from commit {commit[:12]} (clean tree). On the Tab5: update")


if __name__ == "__main__":
    main()
