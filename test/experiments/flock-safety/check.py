#!/usr/bin/env python3
# Checks of flock(2) on a directory, for the repository lock (design.md §4.1).
# Run as root: python3 -I check.py <scratch directory>
# Each check prints PASS or FAIL and what it saw.

import fcntl, os, signal, subprocess, sys, time

base = sys.argv[1]
fails = 0

def report(name, ok, detail=""):
    global fails
    print(("PASS " if ok else "FAIL ") + name + (": " + detail if detail else ""))
    if not ok:
        fails += 1

def opendir(path):
    return os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)

def try_lock(fd):
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        return True
    except BlockingIOError:
        return False

def locked_by_other(path):
    """Whether another process finds path's lock held (it tries, without waiting)."""
    r = subprocess.run([sys.executable, "-I", "-c",
                        "import fcntl,os,sys\n"
                        "fd=os.open(sys.argv[1],os.O_RDONLY|os.O_DIRECTORY)\n"
                        "try: fcntl.flock(fd,fcntl.LOCK_EX|fcntl.LOCK_NB)\n"
                        "except BlockingIOError: sys.exit(1)\n", path])
    return r.returncode == 1

repo = os.path.join(base, "repo")
os.makedirs(repo, exist_ok=True)

# 1. Two opens in one process exclude each other (each RepositoryStructure).
a, b = opendir(repo), opendir(repo)
report("two opens in one process exclude", try_lock(a) and not try_lock(b))
os.close(a); os.close(b)

# 2. Closing the last descriptor releases it.
a = opendir(repo); try_lock(a); os.close(a)
report("released on close", not locked_by_other(repo))

# 3. Another process is excluded; a holder killed by SIGKILL releases it.
p = subprocess.Popen([sys.executable, "-I", "-c",
                      "import fcntl,os,sys,time\n"
                      "fd=os.open(sys.argv[1],os.O_RDONLY|os.O_DIRECTORY)\n"
                      "fcntl.flock(fd,fcntl.LOCK_EX); print('held',flush=True); time.sleep(60)\n",
                      repo], stdout=subprocess.PIPE, text=True)
p.stdout.readline()
held = locked_by_other(repo)
p.send_signal(signal.SIGKILL); p.wait()
report("excludes another process; SIGKILL releases", held and not locked_by_other(repo))

# 4. Kept across exec by a child that inherits the descriptor (as each zfs
#    command does), after the parent is killed; released when the child ends.
parent = subprocess.Popen([sys.executable, "-I", "-c",
                           "import fcntl,os,sys,subprocess,time\n"
                           "fd=os.open(sys.argv[1],os.O_RDONLY|os.O_DIRECTORY|os.O_CLOEXEC)\n"
                           "fcntl.flock(fd,fcntl.LOCK_EX)\n"
                           "c=subprocess.Popen(['sleep','3'],pass_fds=[fd])\n"
                           "print(c.pid,flush=True); time.sleep(60)\n",
                           repo], stdout=subprocess.PIPE, text=True)
child = int(parent.stdout.readline())
parent.send_signal(signal.SIGKILL); parent.wait()
during = locked_by_other(repo)
while os.path.exists(f"/proc/{child}"):
    time.sleep(0.1)
report("an exec'd child keeps it after its parent's SIGKILL, until it ends",
       during and not locked_by_other(repo))

# 5. A child that does not inherit it (close-on-exec) does not keep it.
parent = subprocess.Popen([sys.executable, "-I", "-c",
                           "import fcntl,os,sys,subprocess,time\n"
                           "fd=os.open(sys.argv[1],os.O_RDONLY|os.O_DIRECTORY|os.O_CLOEXEC)\n"
                           "fcntl.flock(fd,fcntl.LOCK_EX)\n"
                           "c=subprocess.Popen(['sleep','3'])\n"
                           "print(c.pid,flush=True); time.sleep(60)\n",
                           repo], stdout=subprocess.PIPE, text=True)
parent.stdout.readline()
parent.send_signal(signal.SIGKILL); parent.wait()
report("a child without the descriptor does not keep it", not locked_by_other(repo))

