#!/usr/bin/env python3
"""Build Telpher, sign it, and upload it for the Tab5's `update` command.

    tools/publish.py "what is new"            to the server in the settings file
    tools/publish.py --to DIR "what is new"   into a folder on this computer
    tools/publish.py --key                    make the two signing keys (once)
    tools/publish.py --key-pq                 add the second to a setup that has only the first

Run it in a shell where `idf.py` works.

Settings file: ~/.config/tab5/publish, one line: the arguments for ssh, e.g.
    -i ~/.ssh/some-key user@host
The files go into cyberdeck/ in that user's home folder (the project's first
name, which Tab5s already in use look for).

The signing keys are ~/.config/tab5/cyberdeck-signing.pem (Ed25519) and
cyberdeck-signing-pq.pem (ML-DSA-65). Whoever has them can put any program on
the Tab5: they never leave this computer, and new ones are encrypted with a
passphrase, the same for both. That is asked for once the build has finished, so
that nothing the build runs (CMake, Python, every tool and library it pulls in)
can see it. Their public halves are written to main/update_key.h and
main/update_key_pq.h for the app, so a new key only takes effect once the app
has been flashed over USB.

Only a clean git tree is signed: what is on the Tab5 must be what a commit
contains. The commit is printed, and added to ~/.config/tab5/published.log with
the SHA-256 of the image, of sdkconfig and of dependencies.lock, and the ESP-IDF
version.

sdkconfig, the build's settings, is not in git: ESP-IDF makes it from
sdkconfig.defaults only when it is missing, and later changes there don't reach
it. So publish.py refuses an sdkconfig that doesn't carry out every line of it.

How it fits: this runs on your computer, never on the Tab5. The Tab5's
`update` command (main/update.c) fetches `manifest` and `image` over SSH, main/manifest.c
checks the manifest's signature against main/update_key.h, and only then is the
image written to flash. docs/updates.md describes the whole way from the
user's side, test/update.sh checks the Tab5's half on the PC.

A signature is a proof, made with the private key, that the manifest is exactly
what was signed. Anybody with the public half can check it, nobody without the
private key can make one. The manifest carries the image's SHA-256, so signing
the manifest also covers the image. There are two (docs/design-update-pq.md):
Ed25519, the `sig` line of `manifest`, and ML-DSA-65, which a quantum computer
is not known to break. `manifest2` is `manifest` byte for byte with the ML-DSA
signature of all of it added, raw. The firmware does not check that one yet.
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
import tempfile
import time

PROJECT = pathlib.Path(__file__).resolve().parent.parent
HEADER = PROJECT / "main/update_key.h"
CONFIG = pathlib.Path.home() / ".config/tab5"
KEY = CONFIG / "cyberdeck-signing.pem"
PUB = CONFIG / "cyberdeck-signing.pub"  # its public half: to check the header before a build, without the passphrase
HEADER_PQ = PROJECT / "main/update_key_pq.h"
KEY_PQ = CONFIG / "cyberdeck-signing-pq.pem"
PUB_PQ = CONFIG / "cyberdeck-signing-pq.pub"
# ML-DSA-65's sizes (FIPS 204), and the context string: a signature made for
# anything else never counts here
PQ_KEY_BYTES = 1952
PQ_SIG_BYTES = 3309
PQ_CONTEXT = "telpher-update-pq-1"
LOG = CONFIG / "published.log"
SDKCONFIG = PROJECT / "sdkconfig"
DEFAULTS = PROJECT / "sdkconfig.defaults"
LOCK = PROJECT / "dependencies.lock"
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


def public_der(key, passphrase=None):
    """The public half of a private key file, as DER; needs the passphrase if the key is encrypted."""
    return openssl("pkey", "-in", key, "-pubout", "-outform", "DER", passphrase=passphrase)


def public_key(passphrase=None):
    """The 32 bytes of the Ed25519 key's public half."""
    return public_der(KEY, passphrase)[-32:]  # the key is the end of it


