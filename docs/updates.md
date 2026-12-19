# Updates over the network

The Tab5 can't compile itself, but it can install a version that was built
on your computer. You build and **sign** it there (a signature is a short code that only
the holder of your private key can make), put two files on a server, and type `update`.
The two files are the **image**, the program itself, and the **manifest**, a small
signed text that says which version it is, how big, and its checksum. The flash holds two copies of the program
([partitions.csv](../partitions.csv)): the one that runs downloads the other, then restarts
into it. The old version stays until the new one has proved itself (it is "on trial", below).

```text
your computer: build, sign  --ssh-->  server: two files  --ssh-->  Tab5: check, install, restart
```

Until you have made a signing key, updates are switched off and `update` says
`Updates are off: it was built without a signing key`. Everything about the key is in
[getting-started.md](getting-started.md#7-the-update-key-recommended).

## Set it up once

You need a server that both your computer and the Tab5 can reach over SSH, with
the Tab5's public key (`key`) in its `~/.ssh/authorized_keys`
([how](using.md#log-in-with-a-key-no-password)). It can be the
same computer you build on. It only stores the two files; it needs no special software.
On your computer you need ESP-IDF activated (the script publishing runs `idf.py`),
Python 3, `openssl` 3 and an `ssh` command. Publishing has been used on Linux; on macOS it
should work, and on Windows use WSL.

1. `tools/publish.py --key` asks for a passphrase (at least 12 characters) and makes the signing key,
   `~/.config/tab5/cyberdeck-signing.pem`, encrypted with it. Keep it private and **back it up**,
   and don't lose the passphrase: without them the Tab5 can only be updated over USB. The public half goes into
   `main/update_key.h`, which git ignores. (A key made by an older version of the script has no
   passphrase; the script prints the one `openssl` command that adds it.)
2. `idf.py flash` over USB, so that the Tab5 knows that public half. Saved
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
after the build, so that nothing the build runs can see it), signs, and uploads both files. It ends with
`Published <version>, <size> KB, from commit <hash> (clean tree). On the Tab5: update` and adds a line
to `~/.config/tab5/published.log`: the version, the commit, the SHA-256 of the image, of `sdkconfig` and of
`dependencies.lock`, the ESP-IDF version and the note. Then type `update` on the Tab5:
it prints `New version <version>, <size> KB: <your note>` and asks `Install it and restart? (yes/no)`.
The download is just under 3 MB; over Wi-Fi and WireGuard it takes about a minute and a half,
and Ctrl+C stops it without harm. When there is nothing new it says `That is the newest there is.`

To copy the files yourself, use `tools/publish.py --to DIR "what is new"` and
put `manifest` and `image` into the folder `cyberdeck` in the home directory of
the account the Tab5 logs in to.

## What keeps it safe

- **Who is trusted.** Only your signing key. The server just stores the files:
  the manifest has an Ed25519 signature and the image's SHA-256, and the Tab5
  installs nothing that isn't signed with your key or isn't newer than what it
  runs.
- **On trial.** The bootloader (the small program that starts the app) starts a new version once. It is kept when you
  type `update keep`, or by itself once both of these are true:
  - Wi-Fi, and the tunnel if you use one, have worked for ten seconds. With a
    passphrase, that is after you have typed it.
  - It has tried out the way the next update will come: logged in to the
    update server with the Tab5's key and fetched the signed manifest, as
    `update` does. Which version the manifest offers doesn't matter.

  While a version is on trial, `update` doesn't look for a newer one: it says that the version is on trial and what keeps it.

  If it crashes before that, the next start is the old version again; if one
  attempt of the check hangs for three minutes, it restarts into the old one.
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
- **USB.** The bootloader and the flash layout can only be changed over USB,
  which also remains the way out if everything else fails.

## If the Tab5's key may only run one command

(The names below come from the project's first name, cyberdeck. They stay, so
that servers and Tab5s already set up keep working.)

With `command="..."` in `authorized_keys`, that command has to answer two
requests itself. When `$SSH_ORIGINAL_COMMAND` is exactly
`cyberdeck-update manifest` or `cyberdeck-update image`, print the file
`cyberdeck/manifest` or `cyberdeck/image`:

```sh
case "$SSH_ORIGINAL_COMMAND" in
    "cyberdeck-update manifest") exec cat ~/cyberdeck/manifest ;;
    "cyberdeck-update image") exec cat ~/cyberdeck/image ;;
esac
```

An ordinary account needs nothing of the kind.
