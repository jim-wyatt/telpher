#!/usr/bin/env bash
# Test main/ssh.c on the PC: key, password and keyboard-interactive login (also with hostile
# prompts, from test/ssh_server.c), host key checks, ciphers and MACs, resizing, commands, a refused signature,
# a flood of channels nobody asked for, the end of a long output, error output sent apart,
# push-to-talk (a second channel for the sound, meta+k on the terminal's).
# Needs libsodium (after a build), sshd and libssh's headers. Without installing them system-wide:
#   apt-get download openssh-server libssh-dev; for d in *.deb; do dpkg -x $d DIR; done
#   DEBROOT=DIR test/ssh.sh
# The parts (functions below) run at the same time; test/ssh.sh PART... runs only those:
#   sessions silence hosts login talk
# They use the ports 2299 to 2303 of 127.0.0.1, or five from PORT on.
# How: test/ssh_test.c runs the real main/ssh.c on the PC. For the key login a real OpenSSH
# server (sshd) runs as you, on 127.0.0.1 only, with a throw-away host key; for what sshd can't
# do, test/ssh_server.c plays the server. run() takes ANSWERS, KEYS and a command (see
# ssh_test.c); check() looks for a text in the output, never() for one that must not be there.
# "result N" is what ssh_run() returned: 0 ended, 1 lost, 2 refused, 3 failed, 4 unreachable,
# 5 signature refused (ssh_result_t in main/app.h). Lines starting with '|' are the screen.
# shellcheck disable=SC2016 # the commands in single quotes are meant for the server's shell
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; l="$here/.."; root="${DEBROOT:-}"; b="$(mktemp -d)"
USER="${USER:-$(id -un)}"   # unset in a container
na="$l/managed_components/esphome__libsodium"
jobs=()
trap 'kill "${jobs[@]}" 2>/dev/null || true; wait 2>/dev/null || true; rm -rf "$b"' EXIT
gcc -O1 -g -w -DLOGIN_S=3 -I"$l/main" -I"$l/components/libvterm/include" -I"$l/components/libvterm/src" -I"$root/usr/include" \
    -DQUIET_S=3 -I"$na/port_include" -I"$na/port_include/sodium" -I"$na/libsodium/src/libsodium/include" -I"$na/libsodium/src/libsodium/include/sodium" \
    "$here/ssh_test.c" "$l"/main/{ssh,term,vault,talk}.c "$l"/components/libvterm/src/*.c -l:libssh.so.4 -l:libsodium.so.23 -lpthread -Wl,--wrap=close -o "$b/t" &
# The same client and our own server again, with the sanitizers: for what servers send us
gcc -O1 -g -w -DLOGIN_S=3 -fsanitize=address,undefined -fno-sanitize-recover=undefined -I"$l/main" -I"$l/components/libvterm/include" -I"$l/components/libvterm/src" -I"$root/usr/include" \
    -DQUIET_S=3 -I"$na/port_include" -I"$na/port_include/sodium" -I"$na/libsodium/src/libsodium/include" -I"$na/libsodium/src/libsodium/include/sodium" \
    "$here/ssh_test.c" "$l"/main/{ssh,term,vault,talk}.c "$l"/components/libvterm/src/*.c -l:libssh.so.4 -l:libsodium.so.23 -lpthread -Wl,--wrap=close -o "$b/ta" &
gcc -O1 -g -Wall -Wno-deprecated-declarations -fsanitize=address,undefined -I"$root/usr/include" "$here/ssh_server.c" -l:libssh.so.4 -o "$b/srv" &
for i in 1 2 3; do wait "%$i"; done
mkdir -m700 "$b/set"; export SETTINGS="$b/set"
ssh-keygen -q -t ed25519 -N "" -f "$b/host1"; ssh-keygen -q -t ed25519 -N "" -f "$b/host2"
"$b/t" key | grep -ao 'ssh-ed25519 .* tab5' > "$b/auth"; chmod 600 "$b/auth"
server() { # host key file [more sshd_config lines]
    kill "$(cat "$b/pid" 2>/dev/null)" 2>/dev/null || true
    cat > "$b/conf" <<C
Port ${PORT:-2299}
ListenAddress 127.0.0.1
HostKey $1
PidFile $b/pid
AuthorizedKeysFile $b/auth
PasswordAuthentication no
KbdInteractiveAuthentication no
UsePAM no
StrictModes no
SshdSessionPath $root/usr/lib/openssh/sshd-session
SshdAuthPath $root/usr/lib/openssh/sshd-auth
${2:-}
C
    "$root/usr/sbin/sshd" -f "$b/conf" -E "$b/log"; sleep 0.5
}
run() { timeout 30 "$b/t" run "$USER" "${PORT:-2299}" "$@" 2>&1 | sed 's/\x1b\[[0-9;]*m//g'; }
check() { if grep -aq "^\[LEAK" <<<"$3"; then echo "FAIL $1: a session left a file open"; grep -a "^\[LEAK" <<<"$3"; exit 1; fi
    if grep -aq "^\[CLOSED TWICE" <<<"$3"; then echo "FAIL $1: a socket was closed twice"; grep -a "^\[CLOSED TWICE" <<<"$3"; exit 1; fi
    if grep -aq -- "$2" <<<"$3"; then echo "ok   $1"; else echo "FAIL $1"; echo "$3" | grep -av "^\[20" | head -60; tail -5 "$b/log"; exit 1; fi; }
never() { if grep -aqF -- "$1" <<<"$2"; then echo "FAIL this must not happen: $1"; echo "$2" | grep -av "^\[20" | head -40; exit 1; fi; }
same() { if [[ "$2" == "$3" ]]; then echo "ok   $1"; else echo "FAIL $1: '$2'"; exit 1; fi; } # what, is, should be
# The parts. They don't depend on each other: each runs in a process of its own, at the same
# time as the others, with its own folder ($b), settings and port, because most of the time here is
# waiting (20 silent seconds, say). What a part's tests change stays in that part.
sessions() {
server "$b/host1"
o=$(run "no" "" "echo hi");                       check "unknown server: asks, 'no' stops" "result 2" "$o"; never "|hi" "$o"
o=$(run "yes" "" 'echo "$TERM $(stty size)"');    check "key login, terminal type and size" "|xterm-256color 29 106" "$o"
o=$(run "" $'~%~stty size\n~exit\n' "");          check "login shell; new size after a font change" "|22 80" "$o"
o=$(run "" $'~sleep 60\n~^c~echo back$((1+1))\n~exit\n' ""); check "Ctrl+C reaches the other side" "|back2" "$o"
o=$(run "" $'~vi -u NONE\n~~!' "");               check "disconnect key, leaves the full-screen program" "result 0" "$o"
o=$(run "" "" 'seq 1 200000 | tail -c 1300000');  check "1.3 MB of output arrives complete" "|200000" "$o"
o=$(run "" "" "exit 0");                          check "ends normally" "result 0" "$o"
o=$(run "" "" "exit 1");                          check "ends with an error: worth retrying" "result 3" "$o"
for sig in HUP TERM KILL; do
    o=$(run "" "" "kill -$sig \$\$");           check "killed by SIG$sig: worth retrying" "result 3" "$o"
done
tm="tmux -L tab5test-$$ -f /dev/null"
if command -v tmux >/dev/null; then                # as on a server with a permanent session
    $tm new-session -d -s x; o=$(run "" '~~' "(sleep 2; $tm detach-client -s x) & $tm attach -t x"); check "tmux: you detach" "result 0" "$o"
    o=$(run "" '~~' "(sleep 2; $tm kill-server) & $tm attach -t x"); check "tmux: its server goes away" "result 3" "$o"
    o=$(run "" "" "$tm attach -t x");             check "tmux: not started yet" "result 3" "$o"
fi
}

silence() { # servers that say nothing for long, and downloads
server "$b/host1"
o=$(run "yes" "" "echo hi");                      check "a server we know from here on" "|hi" "$o"
o=$(run "" "" "sleep 8; echo still here");        check "quiet for longer than the keepalive: stays" "|still here" "$o"
o=$(run "" "" 'p=$PPID; (sleep 1; kill -STOP $p; sleep 20; kill -CONT $p) >/dev/null 2>&1 & sleep 60')
check "server hangs: noticed, worth retrying" "result 1" "$o"
fetch() { timeout 30 "$b/t" fetch "$USER" "${PORT:-2299}" "$1" "${KEYS:--}" "$2" 2>&1; }
head -c 3000000 /dev/urandom > "$b/blob"          # every byte value, also the ones a terminal would change
sum=$(python3 -c 'import sys
s = 0
for c in open(sys.argv[1], "rb").read(): s = (s * 31 + c) & 0xffffffff
print(f"{s:08x}")' "$b/blob")
o=$(fetch 9999999 "cat $b/blob");                 check "fetch: 3 MB of data arrive unchanged" "fetch 1, 3000000 bytes, sum $sum" "$o"
o=$(fetch 9999999 "cat $b/nothing");              check "fetch: a command that fails" "fetch 0, 0 bytes" "$o"; check "  says that the command failed" "result 3" "$o"
# The trial of a new version (update.c) sees a hang only when no step got somewhere for a while:
# name, connection, key exchange, each login step, the channel, the command, the end.
steps=$(sed -n 's/^\[progress \([0-9]*\)\]$/\1/p' <<<"$o")
if [ "${steps:-0}" -ge 9 ]; then echo "ok   fetch: $steps steps counted as progress"; else echo "FAIL fetch: only '${steps}' steps counted as progress"; exit 1; fi
o=$(fetch 9999999 "cat $b/blob; exit 3");         check "fetch: fails after sending everything" "fetch 0, 3000000" "$o"
o=$(fetch 100000 "cat $b/blob");                  check "fetch: stops when told to" "fetch 0, 1" "$o"
t0=$SECONDS; o=$(KEYS='~^c' fetch 9999999 "sleep 20; cat $b/blob")
check "fetch: Ctrl+C stops a download that hangs" "result 3" "$o"; never "3000000 bytes" "$o"
if [ $((SECONDS - t0)) -le 6 ]; then echo "ok   fetch: stopped in $((SECONDS - t0)) s"; else echo "FAIL fetch: Ctrl+C took $((SECONDS - t0)) s"; exit 1; fi
t0=$SECONDS; o=$(fetch 9999999 "echo start; sleep 28; echo late")
check "fetch: 20 silent seconds end it" "The server stopped answering." "$o"; check "  as lost, worth trying again" "result 1" "$o"
check "  with what came before the silence" "fetch 0, 6 bytes" "$o"
if [ $((SECONDS - t0)) -le 25 ]; then echo "ok   fetch: gave up after $((SECONDS - t0)) s"; else echo "FAIL fetch: took $((SECONDS - t0)) s to give up"; exit 1; fi
}

hosts() { # known and pinned server keys, algorithms, servers that break off
server "$b/host1"
o=$(run "yes" "" "echo hi");                      check "a server we know from here on" "|hi" "$o"
# The known key is saved with its name. An entry without one (from an older version)
# counts and gets it; another server's entry in the same slot is not used or replaced.
kh=("$b"/set/sshhosts.*); me="127.0.0.1:${PORT:-2299}"; saved=$(cat "${kh[0]}")
same "known key: saved with its name" "${#kh[@]} ${saved:0:7} ${saved#* }" "1 SHA256: $me"
printf '%s' "${saved%% *}" > "${kh[0]}"
o=$(run "" "" "echo hi");                         check "known key without a name: counts" "|hi" "$o"; never "Trust it" "$o"
same "  and gets its name" "$(cat "${kh[0]}")" "$saved"
printf '%s other.example:22' "${saved%% *}" > "${kh[0]}"
o=$(run "no" "" "echo hi");                       check "another server's entry in the slot: not used" "Trust it" "$o"; never "|hi" "$o"
o=$(run "yes" "" "echo hi");                      check "  nor replaced" "other.example:22 has its place" "$o"; check "  but this time connects" "|hi" "$o"
same "  the entry is unchanged" "$(cat "${kh[0]}")" "${saved%% *} other.example:22"
printf '%s' "$saved" > "${kh[0]}"
# Keys locked (Ctrl+C at the passphrase question; a lock that can't be read counts as locked too):
# a yes counts this once, but nothing is saved for the owner to trust later.
rm "${kh[0]}"; printf 'locked' > "$b/set/vault.lock"
o=$(run "yes" "" "echo hi");                      check "keys locked, new server: asks" "Trust it" "$o"; check "  says it isn't saved" "Not saved, because the keys are locked" "$o"
same "  and saves nothing" "$(ls "$b"/set/sshhosts.* 2>/dev/null)" ""
printf '%s' "${saved%% *}" > "${kh[0]}"
o=$(run "" "" "echo hi");                         never "Trust it" "$o"; same "keys locked, known key without a name: left as it is" "$(cat "${kh[0]}")" "${saved%% *}"
rm "$b/set/vault.lock"; printf '%s' "$saved" > "${kh[0]}"
mv "$b/auth" "$b/auth.ok"; : > "$b/auth"          # the server doesn't know our key, and takes no passwords
o=$(run "" "" "echo hi");                         check "key not accepted: refused, not worth retrying" "result 2" "$o"; never "|hi" "$o"
mv "$b/auth.ok" "$b/auth"
server "$b/host2"
o=$(run "yes" "" "echo hi");                      check "changed host key: refused" "KEY HAS CHANGED" "$o"; never "|hi" "$o"
# A pinned key: no question, nothing else accepted, and only its type offered (no falling back to another key)
pt=$("$b/t" pin 127.0.0.1 "${PORT:-2299}" ssh-ed25519 "$(cut -d' ' -f2 "$b/host1.pub")")
check "pin: saved" "Pinned: 127.0.0.1" "$pt"
o=$(run "" "" "echo pinned-ok");                  check "pinned: another key is refused" "NOT THE PINNED KEY" "$o"; never "|pinned-ok" "$o"; never "Trust it" "$o"
server "$b/host1"
o=$(run "" "" "echo pinned-ok");                  check "pinned: the right key connects without a question" "|pinned-ok" "$o"; never "Trust it" "$o"
ssh-keygen -q -t ecdsa -N "" -f "$b/host3"; server "$b/host3"
o=$(run "yes" "" "echo hi");                      check "pinned Ed25519, server offers only ECDSA: refused" "result" "$o"; never "|hi" "$o"; never "Trust it" "$o"
server "$b/host1"
fp=$(ssh-keygen -l -E sha256 -f "$b/host1.pub" | cut -d' ' -f2)
pt=$("$b/t" pin 127.0.0.1 "${PORT:-2299}" ssh-ed25519 "$fp");  check "pin by fingerprint" "$fp" "$pt"
o=$(run "" "" "echo pinned-ok");                  check "pinned by fingerprint: connects" "|pinned-ok" "$o"
pt=$("$b/t" pin 127.0.0.1 "${PORT:-2299}" ssh-ed25519 "SHA256:short" || true); check "pin: a bad fingerprint is refused" "is not a ssh-ed25519 key" "$pt"
pt=$("$b/t" pin 127.0.0.1 "${PORT:-2299}" ssh-ed25519 "${fp%?}-" || true); check "pin: the right length, but a sign base64 hasn't, is refused" "is not a ssh-ed25519 key" "$pt"
pt=$("$b/t" pin 127.0.0.1 "${PORT:-2299}" ssh-ed25519 "not+a+key" || true); check "pin: a key that isn't one is refused" "is not a ssh-ed25519 key" "$pt"
pt=$("$b/t" pin 127.0.0.1 "${PORT:-2299}" ssh-dss "$fp" || true); check "pin: an unknown type is refused" "Unknown key type" "$pt"
pt=$("$b/t" unpin 127.0.0.1 "${PORT:-2299}");     check "unpin: removed" "\[removal 0\]" "$pt"
pt=$("$b/t" unpin 127.0.0.1 "${PORT:-2299}");     check "unpin again: there is none" "\[removal 1\]" "$pt"
server "$b/host2"
o=$(run "yes" "" "echo hi");                      check "unpinned: the saved key counts again" "KEY HAS CHANGED" "$o"
# Another server's pin or known key in the same slot (a name made to have the same hash):
# not used, not replaced, not removed. A real collision can't be made here, so it is written by hand.
slot=${kh[0]##*.}; pins="$b/set/sshpins.$slot"; fp2=$(ssh-keygen -l -E sha256 -f "$b/host2.pub" | cut -d' ' -f2)
printf 'ssh-ed25519 %s other.example:22' "$fp2" > "$pins"
o=$(run "yes" "" "echo hi");                      check "another server's pin in the slot: not used" "KEY HAS CHANGED" "$o"; never "|hi" "$o"
pt=$("$b/t" pin 127.0.0.1 "${PORT:-2299}" ssh-ed25519 "$fp2" || true)
check "  pin refuses to replace it" "Not changed: the pin of other.example:22" "$pt"; never "Pinned:" "$pt"
pt=$("$b/t" unpin 127.0.0.1 "${PORT:-2299}")
same "  unpin refuses to remove it" "$(cat "$pins")" "ssh-ed25519 $fp2 other.example:22"
check "  ... says whose it is" "Not changed: the pin of other.example:22" "$pt"; check "  ... and that it stays" "\[removal 2\]" "$pt"
printf 'ssh-ed25519 %s' "$fp2" > "$pins"         # a pin without a name counts as this server's
o=$(run "" "" "echo pinned-ok");                  check "a pin without a name: counts" "|pinned-ok" "$o"; never "Trust it" "$o"
rm "$pins"; printf '%s other.example:22' "${saved%% *}" > "${kh[0]}"
pt=$("$b/t" forget 127.0.0.1 "${PORT:-2299}")
same "forget-host leaves another server's known key alone" "$(cat "${kh[0]}" 2>&1)" "${saved%% *} other.example:22"
check "  ... says whose it is" "Not changed: the known key of other.example:22" "$pt"; check "  ... and that it stays" "\[removal 2\]" "$pt"
printf '%s' "$saved" > "${kh[0]}"; pt=$("$b/t" forget 127.0.0.1 "${PORT:-2299}")
same "  and removes its own" "$(ls "${kh[0]}" 2>/dev/null)" ""; check "  ... and says so" "\[removal 0\]" "$pt"
pt=$("$b/t" forget 127.0.0.1 "${PORT:-2299}");    check "  then there is none" "\[removal 1\]" "$pt"
printf '%s' "$saved" > "${kh[0]}"
# Ciphers and MACs: each one we offer works, and a server that has none of them is refused
# (CBC, SHA-1; aes192-ctr, which libssh would offer by default).
for c in chacha20-poly1305@openssh.com aes256-gcm@openssh.com aes128-gcm@openssh.com aes256-ctr aes128-ctr; do
    server "$b/host1" "Ciphers $c"; o=$(run "" "" "echo cipher-ok"); check "cipher $c: connects" "|cipher-ok" "$o"
done
for m in hmac-sha2-256-etm@openssh.com hmac-sha2-512-etm@openssh.com hmac-sha2-256 hmac-sha2-512; do
    server "$b/host1" $'Ciphers aes128-ctr\nMACs '"$m"; o=$(run "" "" "echo mac-ok"); check "MAC $m: connects" "|mac-ok" "$o"
done
for c in aes192-ctr aes128-cbc aes256-cbc 3des-cbc; do
    server "$b/host1" "Ciphers $c"; o=$(run "" "" "echo cipher-ok")
    check "server with only $c: refused" "no match for method encryption" "$o"; never "|cipher-ok" "$o"
done
for m in hmac-sha1 hmac-sha1-etm@openssh.com umac-128-etm@openssh.com hmac-md5; do
    server "$b/host1" $'Ciphers aes128-ctr\nMACs '"$m"; o=$(run "" "" "echo mac-ok")
    check "server with only $m: refused" "no match for method mac" "$o"; never "|mac-ok" "$o"
done
# Key exchanges: each one we offer works (ML-KEM only where the PC's libssh has it), P-256 is not offered.
for k in curve25519-sha256 curve25519-sha256@libssh.org ecdh-sha2-nistp384; do
    server "$b/host1" "KexAlgorithms $k"; o=$(run "" "" "echo kex-ok"); check "key exchange $k: connects" "|kex-ok" "$o"
done
for k in ecdh-sha2-nistp256 diffie-hellman-group18-sha512; do
    server "$b/host1" "KexAlgorithms $k"; o=$(run "" "" "echo kex-ok")
    check "server with only $k: refused" "no match for method kex" "$o"; never "|kex-ok" "$o"
done
server "$b/host1"
# host known: one line per known key and pin. What is in flash could have been changed by
# whoever had the Tab5: escape codes, a name too long, no space at all are shown harmlessly.
mkdir "$b/none"; o=$(SETTINGS="$b/none" "$b/ta" known 2>&1); check "host known: nothing saved yet" "|  none yet" "$o"
"$b/t" pin 127.0.0.1 "${PORT:-2299}" ssh-ed25519 "$fp" >/dev/null
o=$("$b/ta" known 2>&1)
check "host known: a known key, with its host:port" "|  $me  *${saved%% *}$" "$o"
check "  a pin, marked" "|  $me  *$fp  pinned$" "$o"
x300=$(printf 'x%.0s' {1..300})
printf '\033[2J\033]0;owned\007SHA256:evil \033[31m%s' "$x300" > "$b/set/sshhosts.hostile1"
printf 'SHA256:nospace\033[2J' > "$b/set/sshhosts.hostile2"
printf 'ssh-ed25519\033[2J' > "$b/set/sshpins.hostile3"
printf 'ssh-ed25519 SHA256:old' > "$b/set/sshpins.old"
o=$("$b/ta" known 2>&1)
check "  escape codes in a name are shown, not done" "|  ?\[31mxxxx" "$o"
check "  and in a fingerprint" "?\[2J?]0;owned?SHA256:evil$" "$o"
check "  a value without a space" "|  (saved before names were kept)  SHA256:nospace?\[2J$" "$o"
check "  a pin without one" "|  (saved before names were kept)  ssh-ed25519?\[2J  pinned$" "$o"
check "  a pin saved before names were kept" "|  (saved before names were kept)  SHA256:old  pinned$" "$o"
check "  the screen was not cleared" "|Server keys this Tab5 knows:" "$o"; check "  the others are still there" "|  $me  *$fp  pinned$" "$o"
for e in $'\e[2J' $'\e]0;' $'\e[31m' $'\a' "${x300:0:200}"; do never "$e" "$o"; done
rm "$b"/set/sshhosts.hostile* "$b"/set/sshpins.hostile3 "$b/set/sshpins.old"; "$b/t" unpin 127.0.0.1 "${PORT:-2299}"
kill "$(cat "$b/pid")"; sleep 0.3
o=$(run "" "" "echo hi");                         check "no server: says so, worth retrying" "result 4" "$o"
python3 -c 'import socket, sys
s = socket.create_server(("127.0.0.1", int(sys.argv[1]))); s.accept()[0].close()' "${PORT:-2299}" &
sleep 0.5; o=$(run "" "" "echo hi");              check "closed before the greeting: as if no server" "result 4" "$o"; wait
# A server that resets the connection in the middle of the key exchange: libssh
# closes the socket itself then, and it must not be closed a second time (check()
# fails on that). Timing decides where exactly it happens, so several tries.
python3 - "${PORT:-2299}" <<'P' &
import socket, struct, sys
s = socket.create_server(("127.0.0.1", int(sys.argv[1])))
for _ in range(5):
    c = s.accept()[0]
    c.sendall(b"SSH-2.0-OpenSSH_9.6\r\n")
    c.recv(4096)
    c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    c.close()
P
sleep 0.5
for i in 1 2 3 4 5; do o=$(run "" "" "echo hi"); check "reset during the key exchange ($i): socket closed once" "result" "$o"; done; wait
# Someone on the way to the server, who sends escape codes instead of a greeting
python3 - "${PORT:-2299}" <<'P' &
import socket, struct, sys
s = socket.create_server(("127.0.0.1", int(sys.argv[1]))); c = s.accept()[0]
c.sendall(b"SSH-2.0-x\r\n"); c.recv(4096)
text = b"\x1b[?1049h\x1b[31mtrust me\x07"
p = b"\x01" + struct.pack(">I", 2) + struct.pack(">I", len(text)) + text + struct.pack(">I", 0)
pad = 8 - (len(p) + 5) % 8 + 8
c.sendall(struct.pack(">IB", len(p) + pad + 1, pad) + p + bytes(pad)); c.recv(4096)
P
sleep 0.5; o=$(timeout 30 "$b/t" run "$USER" "${PORT:-2299}" "" "" "" 2>&1)
check "a stranger's message is shown" "trust me" "$o"; never $'\x1b[?1049h' "$o"; echo "ok   without its escape codes"
check "  a key exchange that fails: lost (not our fault), worth retrying" "result 1," "$o"
wait $!
}

login() { # passwords and prompts, from our own server
# Password and keyboard-interactive: OpenSSH can't check a password without root, and its prompts
# are fixed, so our own server (test/ssh_server.c) takes the other side. It accepts "correct-horse-test".
P2=$PORT; pw="correct-horse-test"
srv() { # mode
    local old; old=$(cat "$b/spid" 2>/dev/null || true)
    # gone before the new one starts, or the check below may reach the old one
    if [ -n "$old" ]; then kill "$old" 2>/dev/null || true; wait "$old" 2>/dev/null || true; fi
    "$b/srv" "$P2" "$b/host1" "$1" "$b/auth" 2>"$b/slog" & echo $! >"$b/spid"
    for _ in $(seq 50); do (exec 3<>/dev/tcp/127.0.0.1/"$P2") 2>/dev/null && return; sleep 0.1; done
}
runs() { SSHLOG=1 timeout 40 "${BIN:-$b/ta}" run "$USER" "$P2" "$@" 2>&1 | sed 's/\x1b\[[0-9;]*m//g'; }
clean() { never "ERROR: AddressSanitizer" "$1"; never "runtime error" "$1"; never "CONTROL IN PROMPT" "$1"
          never "[TYPED SECRET LEFT IN THE KEY QUEUE]" "$1"
          never "$pw" "$1"; never "wrong-guess" "$1"; never "$pw" "$(cat "$b/slog")"; }
for mode in password kbd; do
    srv $mode; n="$mode login"
    o=$(runs "yes|$pw" "" "echo hi");             check "$n: right password" "|greeting from the test server" "$o"; clean "$o"
    check "$n: the password is asked hidden" "password: (hidden)\|Password: (hidden)" "$o"
    o=$(runs "yes|wrong-guess" "" "echo hi");     check "$n: wrong password is refused" "Not logged in" "$o"; never "|greeting" "$o"; clean "$o"
    check "$n: ... and says so" "Permission denied" "$o"
    o=$(runs "yes|wrong-guess|wrong-guess|wrong-guess|wrong-guess|wrong-guess" "" "echo hi")
    check "$n: gives up after three wrong ones" "asked 3," "$o"; clean "$o"
    o=$(runs "yes|wrong-guess|$pw" "" "echo hi"); check "$n: wrong, then right" "|greeting from the test server" "$o"; clean "$o"
    o=$(runs "yes" "" "echo hi");                 check "$n: Ctrl+C at the prompt" "(no answer)" "$o"; check "$n: ... ends the login" "Not logged in" "$o"; never "|greeting" "$o"
    never "[HALF-TYPED SECRET" "$o"; never "[TYPED SECRET LEFT IN THE KEY QUEUE]" "$o"; echo "ok   $n: ... and what was typed is wiped"
done
srv keypass
o=$(runs "yes|$pw" "" "echo hi");                 check "key, then password" "|greeting from the test server" "$o"; clean "$o"
check "key, then password: asked only for the password" "asked 2," "$o"
o=$(runs "yes|wrong-guess" "" "echo hi");         check "key, then a wrong password" "Not logged in" "$o"; never "|greeting" "$o"; clean "$o"
o=$(runs "yes" "" "echo hi");                     check "key, then Ctrl+C at the password" "(no answer)" "$o"; never "|greeting" "$o"
never "[HALF-TYPED SECRET" "$o"; never "[TYPED SECRET LEFT IN THE KEY QUEUE]" "$o"; echo "ok   key, then Ctrl+C at the password: what was typed is wiped"
# Hostile prompts: nothing in them may act on our screen, however many or long. The sanitizers watch for overflows.
for mode in hostile long empty forever; do
    srv $mode
    o=$(runs "*yes" "" "echo hi");                check "$mode prompts: login ends" "Not logged in" "$o"; clean "$o"
    check "$mode prompts: the screen still shows the end" "|Not logged in" "$o"; never "|greeting" "$o"
    if [ $mode = hostile ]; then # what is shown instead of the codes: if one had worked, its text would be gone
        check "hostile prompts: clear screen shown as text" '^|?\[2J?\[Hcleared:' "$o"
        check "hostile prompts: clipboard write (OSC 52) shown as text" '^|?\]52;c;aGlqYWNrZWQ=?gone:' "$o"
        check "hostile prompts: C1 controls as UTF-8 are not acted on" '^|c1 utf8 2J 52;c;aGk= q:' "$o"
        check "hostile prompts: C1 controls as raw bytes are not acted on" '^|c1 raw .*2J .*52;c;aGk=.* .*q.*:' "$o"
        never "instruction" "$o"; never "line two" "$o"
    fi
done
# libssh waits for ever after 256+ prompts; the client must end it by itself, in a few seconds
srv toomany; t0=$SECONDS
o=$(runs "*yes" "" "echo hi");                    check "300 prompts: login ends" "Not logged in" "$o"; clean "$o"; never "|greeting" "$o"
check "300 prompts: says why" "Too much prompts" "$o"
if [ $((SECONDS - t0)) -le 5 ]; then echo "ok   300 prompts: ended in $((SECONDS - t0)) s"; else echo "FAIL took $((SECONDS - t0)) s"; exit 1; fi
# A server that stops answering during the login: the time limit (3 s here, 30 on the Tab5) or Ctrl+C ends it
srv silent; t0=$SECONDS
o=$(runs "*yes" "" "echo hi");                    check "silent server: the time limit ends the login" "doesn.t go on with the login" "$o"
check "silent server: not logged in" "Not logged in" "$o"; never "|greeting" "$o"
if [ $((SECONDS - t0)) -le 8 ]; then echo "ok   silent server: ended in $((SECONDS - t0)) s"; else echo "FAIL took $((SECONDS - t0)) s"; exit 1; fi
o=$(runs "*yes" "~^c" "echo hi");                 check "silent server: Ctrl+C stops the login" "Stopped." "$o"
check "silent server: Ctrl+C, not logged in" "Not logged in" "$o"; never "doesn.t go on" "$o"
srv forever; o=$(runs "*yes" "" "echo hi")
n=$(sed -n 's/.*asked \([0-9]*\),.*/\1/p' <<<"$o") # $o: still the last one, "forever"
if [ "${n:-999}" -lt 100 ]; then echo "ok   a server that asks again and again: stopped after $n questions"; else echo "FAIL asks $n times"; exit 1; fi
# A server that takes our key but refuses its signature: the one failure the trial of a new version
# counts against it (update.c), so it must not look like a lost connection
srv badsig; o=$(runs "*yes" "" "echo hi")
check "signature refused: says so" "takes this Tab5's key, but not its signature" "$o"; check "  and reports it as such" "result 5," "$o"
never "|greeting" "$o"; clean "$o"
# Channels we never asked for (forwarded ports), thousands with long addresses: refused at once,
# not kept until the session ends. Unrefused they would take 160 MB; the Tab5 has 32.
srv flood; o=$(timeout 60 "$b/t" run "$USER" "$P2" "yes|$pw" "" "echo hi" 2>&1 | sed 's/\x1b\[[0-9;]*m//g')
check "flood of channel requests: the session still works" "|greeting from the test server" "$o"; check "  and ends normally" "result 0," "$o"
never "flood stopped" "$(cat "$b/slog")"
mb=$(sed -n 's/.*peak memory \([0-9]*\) MB.*/\1/p' <<<"$o")
if [ "${mb:-999}" -lt 48 ]; then echo "ok   flood of channel requests: memory stays at $mb MB"; else echo "FAIL flood: $mb MB of memory"; exit 1; fi
# The end of a long output while the terminal answers what it shows (a key press does the same):
# OpenSSH sends the text and the end without waiting, so the end comes while there is still
# text to show, and libssh then refuses to send. That alone must not end the session as lost.
srv burst; o=$(runs "yes|$pw" "" "echo hi")
check "the terminal answers during the end of a long output: all of it is shown" "|greeting from the test server" "$o"
check "  and it ends normally" "result 0," "$o"; never "Connection lost" "$o"; clean "$o"
# Error output (stderr) apart from the rest: shown, and the session still ends when the server ends it
# (unread, it kept the session open until runs() gave up)
srv stderr; o=$(runs "yes|$pw" "" "echo hi" || true)
check "error output sent apart: shown" "|error output" "$o"; check "  and the session ends" "result 0," "$o"; clean "$o"
}