# 6. Read-only: a root-owned r-xr-xr-x directory, locked by nobody; two
#    processes of nobody exclude each other.
ro = os.path.join(base, "ro")
os.makedirs(ro, exist_ok=True); os.chmod(ro, 0o555); os.chmod(base, 0o755)
hold = subprocess.Popen(["setpriv", "--reuid=nobody", "--regid=nogroup", "--clear-groups",
                         sys.executable, "-I", "-c",
                         "import fcntl,os,sys,time\n"
                         "fd=os.open(sys.argv[1],os.O_RDONLY|os.O_DIRECTORY)\n"
                         "fcntl.flock(fd,fcntl.LOCK_EX); print('held',flush=True); time.sleep(60)\n",
                         ro], stdout=subprocess.PIPE, text=True)
got = hold.stdout.readline().strip() == "held"
other = subprocess.run(["setpriv", "--reuid=nobody", "--regid=nogroup", "--clear-groups",
                        sys.executable, "-I", "-c",
                        "import fcntl,os,sys\n"
                        "fd=os.open(sys.argv[1],os.O_RDONLY|os.O_DIRECTORY)\n"
                        "try: fcntl.flock(fd,fcntl.LOCK_EX|fcntl.LOCK_NB)\n"
                        "except BlockingIOError: sys.exit(1)\n", ro]).returncode
hold.kill(); hold.wait()
report("nobody locks a root-owned r-xr-xr-x directory; nobody is excluded",
       got and other == 1)

# 7. A symlink to the directory reaches the same lock.
link = os.path.join(base, "link")
if not os.path.lexists(link):
    os.symlink(repo, link)
a = opendir(link); try_lock(a)
report("a symlink reaches the same lock", locked_by_other(repo))
os.close(a)

# 8. flock and an OFD lock on the same file do not exclude each other: a
#    build locking one way and a build locking the other would not either.
f = os.path.join(base, "lockfile"); open(f, "w").close()
fd1 = os.open(f, os.O_RDWR); fcntl.flock(fd1, fcntl.LOCK_EX)
fd2 = os.open(f, os.O_RDWR)
F_OFD_SETLK = 37
import struct
try:
    fcntl.fcntl(fd2, F_OFD_SETLK, struct.pack("hhqqi", fcntl.F_WRLCK, 0, 0, 0, 0))
    independent = True
except OSError:
    independent = False
os.close(fd1); os.close(fd2)
report("flock and an OFD lock are independent (expected)", independent)

# 9. A blocked flock interrupted by a signal with a handler fails with EINTR
#    (so the code must retry), and holds nothing.
p = subprocess.Popen([sys.executable, "-I", "-c",
                      "import fcntl,os,sys,time\n"
                      "fd=os.open(sys.argv[1],os.O_RDONLY|os.O_DIRECTORY)\n"
                      "fcntl.flock(fd,fcntl.LOCK_EX); print('held',flush=True); time.sleep(60)\n",
                      repo], stdout=subprocess.PIPE, text=True)
p.stdout.readline()
w = subprocess.Popen([sys.executable, "-I", "-c",
                      "import ctypes,os,signal,sys\n"
                      "libc=ctypes.CDLL(None,use_errno=True)\n"
                      "signal.signal(signal.SIGUSR1,lambda *a: None)\n"
                      "signal.siginterrupt(signal.SIGUSR1,True)\n"
                      "fd=os.open(sys.argv[1],os.O_RDONLY|os.O_DIRECTORY)\n"
                      "print('waiting',flush=True)\n"
                      "r=libc.flock(fd,2); print(r,ctypes.get_errno(),flush=True)\n",
                      repo], stdout=subprocess.PIPE, text=True)
w.stdout.readline(); time.sleep(0.5); w.send_signal(signal.SIGUSR1)
out = w.stdout.readline().split(); w.wait()
p.kill(); p.wait()
import errno
report("a blocked flock interrupted by a handled signal: EINTR",
       out == ["-1", str(errno.EINTR)], " ".join(out))

print("failures:", fails)
sys.exit(1 if fails else 0)
