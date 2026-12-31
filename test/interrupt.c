/*
 * A library a test preloads into one run of diffmonger, to kill it, or make
 * a call fail, at the k-th change it makes to the files under given
 * directories (design/testing.md §4). test/interrupt.sh
 * builds it and sweeps k = 1, 2, … with it.
 *
 *   LD_PRELOAD=interrupt.so INTERRUPT_UNDER=<directory>[:<directory>…] \
 *       INTERRUPT_REPORT=<file> [INTERRUPT_AT=<k>] [INTERRUPT_ERRNO=<name>] \
 *       command…
 *
 * A change is a call of one of the C library functions wrapped below on a
 * path, or a descriptor, under one of the directories (compared by real
 * path), except a write to descriptors 0 to 2, which is the command's
 * output; and any fork, the start of a child (every zfs included). Each is
 * appended to the report as "<k> <call> <path>". At the k-th change,
 * "fired <k>" is appended and the process killed with SIGKILL before the
 * call; or, with INTERRUPT_ERRNO (EIO, ENOSPC, …), the call does nothing
 * and fails with that errno. A normal exit appends "end <count>". Without
 * INTERRUPT_UNDER the library does nothing.
 *
 * Reads, for a failure partway through a file (INTERRUPT_READS=<k>): every
 * read or pread of a regular file under the directories is appended to the
 * report as "r<n> read <path>", and the k-th fails as a change would (with
 * INTERRUPT_ERRNO, or killing the process); 0 counts them only. Reads are
 * not changes, and are counted in each process from 0.
 *
 * Processes run one after another with the same report count together:
 * each starts counting after the changes already in the report, so that k
 * can fall in any of them (one snapshot-import per node of an export).
 *
 * It removes LD_PRELOAD from the environment as it loads, so that the
 * process's children (zfs, or another diffmonger) run without it.
 *
 * It sees only calls made through the dynamic linker: not a call that the
 * C library makes inside itself (so remove() is wrapped itself, not only
 * unlink() and rmdir()), nor a raw system call. Nothing checks this list
 * against the code: it covers what diffmonger and libstdc++ import
 * (nm -D --undefined-only), and a call added outside it would go uncounted.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

/** The real function name, found past this library. */
#define REAL(name) ((__typeof__(&name)) dlsym(RTLD_NEXT, #name))

enum { maxDirectories = 8 };

static int active;
static long at, count;
static long readAt = -1, reads;  /* readAt < 0: reads not watched */
static int failWith;  /* 0: kill */
static char directories[maxDirectories][PATH_MAX];
static int ndirectories;
static int report = -1;

static void say(char const *const format, ...)
{
    char line[3*PATH_MAX];
    va_list ap;
    va_start(ap, format);
    int const n = vsnprintf(line, sizeof line, format, ap);
    va_end(ap);
    if (n > 0)
        (void) !REAL(write)(report, line, (size_t) n < sizeof line ? (size_t) n : sizeof line - 1);
}

static void end(void) { say("end %ld\n", count); }