talk() {
# Push-to-talk (main/talk.c, and the voice channel in ssh.c): in a session to the voice host,
# Ctrl+Space held on the Tab5's keyboard opens a second channel running `voice` and sends the
# microphone's sound there; meta+k (ESC k) goes to the terminal at an even pace while held, and
# nothing else. Here `voice` is a script that keeps what comes, as the hub's pipes it on.
mkdir -p "$b/bin"; printf '#!/bin/sh\ncat > %s/voice.out\n' "$b" > "$b/bin/voice"; chmod +x "$b/bin/voice"
server "$b/host1" "SetEnv PATH=$b/bin:/usr/bin:/bin"
o=$(VOICE=1 run "yes" "~@~#~" "stty raw -echo; timeout --foreground 7 cat > $b/keys.out; true")
check "push-to-talk: the microphone opens" "\[voice start\]" "$o"; check "  and closes when let go" "\[voice stop\]" "$o"
check "  the session ends normally" "result 0," "$o"; never "[voice refused]" "$o"
n=$(grep -ao $'\x1bk' "$b/keys.out" | wc -l); rest=$(tr -d '\033k' < "$b/keys.out" | wc -c)
if [ "$n" -ge 30 ] && [ "$n" -le 70 ] && [ "$rest" -eq 0 ]; then echo "ok   push-to-talk: $n meta+k for a 2 s hold, nothing else typed"
else echo "FAIL push-to-talk: $n meta+k, $rest other bytes"; od -c "$b/keys.out" | head; exit 1; fi
size=$(wc -c < "$b/voice.out"); odd=$(LC_ALL=C tr -d '[:upper:]' < "$b/voice.out" | wc -c)
if [ "$size" -ge 30000 ] && [ "$size" -le 80000 ] && [ "$odd" -eq 0 ]; then echo "ok   push-to-talk: $size bytes of sound arrived on the voice channel, as sent"
else echo "FAIL push-to-talk: $size bytes of sound, $odd not as sent"; exit 1; fi
# The space bar first, then Ctrl (pressed together, the keyboard often reports them so): one
# plain space goes out, then it is push-to-talk all the same
o=$(VOICE=1 run "" "~<~#~" "stty raw -echo; timeout --foreground 6 cat > $b/keys5.out; true")
check "push-to-talk, the space bar first: the microphone opens" "\[voice start\]" "$o"
n=$(grep -ao $'\x1bk' "$b/keys5.out" | wc -l); first=$(head -c1 "$b/keys5.out" | od -An -tx1 | tr -d ' ')
if [ "$n" -ge 30 ] && [ "$first" = "20" ]; then echo "ok   push-to-talk, the space bar first: one space, then $n meta+k"
else echo "FAIL space bar first: $n meta+k, first byte $first"; od -c "$b/keys5.out" | head -3; exit 1; fi
# Locked, the session goes on underneath: Ctrl+Space must not open the microphone then, and the
# lock ends a press under way, also with the keys still down
o=$(VOICE=1 run "" "~>@~#~" "stty raw -echo; timeout --foreground 6 cat > $b/keys6.out; true")
never "[voice start]" "$o"
if [ ! -s "$b/keys6.out" ]; then echo "ok   push-to-talk while locked: no microphone, nothing typed"
else echo "FAIL typed while locked:"; od -c "$b/keys6.out" | head -3; exit 1; fi
o=$(VOICE=1 run "" "~@~>~~#~" "stty raw -echo; timeout --foreground 10 cat > $b/keys7.out; true")
n=$(grep -ao $'\x1bk' "$b/keys7.out" | wc -l); starts=$(grep -c "^\[voice start\]" <<<"$o" || true)
if [ "$starts" -eq 1 ] && [ "$n" -ge 30 ] && [ "$n" -le 70 ]; then echo "ok   push-to-talk: the lock ends it with the keys still down ($n meta+k, one start)"
else echo "FAIL locked while talking: $starts starts, $n meta+k"; exit 1; fi
# Not held on the keyboard (typed over USB): Ctrl+Space is what it always was (NUL), and no
# microphone. Alt+K typed by hand is held back in a voice session, and goes out elsewhere.
o=$(VOICE=1 run "" "~^ &x~" "stty raw -echo; timeout --foreground 3 cat > $b/keys2.out; true")
never "[voice start]" "$o"
if [ "$(od -An -tx1 "$b/keys2.out" | tr -d ' \n')" = "0078" ]; then echo "ok   push-to-talk: Ctrl+Space not held is NUL; Alt+K held back in a voice session"
else echo "FAIL voice session keys:"; od -c "$b/keys2.out"; exit 1; fi
o=$(run "" "~&~" "stty raw -echo; timeout --foreground 3 cat > $b/keys3.out; true")
if [ "$(od -An -tx1 "$b/keys3.out" | tr -d ' \n')" = "1b6b" ]; then echo "ok   push-to-talk: Alt+K goes out in other sessions"
else echo "FAIL Alt+K elsewhere:"; od -c "$b/keys3.out"; exit 1; fi
# The hub has no `voice` (or refuses it): said, not asked again in that session, no meta+k sent,
# and the session goes on
rm "$b/bin/voice"
o=$(VOICE=1 run "" "~@~#@#~" "stty raw -echo; timeout --foreground 6 cat > $b/keys4.out; true")
r=$(grep -c "^\[voice refused\]" <<<"$o" || true)
if [ "$r" -eq 2 ] && [ ! -s "$b/keys4.out" ]; then echo "ok   push-to-talk: no voice on the server: refused, twice, nothing typed"
else echo "FAIL refused voice: $r refusals"; od -c "$b/keys4.out" | head -3; exit 1; fi
check "  and the session ends normally" "result 0," "$o"
}