def known_public_key(pq=False):
    """A public key (pq: the ML-DSA one) without the passphrase, if there is a way to: None otherwise."""
    key, pub, size = (KEY_PQ, PUB_PQ, PQ_KEY_BYTES) if pq else (KEY, PUB, 32)
    if pub.exists():
        return openssl("pkey", "-pubin", "-in", pub, "-pubout", "-outform", "DER")[-size:]
    return None if encrypted(key) else public_der(key)[-size:]


def c_bytes(data):
    """data as the lines of a C array, 16 to a line."""
    return ",\n    ".join(", ".join(f"0x{b:02x}" for b in data[i : i + 16]) for i in range(0, len(data), 16))


def write_header(key=None):
    """Writes main/update_key.h, which compiles the public key into the app."""
    key = key or public_key()
    HEADER.write_text(
        "// The public half of the key that signs updates, made by `tools/publish.py --key`.\n"
        "// Not a secret: it can only check signatures. To publish updates of your own,\n"
        "// make your own key and flash the app once over USB.\n"
        "#pragma once\n\n#include <stdint.h>\n\n"
        "static const uint8_t UPDATE_KEY[32] = {\n    " + c_bytes(key) + ",\n};\n"
    )
    HEADER.chmod(0o644)


def write_header_pq(key):
    """Writes main/update_key_pq.h, the same for the ML-DSA-65 public key."""
    HEADER_PQ.write_text(
        "// The public half of the ML-DSA-65 key that signs updates a second time, made\n"
        "// by `tools/publish.py --key` or `--key-pq`. Not a secret: it can only check\n"
        "// signatures.\n"
        "#pragma once\n\n#include <stdint.h>\n\n"
        f"static const uint8_t UPDATE_KEY_PQ[{PQ_KEY_BYTES}] = {{\n    " + c_bytes(key) + ",\n};\n"
    )
    HEADER_PQ.chmod(0o644)


def require_mldsa():
    """Exits unless this computer's openssl can do ML-DSA-65."""
    try:
        if b"ML-DSA-65" in openssl("list", "-signature-algorithms"):
            return
    except subprocess.CalledProcessError:
        pass  # an openssl so old, or so different, that it can't even list them
    version = openssl("version").decode(errors="replace").strip()
    sys.exit(f"This openssl ({version}) has no ML-DSA-65, which the second update signature needs: "
             "install OpenSSL 3.5 or later.")


def make_pq_key(passphrase):
    """Makes the ML-DSA-65 key, its public half, and main/update_key_pq.h. The caller has checked that there is none."""
    openssl("genpkey", "-algorithm", "ML-DSA-65", "-aes-256-cbc", "-out", KEY_PQ, passphrase=passphrase, option="-pass")
    PUB_PQ.write_bytes(openssl("pkey", "-in", KEY_PQ, "-pubout", passphrase=passphrase))
    write_header_pq(public_der(KEY_PQ, passphrase)[-PQ_KEY_BYTES:])


def make_key():
    """Makes both signing keys (--key), their public halves and headers. Never replaces one."""
    if KEY.exists():
        sys.exit(f"{KEY} exists already; not replacing it" + ("" if KEY_PQ.exists() else
                 ". To add the second (ML-DSA) key: tools/publish.py --key-pq"))
    if KEY_PQ.exists():
        sys.exit(f"{KEY_PQ} exists already; not replacing it. Its partner {KEY.name} is missing: put it back from your backup.")
    require_mldsa()
    CONFIG.mkdir(mode=0o700, parents=True, exist_ok=True)
    os.umask(0o077)
    print("Choose a passphrase for the signing keys. It is asked for every time you publish; there is no way to recover it.")
    passphrase = getpass.getpass("Passphrase: ")
    if len(passphrase) < 12:
        sys.exit("Use at least 12 characters: whoever gets the key file can try out passphrases as fast as their computer allows.")
    if getpass.getpass("Once more: ") != passphrase:
        sys.exit("Those were different. Nothing was made.")
    openssl("genpkey", "-algorithm", "ed25519", "-aes-256-cbc", "-out", KEY, passphrase=passphrase, option="-pass")
    PUB.write_bytes(openssl("pkey", "-in", KEY, "-pubout", passphrase=passphrase))
    write_header(public_key(passphrase))
    make_pq_key(passphrase)
    print(f"Made {KEY}, {KEY_PQ}, {HEADER} and {HEADER_PQ}.\nNow flash the app over USB once: idf.py flash")


