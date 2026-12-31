#!/usr/bin/env python3
# As decoder.py, in several locales, since a shell reads ${b#x} and ${b%x} by
# character: every byte, some UTF-8 words, and 300 random vectors of awkward
# and invalid bytes; with the script and with it lacking its LC_ALL=C; and
# whether the environment the command gets is the one sh was given. Run from
# this directory: python3 -I decoder-locales.py (needs the locale zh_CN.GBK:
# localedef -i zh_CN -f GBK zh_CN.GBK).
import os, random, shutil, subprocess
script = b'l=$LC_ALL; LC_ALL=C; for a do b=$(printf "x${a}x"); b=${b#x}; shift; set -- "$@" "${b%x}"; done; LC_ALL=$l; exec "$@"'
ok = set(b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _-./:=@,+")
enc = lambda w: b"".join(bytes([c]) if c in ok else b"%%" if c == 37 else b"\\%03o" % c for c in w)
random.seed(1)
awkward = "'\"\\!$`\n%-=~*?x01é€\N{COMBINING ACUTE ACCENT}".encode()
def byte():
    return random.choice(awkward) if random.random() < 0.6 else random.randrange(1, 256)
cases = [[bytes([c]) for c in range(1, 256)], ["é€x".encode(), "x€".encode(), "\u0301x".encode()]]
cases += [[bytes(byte() for _ in range(random.randrange(12))) for _ in range(random.randrange(1, 8))]
          for _ in range(300)]
without = b'for a do b=$(printf "x${a}x"); b=${b#x}; shift; set -- "$@" "${b%x}"; done; exec "$@"'
def output(sh, script, words, env):
    return subprocess.run(sh + ["-c", script, "sh"] + [enc(w) for w in words],
                          capture_output=True, env={"PATH": os.environ["PATH"], **env}).stdout
for env in ({}, {"LC_ALL": "C.UTF-8"}, {"LANG": "C.UTF-8"}, {"LC_CTYPE": "C.UTF-8"}, {"LC_ALL": "zh_CN.GBK"},
            {"LC_ALL": ""}, {"LC_ALL": "no_SUCH.UTF-8"}):
    for sh in (["dash"], ["bash"], ["bash", "--posix"], ["ksh"], ["zsh"], ["busybox", "sh"]):
        if not shutil.which(sh[0]):
            continue
        bad = {script: sum(output(sh, script, [b"printf", rb"%s\0"] + words, env) != b"".join(w + b"\0" for w in words)
                           for words in cases) for script in (script, without)}
        same = output(sh, script, [b"env"], env) == output(sh, b'exec "$@"', [b"env"], env)
        print(env, " ".join(sh), "vectors different: %d (%d without LC_ALL=C)" % (bad[script], bad[without]),
              "" if same else "ENVIRONMENT CHANGED")
