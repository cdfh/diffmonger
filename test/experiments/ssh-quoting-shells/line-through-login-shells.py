#!/usr/bin/env python3
# The whole line of design.md §4.15 ("The remote
# command"), as sshd runs it: `<login shell> -c <line>`, for each login shell,
# with every byte outside [A-Za-z0-9 _-./:=@,+] written \ooo, % as %%. Run from this
# directory: python3 -I line-through-login-shells.py
import shutil, subprocess
script = b'l=$LC_ALL; LC_ALL=C; for a do b=$(printf "x${a}x"); b=${b#x}; shift; set -- "$@" "${b%x}"; done; LC_ALL=$l; exec "$@"'
ok = set(b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _-./:=@,+")
enc = lambda w: b"'" + b"".join(bytes([c]) if c in ok else b"%%" if c == 37 else b"\\%03o" % c for c in w) + b"'"
cases = [[bytes([c])] for c in range(1, 256)] + [
    [b"it's", b"a\\b", b"a\\", b"\\'", b"x\n\n", b"100%", b"'1", b"!!", b"=-n", b"~", b"*"],
    [bytes(range(1, 256))], [b""], [b"zfs", b"receive", b"-u", b"-o", b"compression=lz4", b"tank/a"]]
for login in ("sh", "dash", "bash", "ksh", "zsh", "busybox sh", "fish", "tcsh"):
    if not shutil.which(login.split()[0]):
        continue
    bad = 0
    for words in cases:
        line = b"sh -c '" + script + b"' sh " + b" ".join(enc(w) for w in [b"./printargs"] + words)
        got = subprocess.run(login.encode().split() + [b"-c", line], capture_output=True,
                             stdin=subprocess.DEVNULL, env={"PATH": "/usr/bin:/bin", "HOME": "/nonexistent"}).stdout
        bad += got != b"".join(w + b"\0" for w in words)
    print(login, "every case exact" if not bad else "%d cases different" % bad)