ENCRYPT_HINT = (
    "The signing key is not encrypted: anybody who can read the file can put programs on the Tab5. Encrypt it:\n"
    f"  cd {str(CONFIG).replace(str(pathlib.Path.home()), '~')}\n"
    f"  openssl pkey -in {KEY.name} -aes-256-cbc -out new.pem && mv new.pem {KEY.name}\n"
    "(it asks for the passphrase twice; publish.py then asks for it once the build has finished)"
)


def make_key_pq():
    """Adds the ML-DSA-65 key (--key-pq) to a setup with the Ed25519 one, under the same passphrase. Never replaces one."""
    if not KEY.exists():
        sys.exit("No signing key yet: tools/publish.py --key makes both")
    if KEY_PQ.exists():
        sys.exit(f"{KEY_PQ} exists already; not replacing it")
    require_mldsa()
    if not encrypted():
        sys.exit(f"Both keys get one passphrase, and the first has none yet. {ENCRYPT_HINT}\nThen run --key-pq again.")
    os.umask(0o077)
    for attempt in range(3):
        passphrase = getpass.getpass(f"Passphrase of the signing key ({KEY.name}): ")
        try:
            public_key(passphrase)  # does it open the key that is there?
            break
        except subprocess.CalledProcessError:
            if attempt == 2:
                sys.exit("The key could not be opened (wrong passphrase?). Nothing was made.")
            print("That did not work, try again.")
    make_pq_key(passphrase)
    print(f"Made {KEY_PQ} and {HEADER_PQ}, with the same passphrase.\nBack it up with {KEY.name}. Then publish as usual.")


def header_key(header=None):
    """The public key that main/update_key.h (or header) holds, read back from its C text."""
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})\b", (header or HEADER).read_text()))


