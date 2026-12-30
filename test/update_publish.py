"""The publishing half of an update, run by test/update.sh: tools/publish.py makes
throw-away keys, signs, and stores `manifest` and `manifest2`.

    HOME=DIR/home python3 test/update_publish.py TOOLS DIR

Nothing is built and no server is contacted: the build is a stand-in, and `ssh`
is a script that runs the server's commands in a folder under DIR. What is left
in DIR/out, test/update.sh then checks again with openssl and main/manifest.c.
"""
import contextlib
import getpass
import io
import os
import pathlib
import secrets
import shutil
import stat
import subprocess
import sys

tools, b = sys.argv[1], pathlib.Path(sys.argv[2])
if pathlib.Path.home() != b / "home":
    sys.exit("HOME must be the test's own folder: a real key may be in yours")
sys.path.insert(0, tools)
import publish  # noqa: E402  (found through TOOLS)

if publish.CONFIG != b / "home/.config/tab5":
    sys.exit("publish.py's settings folder is not the test's own")

proj, out, server = b / "proj", b / "out", b / "server"
for d in (proj / "main", server, b / "bin", b / "old-openssl"):
    d.mkdir(parents=True)
publish.PROJECT = proj
publish.HEADER, publish.HEADER_PQ = proj / "main/update_key.h", proj / "main/update_key_pq.h"
publish.SDKCONFIG, publish.DEFAULTS, publish.LOCK = proj / "sdkconfig", proj / "sdkconfig.defaults", proj / "dependencies.lock"
for f in (publish.SDKCONFIG, publish.DEFAULTS, publish.LOCK):
    f.write_text("CONFIG_A=y\n")
KEY, KEY_PQ, PUB, PUB_PQ = publish.KEY, publish.KEY_PQ, publish.PUB, publish.PUB_PQ
HEADER, HEADER_PQ = publish.HEADER, publish.HEADER_PQ

failed = 0


def check(what, ok):
    global failed
    print(f"{'ok  ' if ok else 'FAIL'} {what}")
    failed += not ok


# What is typed at the passphrase prompts, and what happens in which order
typed, events = [], []


def fake_getpass(prompt=""):
    events.append("asked")
    return typed.pop(0)


getpass.getpass = fake_getpass

# Every command publish.py starts, to look for the passphrase in it
commands = []
real_run = subprocess.run


def spy_run(args, *a, **kw):
    commands.append(f"{args} {kw.get('env')}")
    return real_run(args, *a, **kw)


subprocess.run = spy_run

