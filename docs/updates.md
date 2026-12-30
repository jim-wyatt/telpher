# Updates over the network

The Tab5 can't compile itself, but it can install a version that was built
on your computer. You build and **sign** it there (a signature is a code that only
the holder of your private key can make), put three files on a server, and type `update`.
The files are the **image**, the program itself; the **manifest**, a small
signed text that says which version it is, how big, and its checksum; and **manifest2**, the same
text with a second signature added ([below](#the-second-signature)). The Tab5 reads `manifest2` and
checks both signatures; `manifest` is for versions from before the second one. The flash holds two copies of the program
([partitions.csv](../partitions.csv)): the one that runs downloads the other, then restarts
into it. The old version stays until the new one has proved itself (it is "on trial", below).

```text
your computer: build, sign  --ssh-->  server: three files  --ssh-->  Tab5: check, install, restart
```

Until you have made a signing key, updates are switched off and `update` says
`Updates are off: it was built without signing keys`. Everything about the keys is in
[getting-started.md](getting-started.md#7-the-update-key-recommended).

## Set it up once

You need a server that both your computer and the Tab5 can reach over SSH, with
the Tab5's public key (`key`) in its `~/.ssh/authorized_keys`
([how](using.md#log-in-with-a-key-no-password)). It can be the
same computer you build on. It only stores the three files; it needs no special software.
On your computer you need ESP-IDF activated (the script publishing runs `idf.py`),
Python 3, `openssl` 3.5 or later and an `ssh` command. Publishing has been used on Linux; on macOS it
should work, and on Windows use WSL.

1. `tools/publish.py --key` asks for a passphrase (at least 12 characters) and makes the two signing keys,
   `~/.config/tab5/cyberdeck-signing.pem` (Ed25519) and `cyberdeck-signing-pq.pem` (ML-DSA-65), both
   encrypted with it. Keep them private and **back up both**, and don't lose the passphrase: without them the
   Tab5 can only be updated over USB. The public halves go into `main/update_key.h` and
   `main/update_key_pq.h`, which git ignores. If you made your key with an older version of the script, see
   [below](#the-second-signature).
2. `idf.py flash` over USB, so that the Tab5 knows those public halves. Saved
   networks, hosts and keys stay.
3. Put the arguments `ssh` needs to reach your server into
   `~/.config/tab5/publish`, one line, for example `-i ~/.ssh/some-key me@pc.local`. It
   must log in without asking for anything (a key, no password). The files go into the folder
   `cyberdeck` in that account's home folder; the script makes it.
4. On the Tab5: `host add builds me@pc.local`, then `update from builds`. (`builds` is just a name you choose.
   It is the address the *Tab5* uses, which may differ from the one your computer uses.) Without
   `update from`, updates come from the host that `auto` connects to.

## Each time

On your computer, with ESP-IDF activated:

```bash
tools/publish.py "what is new"
```

The note is up to 80 plain characters; the Tab5 shows it. The script needs a **clean git tree** (commit your
changes first; files git doesn't know don't count), so that what the Tab5 runs is what a commit contains.
It also refuses an `sdkconfig` (the build's settings, which git ignores) that lacks a line of
`sdkconfig.defaults`: remove `sdkconfig`, and the build makes it anew.
It builds the firmware (the version is the UTC time, such as `20261218.204512`), then asks for the key's passphrase (only
after the build, so that nothing the build runs can see it; one passphrase for both keys), signs, checks
both signatures, and uploads the three files. It ends with
`Published <version>, <size> KB, from commit <hash> (clean tree). On the Tab5: update` and adds a line
to `~/.config/tab5/published.log`: the version, the commit, the SHA-256 of the image, of `sdkconfig` and of
`dependencies.lock`, the ESP-IDF version and the note. Then type `update` on the Tab5:
it prints `New version <version>, <size> KB: <your note>` and asks `Install it and restart? (yes/no)`.
The download is just under 3 MB; over Wi-Fi and WireGuard it takes about a minute and a half,
and Ctrl+C stops it without harm. When there is nothing new it says `That is the newest there is.`

To copy the files yourself, use `tools/publish.py --to DIR "what is new"` and
put `image`, `manifest2` and `manifest` into the folder `cyberdeck` in the home directory of
the account the Tab5 logs in to.

## The second signature

A large quantum computer, which does not exist today, could forge an Ed25519 signature. So every
update is also signed with ML-DSA-65, which such a computer is not known to break
([the design](design-update-pq.md)). `manifest2` is `manifest` byte for byte with that signature
added. **A Tab5 needs both:** it reads `manifest2` and `image`, and installs nothing if either signature
is missing or wrong. `info` on the Tab5 says so in the line `updates`. A version from before this still
reads `manifest` and checks Ed25519 alone; `publish.py` keeps writing that file, so such a Tab5
installs the newest version directly, however many it skipped.

If you have the first key only, `publish.py` stops before the build and says so, and `idf.py build` stops
with `main/update_key.h is there, but main/update_key_pq.h is not`. Then:

1. `tools/publish.py --key-pq` asks for the passphrase of the first key and makes the second under the
   same one. It needs `openssl` 3.5 or later. (A first key with no passphrase needs one before that; the
   script prints the `openssl` command that adds it.) Back up `cyberdeck-signing-pq.pem` with the first.
2. If the Tab5's key may run only one command on the server, add the `manifest2` case
   ([below](#if-the-tab5s-key-may-only-run-one-command)).
3. Publish as usual and type `update` on the Tab5. No USB is needed.
4. After that, publish and install **once more**, soon. The Tab5 keeps the version before in its other slot, and
   that one still checks a single signature: `update back` would return to it (it warns you). The second
   update puts a version there that checks both.

## What keeps it safe

- **Who is trusted.** Only your two signing keys. The server just stores the files:
  the manifest has the image's SHA-256 and two signatures, Ed25519 and ML-DSA-65, and the Tab5
  installs nothing that doesn't carry both, from your keys, or isn't newer than what it
  runs.
- **On trial.** The bootloader (the small program that starts the app) starts a new version once. It is kept when you
  type `update keep`, or by itself once both of these are true:
  - Wi-Fi, and the tunnel if you use one, have worked for ten seconds. With a
    passphrase, that is after you have typed it.
  - It has tried out the way the next update will come: logged in to the
    update server with the Tab5's key and fetched the signed manifest, as
    `update` does. Which version the manifest offers doesn't matter.

  While a version is on trial, `update` doesn't look for a newer one: it says that the version is on trial and what keeps it.

  If it crashes before that, the next start is the old version again; if the
  check hangs, nothing moving for a minute, it restarts into the old one. A
  slow check that keeps moving is no hang, however long it takes.

  The check runs at the console before anything else, also before `auto`
  connects. You see `Version ... is on trial: can it still fetch updates from
  builds?`, the usual `Connecting to ...` lines, and then one of:
  - `It can.` The version is kept.
  - `It can't. Going back to the version before, restarting...` Three times
    in about half a minute, the update server, after it had shown its known
    key, said that this version fails: it takes the Tab5's key but not its
    signature, or what it sent is not the signed manifest. The Tab5 restarts
    into the old version, which installs this one again only if you ask it to.
  - `It can't: the server has no manifest2. Going back to the version before,
    restarting...` The server has your genuine `manifest`, but not the file with
    both signatures, so this version could never update from it. Publish with
    the current `tools/publish.py`, or add the case
    [below](#if-the-tab5s-key-may-only-run-one-command), and `update` again.
  - `Could not try it out.` Nobody answered at the server's address, the
    network went away, the key exchange failed or the connection broke off,
    the server's identity is unknown or has changed, it wants a password or
    other answer (the check never asks anything), or the files aren't there.
    Then ten good seconds are enough, as before. The same holds when there is no update host to try
    (neither `update from` nor `auto`).

  Why a failed key exchange or a lost connection doesn't count: until the
  server has shown its key, anyone on the same network can make a connection
  fail, and could otherwise send every new version back. Two things follow.
  A new version whose key exchange is broken every time is kept after ten good
  seconds: if `update` then fails with it, `update back`. And the update server
  itself, or whoever has taken it over, can still send a new version back, by
  refusing the signature or serving a wrong manifest. It can't make the Tab5
  install anything, only keep the version before.

  While Wi-Fi or the tunnel are not up yet, the check waits for them for up to
  a minute and a half after the start; any key skips that, and the check runs
  before the next prompt instead.
- **Back.** `update back` returns to the version before this one. With a
  WireGuard preshared key (`vpn psk`), first check that the version before
  knows it: versions before `20261219.154216` (0.2.0 among them) don't. They
  start the tunnel without it, the hub refuses the handshake, and if the
  update server is reached through the tunnel, that version can't fetch an
  update either; it has no `vpn psk off`, so only USB would help. `update back`
  says so when the version before is one of them: answer `no`, type
  `vpn psk off`, remove `PresharedKey` from the Tab5's `[Peer]` on the hub,
  and go back then. The same holds for an older image installed over USB.
  It also warns when the version before checks one signature only
  ([above](#the-second-signature)).
- **USB.** The bootloader and the flash layout can only be changed over USB,
  which also remains the way out if everything else fails.

## If the Tab5's key may only run one command

(The names below come from the project's first name, cyberdeck. They stay, so
that servers and Tab5s already set up keep working.)

With `command="..."` in `authorized_keys`, that command has to answer three
requests. When `$SSH_ORIGINAL_COMMAND` is exactly
`cyberdeck-update manifest`, `cyberdeck-update manifest2` or `cyberdeck-update image`, print the file
`cyberdeck/manifest`, `cyberdeck/manifest2` or `cyberdeck/image`:

```sh
case "$SSH_ORIGINAL_COMMAND" in
    "cyberdeck-update manifest") exec cat ~/cyberdeck/manifest ;;
    "cyberdeck-update manifest2") exec cat ~/cyberdeck/manifest2 ;;
    "cyberdeck-update image") exec cat ~/cyberdeck/image ;;
esac
```

The Tab5 asks for `manifest2`; versions from before the second signature ask for `manifest`, and so does a
new version on trial that finds no `manifest2`, to tell whether only that is missing. An ordinary account needs
nothing of the kind.
