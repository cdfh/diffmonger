#!/usr/bin/env python3
"""
Which login shells read back which quoting of a remote command unchanged.

sshd runs the remote command as `$SHELL -c <line>`, <line> being ssh's
arguments joined by spaces. This runs `<shell> -c <line>` for each shell
found and each way of writing <line>, the command being ./printargs, and
compares what printargs was given with the vector meant.

Quotings:
  none     the words joined by spaces, as ssh does with a plain vector
  posix    each word in single quotes, a single quote written '\'' (POSIX
           Shell Command Language 2.2.2)
  octal    exec sh -c 'eval "exec $(printf "<the posix line, every byte as
           \\ooo>")"': the login shell sees one single-quoted word holding
           no quote, no newline, no ! and no backslash except before a
           digit, and sh does the rest
"""
import os, shutil, subprocess, sys

here = os.path.dirname(os.path.abspath(__file__))
printargs = os.path.join(here, "printargs").encode()

def posix(words):
    return b" ".join(b"'" + w.replace(b"'", b"'\\''") + b"'" for w in words)

def octal(words):
    enc = b"".join(b"\\%03o" % c for c in posix(words))
    return b"exec sh -c 'eval \"exec $(printf \"" + enc + b"\")\"'"

quotings = {"none": lambda w: b" ".join(w), "posix": posix, "octal": octal}

# Every single byte but NUL, and the cases a shell is likely to change.
cases = {"byte %d" % c: [bytes([c])] for c in range(1, 256)}
cases.update({
    "empty": [b""], "space": [b"a b"], "two quotes": [b"''"], "quote inside": [b"a'b"],
    "leading quote": [b"'a"], "trailing quote": [b"a'"], "two backslashes": [b"a\\\\b"],
    "backslash quote": [b"a\\'b"], "trailing backslash": [b"a\\"],
    "trailing newlines": [b"x\n\n"], "newline inside": [b"a\nb"],
    "grammar append": [b"receive-args=-o", b"=compression=lz4"],
    "equals word": [b"=ls"], "equals digit": [b"=1"], "tilde": [b"~"], "glob": [b"/*"],
    "variable": [b"$HOME"], "substitution": [b"$(id)"], "backquotes": [b"`id`"],
    "history": [b"a!b", b"!!"], "braces": [b"{a,b}"], "comment": [b"#x"],
    "operators": [b"a;b", b"a&b", b"a|b", b"a>b", b"(a)"], "option": [b"-o", b"--"],
    "plain": [b"zfs", b"receive", b"-u", b"tank/a_b-c.d:e@diffmonger-7-0123"],
    "all bytes": [bytes(range(1, 256))],
})

shells = [s for s in ("sh", "dash", "bash", "ksh", "zsh", "busybox sh", "fish", "tcsh")
          if shutil.which(s.split()[0])]
env = dict(os.environ, HOME="/nonexistent")
for name, quote in quotings.items():
    for shell in shells:
        bad = []
        for case, words in cases.items():
            line = quote([printargs] + words)
            got = subprocess.run(shell.encode().split() + [b"-c", line], env=env,
                                 stdin=subprocess.DEVNULL, capture_output=True).stdout
            if got != b"".join(w + b"\0" for w in words):
                bad.append(case)
        singles = [c for c in bad if c.startswith("byte ")]
        others = [c for c in bad if not c.startswith("byte ")]
        shown = (["bytes " + " ".join(c[5:] for c in singles)] if singles else []) + others
        print("%-6s %-10s %s" % (name, shell, "all unchanged" if not bad else
                                 "%d changed: %s" % (len(bad), "; ".join(shown))))