/** The changes already in the report: its lines that begin with a digit. */
static long changesReported(char const *const path)
{
    int const fd = REAL(open)(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    long changes = 0;
    int lineStart = 1;
    char buffer[4096];
    ssize_t n;
    while ((n = read(fd, buffer, sizeof buffer)) > 0)
        for (ssize_t i = 0; i != n; i++)
        {
            changes += lineStart && buffer[i] >= '0' && buffer[i] <= '9';
            lineStart = buffer[i] == '\n';
        }
    close(fd);
    return changes;
}

static _Noreturn void misconfigured(char const *const what, char const *const value)
{
    fprintf(stderr, "interrupt.so: %s: %s\n", what, value);
    _exit(125);
}

/** An errno by its name (EIO) or number. */
static int errnoNamed(char const *const name)
{
    char *rest;
    long const number = strtol(name, &rest, 10);
    if (*name && !*rest && number > 0)
        return (int) number;
    for (int e = 1; e != 4096; e++)
    {
        char const *const n = strerrorname_np(e);
        if (n && strcmp(n, name) == 0)
            return e;
    }
    misconfigured("INTERRUPT_ERRNO names no errno", name);
}

__attribute__((constructor)) static void load(void)
{
    char const *const under = getenv("INTERRUPT_UNDER");
    char const *const reportPath = getenv("INTERRUPT_REPORT");
    char const *const k = getenv("INTERRUPT_AT");
    char const *const e = getenv("INTERRUPT_ERRNO");
    char const *const r = getenv("INTERRUPT_READS");

    unsetenv("LD_PRELOAD");
    if (!under)
        return;

    char list[PATH_MAX*maxDirectories];
    snprintf(list, sizeof list, "%s", under);
    for (char *save, *d = strtok_r(list, ":", &save); d; d = strtok_r(NULL, ":", &save))
    {
        if (ndirectories == maxDirectories)
            misconfigured("INTERRUPT_UNDER names too many directories", under);
        if (!realpath(d, directories[ndirectories++]))
            misconfigured("INTERRUPT_UNDER names no directory", d);
    }
    if (!reportPath)
        misconfigured("INTERRUPT_REPORT is not set", "");
    count = changesReported(reportPath);
    report = REAL(open)(reportPath, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (report < 0)
        misconfigured("cannot open INTERRUPT_REPORT", reportPath);
    at = k ? atol(k) : 0;
    readAt = r ? atol(r) : -1;
    failWith = e ? errnoNamed(e) : 0;
    atexit(end);
    active = 1;
}

static int under(char const *const p)
{
    for (int i = 0; i != ndirectories; i++)
    {
        size_t const n = strlen(directories[i]);
        if (strncmp(p, directories[i], n) == 0 && (p[n] == '/' || p[n] == 0))
            return 1;
    }
    return 0;
}

/** The target of a descriptor (its link in /proc), into out. */
static int ofDescriptor(int const fd, char *const out)
{
    char link[64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t const n = readlink(link, out, PATH_MAX - 1);
    if (n < 0)
        return 0;
    out[n] = 0;
    return 1;
}

/**
 * The absolute path of path, relative to dirfd, into out: its parent's real
 * path (or, if it has none, the parent as written) and its last component.
 */
static int ofPath(int const dirfd, char const *const path, char *const out)
{
    char joined[PATH_MAX], parent[PATH_MAX], base[PATH_MAX];
    if (path[0] == '/')
        base[0] = 0;
    else if (dirfd == AT_FDCWD ? !getcwd(base, sizeof base) : !ofDescriptor(dirfd, base))
        return 0;
    if ((size_t) snprintf(joined, sizeof joined, "%s%s%s", base, *base ? "/" : "", path)
        >= sizeof joined)
        return 0;
    size_t length = strlen(joined);
    while (length > 1 && joined[length - 1] == '/')
        joined[--length] = 0;
    char *const slash = strrchr(joined, '/');
    *slash = 0;
    if (!realpath(*joined ? joined : "/", parent))
        strcpy(parent, joined);
    return (size_t) snprintf(out, PATH_MAX, "%s/%s", strcmp(parent, "/") ? parent : "",
                             slash + 1) < PATH_MAX;
}

/**
 * Counts a change, shown as call and what, if counted is true. Returns
 * whether the call is to fail (errno set); kills the process at the k-th if
 * it is not.
 */
static int change(char const *const call, char const *const what, int const counted)
{
    if (!counted)
        return 0;
    ++count;
    say("%ld %s %s\n", count, call, what);
    if (count != at)
        return 0;
    say("fired %ld\n", count);
    if (!failWith)
        kill(getpid(), SIGKILL);
    errno = failWith;
    return 1;
}

static int atPath(char const *const call, int const dirfd, char const *const path)
{
    char p[PATH_MAX];
    return active && ofPath(dirfd, path, p) && change(call, p, under(p));
}

static int atDescriptor(char const *const call, int const fd)
{
    char p[PATH_MAX];
    return active && fd > 2 && ofDescriptor(fd, p) && change(call, p, under(p));
}

/** A rename: one change, shown "from -> to", counted if either is under. */
static int renaming(char const *const call, int const fromfd, char const *const from,
                    int const tofd, char const *const to)
{
    char p[PATH_MAX], q[PATH_MAX], both[2*PATH_MAX + 8];
    if (!active || !ofPath(fromfd, from, p) || !ofPath(tofd, to, q))
        return 0;
    snprintf(both, sizeof both, "%s -> %s", p, q);
    return change(call, both, under(p) || under(q));
}

#define CREATES(flags) (((flags) & O_CREAT) || ((flags) & O_TMPFILE) == O_TMPFILE)

#define OPEN(name)                                                                 \
    int name(char const *const path, int const flags, ...)                         \
    {                                                                              \
        mode_t mode = 0;                                                           \
        if (CREATES(flags))                                                        \
        {                                                                          \
            va_list ap;                                                            \
            va_start(ap, flags);                                                   \
            mode = va_arg(ap, mode_t);                                             \
            va_end(ap);                                                            \
            if (atPath(#name, AT_FDCWD, path))                                     \
                return -1;                                                         \
        }                                                                          \
        return REAL(name)(path, flags, mode);                                      \
    }
OPEN(open)
OPEN(open64)

#define OPENAT(name)                                                               \
    int name(int const dirfd, char const *const path, int const flags, ...)        \
    {                                                                              \
        mode_t mode = 0;                                                           \
        if (CREATES(flags))                                                        \
        {                                                                          \
            va_list ap;                                                            \
            va_start(ap, flags);                                                   \
            mode = va_arg(ap, mode_t);                                             \
            va_end(ap);                                                            \
            if (atPath(#name, dirfd, path))                                        \
                return -1;                                                         \
        }                                                                          \
        return REAL(name)(dirfd, path, flags, mode);                               \
    }
OPENAT(openat)
OPENAT(openat64)

int creat(char const *const path, mode_t const mode)
{ return atPath("creat", AT_FDCWD, path) ? -1 : REAL(creat)(path, mode); }

int mkdir(char const *const path, mode_t const mode)
{ return atPath("mkdir", AT_FDCWD, path) ? -1 : REAL(mkdir)(path, mode); }

int mkdirat(int const dirfd, char const *const path, mode_t const mode)
{ return atPath("mkdirat", dirfd, path) ? -1 : REAL(mkdirat)(dirfd, path, mode); }

int link(char const *const from, char const *const to)
{ return atPath("link", AT_FDCWD, to) ? -1 : REAL(link)(from, to); }

int linkat(int const fromfd, char const *const from, int const tofd, char const *const to,
           int const flags)
{ return atPath("linkat", tofd, to) ? -1 : REAL(linkat)(fromfd, from, tofd, to, flags); }

int symlink(char const *const target, char const *const path)
{ return atPath("symlink", AT_FDCWD, path) ? -1 : REAL(symlink)(target, path); }

int truncate(char const *const path, off_t const length)
{ return atPath("truncate", AT_FDCWD, path) ? -1 : REAL(truncate)(path, length); }

ssize_t write(int const fd, void const *const buffer, size_t const n)
{ return atDescriptor("write", fd) ? -1 : REAL(write)(fd, buffer, n); }

ssize_t pwrite(int const fd, void const *const buffer, size_t const n, off_t const offset)
{ return atDescriptor("pwrite", fd) ? -1 : REAL(pwrite)(fd, buffer, n, offset); }

ssize_t pwrite64(int const fd, void const *const buffer, size_t const n, off_t const offset)
{ return atDescriptor("pwrite64", fd) ? -1 : REAL(pwrite64)(fd, buffer, n, offset); }

ssize_t writev(int const fd, struct iovec const *const iov, int const n)
{ return atDescriptor("writev", fd) ? -1 : REAL(writev)(fd, iov, n); }

int ftruncate(int const fd, off_t const length)
{ return atDescriptor("ftruncate", fd) ? -1 : REAL(ftruncate)(fd, length); }

int fsync(int const fd)
{ return atDescriptor("fsync", fd) ? -1 : REAL(fsync)(fd); }

int fdatasync(int const fd)
{ return atDescriptor("fdatasync", fd) ? -1 : REAL(fdatasync)(fd); }

int rename(char const *const from, char const *const to)
{ return renaming("rename", AT_FDCWD, from, AT_FDCWD, to) ? -1 : REAL(rename)(from, to); }

int renameat(int const fromfd, char const *const from, int const tofd, char const *const to)
{
    return renaming("renameat", fromfd, from, tofd, to)
        ? -1 : REAL(renameat)(fromfd, from, tofd, to);
}

int renameat2(int const fromfd, char const *const from, int const tofd, char const *const to,
              unsigned const flags)
{
    return renaming("renameat2", fromfd, from, tofd, to)
        ? -1 : REAL(renameat2)(fromfd, from, tofd, to, flags);
}

int unlink(char const *const path)
{ return atPath("unlink", AT_FDCWD, path) ? -1 : REAL(unlink)(path); }

int unlinkat(int const dirfd, char const *const path, int const flags)
{ return atPath("unlinkat", dirfd, path) ? -1 : REAL(unlinkat)(dirfd, path, flags); }

int rmdir(char const *const path)
{ return atPath("rmdir", AT_FDCWD, path) ? -1 : REAL(rmdir)(path); }

int remove(char const *const path)
{ return atPath("remove", AT_FDCWD, path) ? -1 : REAL(remove)(path); }

pid_t fork(void)
{ return active && change("fork", "", 1) ? -1 : REAL(fork)(); }

/** A read of a regular file under the directories, when reads are watched. */
static int reading(int const fd)
{
    char p[PATH_MAX];
    struct stat st;
    if (!active || readAt < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)
        || !ofDescriptor(fd, p) || !under(p))
        return 0;
    ++reads;
    say("r%ld read %s\n", reads, p);
    if (reads != readAt)
        return 0;
    say("fired r%ld\n", reads);
    if (!failWith)
        kill(getpid(), SIGKILL);
    errno = failWith;
    return 1;
}

ssize_t read(int const fd, void *const buffer, size_t const n)
{ return reading(fd) ? -1 : REAL(read)(fd, buffer, n); }

ssize_t pread(int const fd, void *const buffer, size_t const n, off_t const offset)
{ return reading(fd) ? -1 : REAL(pread)(fd, buffer, n, offset); }

ssize_t pread64(int const fd, void *const buffer, size_t const n, off_t const offset)
{ return reading(fd) ? -1 : REAL(pread64)(fd, buffer, n, offset); }