image = bytes((i * 7 + i // 251) & 255 for i in range(5000))


def fake_build(version):
    events.append("built")
    return image


publish.build = fake_build
publish.commit_of_clean_tree = lambda: "0" * 40
publish.time.strftime = lambda *a: "20261218.204512"


def run(*args, answers=()):
    """publish.py with these arguments and answers; its refusal, or None."""
    typed[:] = answers
    events.clear()
    sys.argv = ["publish.py", *args]
    said = io.StringIO()
    try:
        with contextlib.redirect_stdout(said), contextlib.redirect_stderr(said):
            publish.main()
    except SystemExit as e:
        return str(e)
    return None


def publish_to(folder, *answers):
    return run("--to", str(folder), "fix the status bar", answers=answers)


def files(folder):
    return {f.name: f.read_bytes() for f in folder.iterdir() if f.is_file()} if folder.exists() else {}


def keep():
    return {f: f.read_bytes() for f in (KEY, KEY_PQ, PUB, PUB_PQ, HEADER, HEADER_PQ) if f.exists()}


def put_back(saved):
    for f in (KEY, KEY_PQ, PUB, PUB_PQ, HEADER, HEADER_PQ):
        f.unlink(missing_ok=True)
    for f, data in saved.items():
        f.write_bytes(data)


passphrase, wrong = secrets.token_hex(12), secrets.token_hex(12)
path = os.environ["PATH"]


@contextlib.contextmanager
def old_openssl():
    """An openssl without ML-DSA, as 3.0 is."""
    shim = b / "old-openssl/openssl"
    real = shutil.which("openssl")
    shim.write_text(f'#!/bin/sh\ncase "$1" in\nlist) echo ED25519 ;;\nversion) echo OpenSSL 3.0.13 ;;\n*) exec {real} "$@" ;;\nesac\n')
    shim.chmod(0o755)
    os.environ["PATH"] = f"{shim.parent}:{path}"
    try:
        yield
    finally:
        os.environ["PATH"] = path


def mode(f):
    return stat.S_IMODE(f.stat().st_mode)


# --- the keys ---
with old_openssl():
    why = run("--key", answers=[passphrase, passphrase])
check("--key, openssl without ML-DSA: says 3.5, makes nothing", why and "3.5" in why and "ML-DSA-65" in why and not keep())
check("--key, a short passphrase: nothing made", run("--key", answers=["short"]) and not keep())
check("--key, two passphrases that differ: nothing made", run("--key", answers=[passphrase, wrong]) and not keep())
os.umask(0o022)
check("--key: made", run("--key", answers=[passphrase, passphrase]) is None)
os.umask(0o022)
check("both keys and their public halves, in the settings folder", sorted(f.name for f in publish.CONFIG.iterdir()) == [
    "cyberdeck-signing-pq.pem", "cyberdeck-signing-pq.pub", "cyberdeck-signing.pem", "cyberdeck-signing.pub"])
check("only their owner can read them", all(mode(f) == 0o600 for f in (KEY, KEY_PQ, PUB, PUB_PQ)) and mode(publish.CONFIG) == 0o700)
check("both keys are encrypted", publish.encrypted(KEY) and publish.encrypted(KEY_PQ))
check("both headers hold their key's public half",
      publish.header_key(HEADER) == publish.public_der(KEY, passphrase)[-32:]
      and publish.header_key(HEADER_PQ) == publish.public_der(KEY_PQ, passphrase)[-1952:]
      and len(publish.header_key(HEADER_PQ)) == 1952 and "UPDATE_KEY_PQ[1952]" in HEADER_PQ.read_text()
      and mode(HEADER) == mode(HEADER_PQ) == 0o644)
made = keep()
check("--key again: refused, nothing replaced", "not replacing" in run("--key", answers=[wrong, wrong]) and keep() == made)
check("--key-pq with both there: refused, nothing replaced", "not replacing" in run("--key-pq", answers=[passphrase]) and keep() == made)

# A setup from before: the Ed25519 key only
for f in (KEY_PQ, PUB_PQ, HEADER_PQ):
    f.unlink()
old = keep()
why = publish_to(out, passphrase)
check("publishing without the second key: names --key-pq, before the build and the question",
      why and "--key-pq" in why and not events and not out.exists())
check("--key with only the first key: names --key-pq", "--key-pq" in run("--key") and keep() == old)
with old_openssl():
    why = run("--key-pq", answers=[passphrase])
check("--key-pq, openssl without ML-DSA: says 3.5", why and "3.5" in why and keep() == old)
check("--key-pq, the wrong passphrase three times: nothing made", run("--key-pq", answers=[wrong] * 3) and keep() == old and not typed)
check("--key-pq, wrong and then right: made", run("--key-pq", answers=[wrong, passphrase]) is None and KEY_PQ.exists())
check("it left the first key alone", all(f.read_bytes() == data for f, data in old.items()))
check("the second key has the same passphrase", publish.public_der(KEY_PQ, passphrase)[-1952:] == publish.header_key(HEADER_PQ))
made = keep()

KEY.unlink()
check("--key with only the second key there: refused", "not replacing" in run("--key") and not KEY.exists())
put_back(made)
subprocess.run(["openssl", "pkey", "-in", KEY, "-passin", "stdin", "-out", KEY], input=passphrase.encode(), check=True)
KEY_PQ.unlink()
check("--key-pq while the first key has no passphrase: says to encrypt it", "-aes-256-cbc" in run("--key-pq") and not KEY_PQ.exists())
KEY.unlink()
check("--key-pq with no key at all: names --key", "--key " in run("--key-pq") + " ")
put_back(made)

# --- publishing into a folder ---
check("published", publish_to(out, passphrase) is None)
check("the passphrase is asked once, after the build", events == ["built", "asked"])
published = files(out)
check("the three files, nothing left over", sorted(published) == ["image", "manifest", "manifest2"] and published["image"] == image)
public, public_pq = publish.public_der(KEY, passphrase), publish.public_der(KEY_PQ, passphrase)
manifest, manifest2 = published["manifest"], published["manifest2"]
check("manifest is what signed_manifest() makes, as before",
      manifest == publish.signed_manifest(image, "20261218.204512", "fix the status bar", passphrase=passphrase))
check("manifest2 is manifest and 3309 bytes more", manifest2[:len(manifest)] == manifest and len(manifest2) == len(manifest) + 3309)


def refused(*args):
    try:
        publish.check_signatures(*args)
    except SystemExit:
        return True
    return False


def flip(data, i):
    return data[:i] + bytes([data[i] ^ 1]) + data[i + 1 :]


check("its own check takes the genuine pair", not refused(manifest, manifest2, public, public_pq))
check("it refuses a changed Ed25519 signature or text",
      refused(flip(manifest, 40), manifest2, public, public_pq)
      and refused(flip(manifest, len(manifest) - 10), manifest2, public, public_pq))
check("it refuses an Ed25519 signature that isn't base64",
      refused(manifest[:-10] + b"@" + manifest[-9:], manifest2, public, public_pq))
check("it refuses manifest2 with a changed bit, a byte less or more, or another manifest in front",
      refused(manifest, flip(manifest2, len(manifest2) - 1), public, public_pq) and refused(manifest, manifest2[:-1], public, public_pq)
      and refused(manifest, manifest2 + b"x", public, public_pq) and refused(manifest, flip(manifest2, 3), public, public_pq))

# A wrong passphrase is asked again, and nothing else happens twice
shutil.rmtree(out)
check("a wrong passphrase: asked again", publish_to(out, wrong, passphrase) is None and events == ["built", "asked", "asked"])
shutil.rmtree(out)
why = publish_to(out, wrong, wrong, wrong)
check("wrong three times: nothing published", why and not out.exists())

# Keys and headers that don't belong together
subprocess.run(["openssl", "genpkey", "-algorithm", "ed25519", "-out", b / "other"], check=True)
subprocess.run(["openssl", "genpkey", "-algorithm", "ML-DSA-65", "-out", b / "other-pq"], check=True)
others = (publish.public_der(b / "other")[-32:], publish.public_der(b / "other-pq")[-1952:])
# For test/update_test.c: this update, its Ed25519 signature from the other key, the ML-DSA one from ours
forged = publish.signed_manifest(image, "20261218.204512", "fix the status bar", b / "other")
(b / "forged2").write_bytes(publish.signed_manifest2(forged, passphrase=passphrase))
for name, header, write, pub, other in (("update_key.h", HEADER, publish.write_header, PUB, others[0]),
                                        ("update_key_pq.h", HEADER_PQ, publish.write_header_pq, PUB_PQ, others[1])):
    write(other)
    why = publish_to(out, passphrase)
    check(f"{name} of another key: refused before the build", why and name in why and not events and not out.exists())
    pub.unlink()
    why = publish_to(out, passphrase)
    check("the same without the .pub file: refused after the passphrase, nothing published",
          why and name in why and events == ["built", "asked"] and not out.exists())
    header.unlink()
    why = publish_to(out, passphrase)
    check(f"{name} and its .pub file missing: refused before the build", why and name in why and not events)
    put_back(made)
    header.unlink()
    check(f"{name} missing: written again from the .pub file", publish_to(out, passphrase) is None and header.read_bytes() == made[header])
    shutil.rmtree(out)

# The second key under a passphrase of its own
subprocess.run(["openssl", "pkey", "-in", KEY_PQ, "-passin", "stdin", "-aes-256-cbc", "-passout", "env:P", "-out", KEY_PQ],
               input=passphrase.encode(), env=dict(os.environ, P=wrong), check=True)
why = publish_to(out, passphrase, passphrase, passphrase)
check("two passphrases: refused, and says they must be the same", why and "same one" in why and not out.exists())
put_back(made)

# A signature that doesn't check out must not be published
real_signed_manifest2 = publish.signed_manifest2
publish.signed_manifest2 = lambda *a, **kw: flip(real_signed_manifest2(*a, **kw), 2000)
why = publish_to(out, passphrase)
check("a bad manifest2: nothing published", why and "nothing was published" in why and not out.exists())
publish.signed_manifest2 = real_signed_manifest2

# --- publishing over ssh: the script below is the server ---
ssh = b / "bin/ssh"
ssh.write_text(f"""#!/bin/sh
for command; do :; done
cd '{server}' || exit 1
case "$command" in
*"${{BREAK:-nothing}} ]"*) head -c 100 | sh -c "$command" ;; # the connection broke off
*) exec sh -c "$command" ;;
esac
""")
ssh.chmod(0o755)
os.environ["PATH"] = f"{ssh.parent}:{path}"
if shutil.which("ssh") != str(ssh):
    sys.exit("`ssh` is not the test's stand-in: nothing may reach a real server")
(publish.CONFIG / "publish").write_text("nobody@invalid.invalid\n")
folder = server / "cyberdeck"


def over_ssh():
    try:
        return run("fix the status bar", answers=[passphrase])
    except subprocess.CalledProcessError as e:
        return str(e)


def before():
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir()
    for name in ("image", "manifest", "manifest2"):
        (folder / name).write_text(f"old {name}")
    return files(folder)


before()
check("over ssh: published", over_ssh() is None)
got = files(folder)
check("over ssh: the three files, nothing left over",
      sorted(got) == ["image", "manifest", "manifest2"] and got["image"] == image
      and got["manifest2"][:len(got["manifest"])] == got["manifest"] and len(got["manifest2"]) == len(got["manifest"]) + 3309)
for name in ("image", "manifest2", "manifest"):
    old = before()
    os.environ["BREAK"] = f"-eq {len(got[name])}"  # only that file's command ends so
    why = over_ssh()
    now = files(folder)
    check(f"the connection breaks while {name} goes up: the old files stay", why and all(now[n] == old[n] for n in old))
del os.environ["BREAK"]
before()
(folder / "manifest2").unlink()
(folder / "manifest2/manifest2.new").mkdir(parents=True)  # so that the last mv fails
why = over_ssh()
check("manifest2 can't be replaced: manifest and image, what older Tab5s read, still belong together",
      why and files(folder)["image"] == image and files(folder)["manifest"] == got["manifest"])
os.environ["PATH"] = path

check("the passphrase is in no command line", commands and not any(passphrase in c for c in commands))
check("the passphrase is in no file", not any(passphrase.encode() in f.read_bytes() for f in b.rglob("*") if f.is_file()))

# For test/update.sh: a fresh publish, and the raw public key for main/manifest.c
check("published once more", publish_to(out, passphrase) is None)
(b / "pub").write_bytes(publish.header_key(HEADER))
shutil.copy(PUB_PQ, b / "pub-pq")
print(f"{failed} FAILED" if failed else "all passed")
sys.exit(failed != 0)
