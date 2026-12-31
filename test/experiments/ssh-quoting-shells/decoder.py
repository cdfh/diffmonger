#!/usr/bin/env python3
# Whether each sh decodes printf's format escapes (\ooo, and %% for %) back to the exact words
# (the decoder of design.md §4.15). Run from this
# directory: python3 -I decoder.py
import subprocess
script = b'l=$LC_ALL; LC_ALL=C; for a do b=$(printf "x${a}x"); b=${b#x}; shift; set -- "$@" "${b%x}"; done; LC_ALL=$l; exec "$@"'
words = [b"it's", b"a\\b", b"x\n\n", b"100%", b"%d%s", b"'1", b"-u", b"--", b"-v", b"", bytes(range(1, 256))]
ok = set(b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _-./:=@,+")
enc = lambda w: b"".join(bytes([c]) if c in ok else b"%%" if c == 37 else b"\\%03o" % c for c in w)
want = b"".join(w + b"\0" for w in words)
for sh in (["dash"], ["bash"], ["ksh"], ["zsh"], ["busybox", "sh"]):
    got = subprocess.run(sh + ["-c", script, "sh", "./printargs"] + [enc(w) for w in words],
                         capture_output=True).stdout
    print(" ".join(sh), "exact" if got == want else "DIFFERENT")
