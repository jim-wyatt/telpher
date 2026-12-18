# Updates over the network

The app can't compile itself, but it can install a version that was built
elsewhere. The flash holds two copies of it ([partitions.csv](../partitions.csv)):
the one that runs downloads the other, then restarts into it. The old version
stays until the new one has proved itself.

```text
your computer: build, sign  --ssh-->  server: two files  --ssh-->  Tab5: check, install, restart
```

Until you have made a signing key, updates are switched off and `update` says so.

## Set it up once

You need a server that both your computer and the Tab5 can reach over SSH, with
the Tab5's public key (`key`) in its `~/.ssh/authorized_keys`. It can be the
same computer you build on. Have ESP-IDF loaded (`. ~/esp/esp-idf/export.sh`).

1. `tools/publish.py --key` makes the signing key,
   `~/.config/tab5/cyberdeck-signing.pem`. Keep it private and **back it up**:
   without it the Tab5 can only be updated over USB. The public half goes into
   `main/update_key.h`, which git ignores.
2. `idf.py flash` over USB, so that the Tab5 knows that public half. Saved
   networks, hosts and keys stay.
3. Put the arguments `ssh` needs to reach your server into
   `~/.config/tab5/publish`, for example `-i ~/.ssh/some-key user@server`. It
   must log in without asking for anything.
4. On the Tab5: `host add hub user@server`, then `update from hub`.

## Each time

On your computer:

```bash
tools/publish.py "what is new"
```

Then type `update` on the Tab5. The download is just under 3 MB; over Wi-Fi and
WireGuard it takes about a minute and a half.

To copy the files yourself, use `tools/publish.py --to DIR "what is new"` and
put `manifest` and `image` into the folder `cyberdeck` in the home directory of
the account the Tab5 logs in to.

## What keeps it safe

- **Who is trusted.** Only your signing key. The server just stores the files:
  the manifest has an Ed25519 signature and the image's SHA-256, and the Tab5
  installs nothing that isn't signed with your key or isn't newer than what it
  runs.
- **On trial.** The bootloader starts a new version once. It is kept when you
  type `update keep`, or by itself once both of these are true:
  - Wi-Fi, and the tunnel if you use one, have worked for ten seconds. With a
    passphrase, that is after you have typed it.
  - It has tried out the way the next update will come: logged in to the
    update server with the Tab5's key and fetched the signed manifest, as
    `update` does. Which version the manifest offers doesn't matter.

  If it crashes before that, the next start is the old version again; if one
  attempt of the check hangs for three minutes, it restarts into the old one.

  The check runs at the console before anything else, also before `auto`
  connects. You see `Version ... is on trial: can it still fetch updates from
  hub?`, the usual `Connecting to ...` lines, and then one of:
  - `It can.` The version is kept.
  - `It can't. Going back to the version before, restarting...` The server
    answered three times in about half a minute, and each time something on
    the Tab5's side failed: the key exchange, the signature of its key, the
    connection, or what came was not the signed manifest. The Tab5 restarts
    into the old version, which installs this one again only if you ask it to.
  - `Could not try it out.` Nobody answered at the server's address, the
    network went away, the server's identity is unknown or has changed, it
    wants a password or other answer (the check never asks anything), or the
    files aren't there. Then ten good seconds are enough, as before.

  While Wi-Fi or the tunnel are not up yet, the check waits for them for up to
  a minute and a half after the start; any key skips that, and the check runs
  before the next prompt instead.
- **Back.** `update back` returns to the version before this one.
- **USB.** The bootloader and the flash layout can only be changed over USB,
  which also remains the way out if everything else fails.

## If the Tab5's key may only run one command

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