# Runs one part, in the background and so in a process of its own: what is set here stays here.
# It gets a copy of the programs and of what the parts share: the client's key, the servers' keys.
part() { # name, how many ports after the first
    mkdir "$b/$1"; cp -R "$b"/{t,ta,srv,set,auth,host1,host1.pub,host2,host2.pub} "$b/$1"
    b="$b/$1"; export SETTINGS="$b/set"; PORT=$((${PORT:-2299} + $2))
    trap 'kill $(cat "$b/pid" "$b/spid" 2>/dev/null) 2>/dev/null || true' EXIT
    "$1"
}
all=(sessions silence hosts login talk); parts=("$@"); [[ $# -gt 0 ]] || parts=("${all[@]}")
for p in "${parts[@]}"; do
    n=0; while [[ $n -lt ${#all[@]} && "${all[$n]}" != "$p" ]]; do n=$((n + 1)); done
    [[ $n -lt ${#all[@]} ]] || { echo "no such part: $p (there are: ${all[*]})" >&2; exit 2; }
    part "$p" "$n" >"$b/$p.log" 2>&1 &
    jobs+=($!)
done
failed=0
for i in "${!parts[@]}"; do
    rc=0; wait "${jobs[$i]}" || rc=$?
    echo "== ${parts[$i]}"; cat "$b/${parts[$i]}.log"
    # A part that ends early without a FAIL line (set -e) must not look like one that passed
    [[ $rc -eq 0 ]] || { echo "FAIL part ${parts[$i]} (exit code $rc); by itself: test/ssh.sh ${parts[$i]}"; failed=1; }
done
jobs=()
[[ $failed -eq 0 ]] || exit 1
echo "all passed"