def signed_manifest(image, version, note, key=None, passphrase=None):
    """The manifest text for this image, with its signature as the last line.

    main/manifest.c reads exactly this format: change both together. Tab5s in use
    depend on it, so it doesn't change at all; what is new goes into manifest2.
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


def signed_manifest2(manifest, key=None, passphrase=None):
    """manifest2: the manifest byte for byte, then its raw ML-DSA-65 signature (plain ML-DSA, with PQ_CONTEXT)."""
    with tempfile.TemporaryDirectory(dir=CONFIG) as d:
        tmp = pathlib.Path(d) / "to-sign"
        tmp.write_bytes(manifest)
        sig = openssl("pkeyutl", "-sign", "-rawin", "-inkey", key or KEY_PQ, "-pkeyopt", f"context-string:{PQ_CONTEXT}",
                      "-in", tmp, passphrase=passphrase)
    if len(sig) != PQ_SIG_BYTES:
        sys.exit(f"The ML-DSA signature has {len(sig)} bytes, not {PQ_SIG_BYTES}: is {KEY_PQ.name} an ML-DSA-65 key?")
    return manifest + sig


def signature_valid(public, message, sig, context=None):
    """True if openssl accepts sig over message with this public key (DER)."""
    with tempfile.TemporaryDirectory(dir=CONFIG) as d:
        for name, data in (("pub", public), ("message", message), ("sig", sig)):
            (pathlib.Path(d) / name).write_bytes(data)
        opt = ["-pkeyopt", f"context-string:{context}"] if context else []
        return subprocess.run(["openssl", "pkeyutl", "-verify", "-rawin", "-pubin", "-inkey", f"{d}/pub", *opt,
                               "-in", f"{d}/message", "-sigfile", f"{d}/sig"],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0


def check_signatures(manifest, manifest2, public, public_pq):
    """Exits unless both signatures are good, checked as a reader of the two files would."""
    text, _, line = manifest.rpartition(b"\nsig ")
    try:
        sig = base64.b64decode(line.strip(), validate=True)
    except ValueError:
        sig = b""  # damaged: no signature at all
    if not signature_valid(public, text + b"\n", sig):
        sys.exit("The Ed25519 signature just made doesn't check out: nothing was published")
    n = len(manifest)
    if (manifest2[:n] != manifest or len(manifest2) != n + PQ_SIG_BYTES
            or not signature_valid(public_pq, manifest, manifest2[n:], PQ_CONTEXT)):
        sys.exit("The ML-DSA signature just made doesn't check out: nothing was published")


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


def sdkconfig_differences(defaults, sdkconfig):
    """The lines of sdkconfig.defaults (its text) that sdkconfig (its text) doesn't carry out.

    `CONFIG_X=value` must be in sdkconfig just so; `# CONFIG_X is not set` must not
    be set there. An option that ESP-IDF no longer has, or whose conditions are
    not met, is missing from sdkconfig and so shows up here too.
    """
    have = {}
    for line in sdkconfig.splitlines():
        name, eq, value = line.strip().partition("=")
        if name.startswith("CONFIG_") and eq:
            have[name] = value
    wrong = []
    for line in defaults.splitlines():
        line = line.strip()
        unset = re.fullmatch(r"# (CONFIG_\w+) is not set", line)
        name, eq, value = line.partition("=")
        if (unset and unset[1] in have) or (name.startswith("CONFIG_") and eq and have.get(name) != value):
            wrong.append(line)
    return wrong


def check_sdkconfig():
    """Exits unless sdkconfig carries out every line of sdkconfig.defaults.

    Its age says nothing: switching branches touches sdkconfig.defaults without changing it.

    Without sdkconfig there is nothing to check yet: the build makes it from sdkconfig.defaults.
    """
    if not SDKCONFIG.exists():
        return
    fresh = "Remove sdkconfig and run publish.py again: the build then makes it anew from sdkconfig.defaults."
    wrong = sdkconfig_differences(DEFAULTS.read_text(), SDKCONFIG.read_text())
    if wrong:
        sys.exit("sdkconfig doesn't have these lines of sdkconfig.defaults:\n  " + "\n  ".join(wrong) + "\n"
                 + fresh + " If they are still missing then, ESP-IDF no longer has those options"
                 " or doesn't allow those values: fix sdkconfig.defaults.")


def idf_version(image):
    """The ESP-IDF version the image was built with, from its app description (esp_app_desc_t)."""
    return image[144:176].split(b"\0")[0].decode(errors="replace")  # after version, project name, time and date


def ask_and_sign(image, version, note, expected_key, expected_key_pq):
    """Asks for the passphrase (now, after the build), signs, and checks the result against the keys in the headers.

    Returns manifest and manifest2.
    """
    passphrase = None
    locked = encrypted() or encrypted(KEY_PQ)
    for attempt in range(3):
        if locked:
            passphrase = getpass.getpass("Passphrase of the signing keys: ")
        try:
            public = public_der(KEY, passphrase)
            public_pq = public_der(KEY_PQ, passphrase)
            break
        except subprocess.CalledProcessError:
            if not locked or attempt == 2:
                sys.exit(f"The keys could not be used (wrong passphrase? {KEY.name} and {KEY_PQ.name} must have the same one)")
            print("That did not work, try again.")
    if public[-32:] != expected_key:
        sys.exit(f"{HEADER} belongs to another signing key: the Tab5 would refuse this update")
    if public_pq[-PQ_KEY_BYTES:] != expected_key_pq:
        sys.exit(f"{HEADER_PQ} belongs to another signing key than {KEY_PQ}: the Tab5 would refuse this update")
    manifest = signed_manifest(image, version, note, passphrase=passphrase)
    manifest2 = signed_manifest2(manifest, passphrase=passphrase)
    check_signatures(manifest, manifest2, public, public_pq)
    for key, pub in ((KEY, PUB), (KEY_PQ, PUB_PQ)):
        if not pub.exists():
            pub.write_bytes(openssl("pkey", "-in", key, "-pubout", passphrase=passphrase))
    return manifest, manifest2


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


# All files are uploaded first, and only replace the old ones if they arrived
# complete: after a broken connection `cat` sees an ordinary end of file.
# `manifest` is switched right after `image`, with nothing between them that could
# fail: it is what Tab5s in use read.
STORE = 'umask 077; mkdir -p cyberdeck && cat > cyberdeck/{0}.new && [ "$(wc -c < cyberdeck/{0}.new)" -eq {1} ]'
SWITCH = "cd cyberdeck && mv image.new image && mv manifest.new manifest && mv manifest2.new manifest2"


def main():
    """Checks everything that can be checked before the build, builds, signs, and stores the three files."""
    p = argparse.ArgumentParser(description="Publish a wireless update of Telpher.")
    keys = p.add_mutually_exclusive_group()
    keys.add_argument("--key", action="store_true", help="make the two signing keys")
    keys.add_argument("--key-pq", action="store_true", help="add the ML-DSA key to a setup that has only the Ed25519 one")
    p.add_argument("--to", metavar="DIR", help="write into this folder instead of uploading")
    p.add_argument("note", nargs="?", help="what is new, shown on the Tab5 (80 characters)")
    a = p.parse_args()
    if a.key:
        return make_key()
    if a.key_pq:
        return make_key_pq()
    if not a.note or len(a.note) > 80 or not a.note.isascii() or not a.note.isprintable():
        p.error("say what is new, in up to 80 plain characters")
    if not KEY.exists():
        sys.exit("No signing key yet: tools/publish.py --key")
    if not KEY_PQ.exists():
        sys.exit("Updates now carry a second signature, and there is no key for it yet: tools/publish.py --key-pq")
    require_mldsa()
    commit = commit_of_clean_tree()
    check_sdkconfig()
    if not encrypted():
        print(ENCRYPT_HINT, file=sys.stderr)
    for pq, header, write, pub in ((False, HEADER, write_header, PUB), (True, HEADER_PQ, write_header_pq, PUB_PQ)):
        known = known_public_key(pq)
        if not header.exists():
            if known is None:
                sys.exit(f"{header} is missing and the key is encrypted: it can only be rebuilt from {pub}, which is missing too")
            write(known)
        if known is not None and header_key(header) != known:
            sys.exit(f"{header} belongs to another signing key: the Tab5 would refuse this update")
    settings = CONFIG / "publish"
    if not a.to and not settings.exists():
        sys.exit(f"Where to? Put the arguments for ssh into {settings}, or use --to DIR")

    version = time.strftime("%Y%m%d.%H%M%S", time.gmtime())
    print(f"Building {version}...", flush=True)
    image = build(version)
    check_sdkconfig()  # again, as the build left it: an option of sdkconfig.defaults that ESP-IDF dropped shows only now
    built = {"sdkconfig": hashlib.sha256(SDKCONFIG.read_bytes()).hexdigest(), "lock": hashlib.sha256(LOCK.read_bytes()).hexdigest()}
    manifest, manifest2 = ask_and_sign(image, version, a.note, header_key(), header_key(HEADER_PQ))
    files = {"image": image, "manifest2": manifest2, "manifest": manifest}
    if a.to:
        out = pathlib.Path(a.to)
        out.mkdir(parents=True, exist_ok=True)
        for name, data in files.items():
            (out / f"{name}.new").write_bytes(data)
        for name in ("image", "manifest", "manifest2"):  # as in SWITCH
            (out / f"{name}.new").replace(out / name)
    else:
        ssh = ["ssh", "-o", "BatchMode=yes"] + [os.path.expanduser(x) for x in shlex.split(settings.read_text())]
        for name, data in files.items():
            subprocess.run([*ssh, STORE.format(name, len(data))], input=data, check=True)
        subprocess.run([*ssh, SWITCH], check=True)
    # The next build over USB gets a version of its own again
    (PROJECT / "CMakeLists.txt").touch()
    with LOG.open("a") as f:
        f.write(f"{version} {commit} {hashlib.sha256(image).hexdigest()} sdkconfig={built['sdkconfig']} "
                f"lock={built['lock']} idf={idf_version(image)} {a.note}\n")
    print(f"Published {version}, {len(image) / 1024:.0f} KB, from commit {commit[:12]} (clean tree). On the Tab5: update")


if __name__ == "__main__":
    main()
