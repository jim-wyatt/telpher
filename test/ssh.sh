#!/usr/bin/env bash
# Test main/ssh.c on the PC: key login, host key checks, resizing, commands.
# Needs libsodium (after a build), sshd and libssh's headers. Without installing them system-wide:
#   apt-get download openssh-server libssh-dev; for d in *.deb; do dpkg -x $d DIR; done
#   DEBROOT=DIR test/ssh.sh
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; l="$here/.."; root="${DEBROOT:-}"; b="$(mktemp -d)"
na="$l/managed_components/esphome__libsodium"
trap 'kill $(cat "$b/pid" 2>/dev/null) 2>/dev/null || true; rm -rf "$b"' EXIT
gcc -O1 -g -w -I"$l/main" -I"$l/components/libvterm/include" -I"$l/components/libvterm/src" -I"$root/usr/include" \
    -DQUIET_S=3 -I"$na/port_include" -I"$na/port_include/sodium" -I"$na/libsodium/src/libsodium/include" -I"$na/libsodium/src/libsodium/include/sodium" \
    "$here/ssh_test.c" "$l"/main/{ssh,term,vault}.c "$l"/components/libvterm/src/*.c -l:libssh.so.4 -l:libsodium.so.23 -lpthread -o "$b/t"
mkdir -m700 "$b/set"; export SETTINGS="$b/set"
ssh-keygen -q -t ed25519 -N "" -f "$b/host1"; ssh-keygen -q -t ed25519 -N "" -f "$b/host2"
"$b/t" key | grep -ao 'ssh-ed25519 .* tab5' > "$b/auth"; chmod 600 "$b/auth"
server() { # host key file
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
C
    "$root/usr/sbin/sshd" -f "$b/conf" -E "$b/log"; sleep 0.5
}
run() { timeout 30 "$b/t" run "$USER" "${PORT:-2299}" "$@" 2>&1 | sed 's/\x1b\[[0-9;]*m//g'; }
check() { if grep -aq -- "$2" <<<"$3"; then echo "ok   $1"; else echo "FAIL $1"; echo "$3"; tail -5 "$b/log"; exit 1; fi; }
never() { if grep -aqF -- "$1" <<<"$2"; then echo "FAIL this must not happen: $1"; echo "$2"; exit 1; fi; }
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
o=$(run "" "" "sleep 8; echo still here");        check "quiet for longer than the keepalive: stays" "|still here" "$o"
o=$(run "" "" 'p=$PPID; (sleep 1; kill -STOP $p; sleep 20; kill -CONT $p) >/dev/null 2>&1 & sleep 60')
check "server hangs: noticed, worth retrying" "result 1" "$o"
tm="tmux -L tab5test-$$ -f /dev/null"
if command -v tmux >/dev/null; then                # as on a server with a permanent session
    $tm new-session -d -s x; o=$(run "" '~~' "(sleep 2; $tm detach-client -s x) & $tm attach -t x"); check "tmux: you detach" "result 0" "$o"
    o=$(run "" '~~' "(sleep 2; $tm kill-server) & $tm attach -t x"); check "tmux: its server goes away" "result 3" "$o"
    o=$(run "" "" "$tm attach -t x");             check "tmux: not started yet" "result 3" "$o"
fi
fetch() { timeout 30 "$b/t" fetch "$USER" "${PORT:-2299}" "$1" - "$2" 2>&1; }
head -c 3000000 /dev/urandom > "$b/blob"          # every byte value, also the ones a terminal would change
sum=$(python3 -c 'import sys
s = 0
for c in open(sys.argv[1], "rb").read(): s = (s * 31 + c) & 0xffffffff
print(f"{s:08x}")' "$b/blob")
o=$(fetch 9999999 "cat $b/blob");                 check "fetch: 3 MB of data arrive unchanged" "fetch 1, 3000000 bytes, sum $sum" "$o"
o=$(fetch 9999999 "cat $b/nothing");              check "fetch: a command that fails" "fetch 0, 0 bytes" "$o"
o=$(fetch 9999999 "cat $b/blob; exit 3");         check "fetch: fails after sending everything" "fetch 0, 3000000" "$o"
o=$(fetch 100000 "cat $b/blob");                  check "fetch: stops when told to" "fetch 0, 1" "$o"
server "$b/host2"
o=$(run "yes" "" "echo hi");                      check "changed host key: refused" "KEY HAS CHANGED" "$o"; never "|hi" "$o"
kill "$(cat "$b/pid")"; sleep 0.3
o=$(run "" "" "echo hi");                         check "no server: says so, worth retrying" "result 1" "$o"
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
wait; echo "all passed"
