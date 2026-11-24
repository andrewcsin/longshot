/* (longshot, Linux) The private folders applied (host/sandbox_plan.h sbx_private_*; docs/dev/reference/sandbox.md#the-private-folders):
   below Landlock ABI 9, a user and mount namespace of the game's own whose /run, /tmp and $XDG_RUNTIME_DIR are private
   tmpfs, with only what the rules name there bound back. host/sandbox_linux.c calls sbxp_enter before Landlock and seccomp
   (seccomp then refuses any namespace for good).

   Whole or not at all: a child (fork: one thread, whatever the game has) makes the namespace, maps the user's own ids,
   mounts the tmpfs and binds the paths back, and hands the namespace to the game (its two /proc/self/ns files, over a
   socket pair). Any step that fails there leaves the game as it was: the child's namespace dies with it. The game then
   joins it (setns: the user namespace, then the mount one) and drops every capability the user namespace gave it, so a
   game taken over cannot unmount a tmpfs to find what is under it. Only the join itself can fail half way (the mount
   namespace refused after the user one, which a working kernel does not do): the game is then in a user namespace of its
   own ids alone, which reaches nothing more, with no capability, and the log says so.

   tests/test_sandbox_linux.py builds this header alone and runs sbxp_enter for real over folders of its own (a child
   process that joins, never the test's own session), when the system lets it make a user namespace. */
#pragma once
#ifdef __linux__
#include "sandbox_plan.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef CLONE_NEWUSER
#define CLONE_NEWUSER 0x10000000
#endif
#ifndef CLONE_NEWNS
#define CLONE_NEWNS 0x00020000
#endif
#define SBXP_OPS_MAX 160
#define SBXP_WAIT_MS 10000   /* (the child's whole work: a few dozen mounts) */

enum { SBXP_DIR = 1, SBXP_LINK = 2, SBXP_BIND = 3 };
typedef struct {
    int kind, fd, dir;      /* (BIND: the source opened O_PATH before any tmpfs hides it; dir: a folder's mount point) */
    unsigned mode;          /* (DIR: the folder's mode as it was) */
    char path[SBX_PATH_MAX];
    char target[SBX_PATH_MAX];   /* (LINK: the link's text) */
} SbxpOp;
typedef struct { int status, err; char step[160]; } SbxpMsg;

#ifdef SBXP_TEST
static const char *sbxp_fail_at;   /* (the test's: a step made to fail, to show the game is left as it was) */
#endif

/* (the child) a step's result: 0 done; else errno kept, *step named */
static inline int sbxp_step(int r, const char *name, SbxpMsg *m) {
#ifdef SBXP_TEST
    if (!r && sbxp_fail_at && !strncmp(name, sbxp_fail_at, strlen(sbxp_fail_at))) r = -1, errno = EIO;
#endif
    if (!r) return 0;
    m->err = errno;
    snprintf(m->step, sizeof m->step, "%s", name);
    return -1;
}

/* whether an op stands at path */
static inline int sbxp_has(const SbxpOp *ops, int n, const char *path) {
    for (int i = 0; i < n; i++)
        if (!strcmp(ops[i].path, path)) return 1;
    return 0;
}
/* whether a bind at path or a folder above it brings path back already */
static inline int sbxp_bound(const SbxpOp *ops, int n, const char *path) {
    for (int i = 0; i < n; i++)
        if (ops[i].kind == SBXP_BIND && sbx_under(path, ops[i].path)) return 1;
    return 0;
}
static inline SbxpOp *sbxp_add(SbxpOp *ops, int *n, int kind, const char *path) {
    if (*n >= SBXP_OPS_MAX) return NULL;
    SbxpOp *o = &ops[(*n)++];
    memset(o, 0, sizeof *o);
    o->kind = kind, o->fd = -1;
    snprintf(o->path, sizeof o->path, "%s", path);
    return o;
}

/* The ops that bring path back into its hidden folder, walked from that folder as the game's lookups will walk it: a folder
   on the way made (its mode kept), a link on the way made again (the same text) and its target walked in turn (a target
   outside the hidden folders is there as it is), the last part bound (its source opened now: in the new mount namespace,
   before a tmpfs hides it; the kernel binds from no other namespace's mount). A path not there is skipped (as Landlock
   skips its rule). 0, or -1 when the ops do not fit */
static inline int sbxp_walk(SbxpOp *ops, int *n, const char *path, const char *const *hidden, int nh, int depth) {
    int h = -1;
    for (int i = 0; i < nh; i++)
        if (sbx_under(path, hidden[i]) && strcmp(path, hidden[i])) h = i;
    if (h < 0 || depth > 8) return 0;   /* (outside them: the game sees it as it is; a loop of links: not there) */
    char cur[SBX_PATH_MAX];
    size_t at = (size_t)snprintf(cur, sizeof cur, "%s", hidden[h]);
    while (at > 1 && cur[at - 1] == '/') cur[--at] = 0;
    const char *rest = path + strlen(hidden[h]);
    for (;;) {
        while (*rest == '/') rest++;
        if (!*rest) return 0;
        const size_t k = strcspn(rest, "/");
        if (at + 1 + k >= sizeof cur) return 0;
        cur[at++] = '/';
        memcpy(cur + at, rest, k);
        at += k;
        cur[at] = 0;
        rest += k;
        const char *after = rest;
        while (*after == '/') after++;
        struct stat st;
        if (lstat(cur, &st) || sbxp_bound(ops, *n, cur)) return 0;
        if (S_ISLNK(st.st_mode)) {
            char text[SBX_PATH_MAX], real[PATH_MAX], next[SBX_PATH_MAX];
            const ssize_t t = readlink(cur, text, sizeof text - 1);
            if (t <= 0) return 0;
            text[t] = 0;
            if (!sbxp_has(ops, *n, cur)) {
                SbxpOp *o = sbxp_add(ops, n, SBXP_LINK, cur);
                if (!o) return -1;
                snprintf(o->target, sizeof o->target, "%s", text);
            }
            if (!realpath(cur, real) || snprintf(next, sizeof next, "%s%s", real, rest) >= (int)sizeof next) return 0;
            return sbxp_walk(ops, n, next, hidden, nh, depth + 1);
        }
        if (!*after) {
            const int fd = open(cur, O_PATH | O_NOFOLLOW | O_CLOEXEC);
            if (fd < 0) return 0;
            SbxpOp *o = sbxp_add(ops, n, SBXP_BIND, cur);
            if (!o) return close(fd), -1;
            o->fd = fd, o->dir = S_ISDIR(st.st_mode);
            return 0;
        }
        if (!S_ISDIR(st.st_mode)) return 0;
        if (!sbxp_has(ops, *n, cur)) {
            SbxpOp *o = sbxp_add(ops, n, SBXP_DIR, cur);
            if (!o) return -1;
            o->mode = (unsigned)(st.st_mode & 07777);
        }
    }
}

static inline int sbxp_write(const char *path, const char *text) {
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    const ssize_t n = write(fd, text, strlen(text));
    const int err = errno;
    close(fd);
    return n == (ssize_t)strlen(text) ? 0 : (errno = n < 0 ? err : EIO, -1);
}

/* (the child, one thread) the namespace made whole: m->status OK, else the step that failed */
static inline void sbxp_make(const char *const *hidden, int nh, const char *const *binds, int nb, SbxpMsg *m) {
    SbxpOp *ops = (SbxpOp *)calloc(SBXP_OPS_MAX, sizeof *ops);
    int n = 0;
    m->status = SBX_PRIVATE_PLAN;
    if (!ops || nh > SBX_HIDDEN_MAX) return;
    unsigned modes[SBX_HIDDEN_MAX];
    int there[SBX_HIDDEN_MAX];
    m->status = SBX_PRIVATE_STEP;
    for (int h = 0; h < nh; h++) {
        struct stat st;
        there[h] = lstat(hidden[h], &st) == 0;
        if (there[h] && !S_ISDIR(st.st_mode)) {   /* (a link or a file: what it hides is not known) */
            m->err = ENOTDIR;
            snprintf(m->step, sizeof m->step, "%s is not a folder", hidden[h]);
            return;
        }
        modes[h] = there[h] ? (unsigned)(st.st_mode & 07777) : 0755;
    }
    const unsigned uid = (unsigned)geteuid(), gid = (unsigned)getegid();
    if (unshare(CLONE_NEWUSER | CLONE_NEWNS)) {
        m->status = SBX_PRIVATE_USERNS, m->err = errno;
        snprintf(m->step, sizeof m->step, "unshare");
        return;
    }
    char map[64];
    if (sbxp_step(sbxp_write("/proc/self/setgroups", "deny"), "setgroups deny", m)) return;
    snprintf(map, sizeof map, "%u %u 1", uid, uid);
    if (sbxp_step(sbxp_write("/proc/self/uid_map", map), "uid_map", m)) return;
    snprintf(map, sizeof map, "%u %u 1", gid, gid);
    if (sbxp_step(sbxp_write("/proc/self/gid_map", map), "gid_map", m)) return;
    if (sbxp_step(mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL), "/ made private", m)) return;
    for (int i = 0; i < nb; i++)
        if (sbxp_walk(ops, &n, binds[i], hidden, nh, 0)) {
            m->status = SBX_PRIVATE_PLAN, m->err = E2BIG;
            snprintf(m->step, sizeof m->step, "the paths to bind back");
            return;
        }
    for (int h = 0; h < nh; h++) {
        if (!there[h]) continue;
        char opts[32], name[SBX_PATH_MAX + 16];
        snprintf(opts, sizeof opts, "mode=%04o", modes[h]);
        snprintf(name, sizeof name, "tmpfs on %s", hidden[h]);
        if (sbxp_step(mount(SBX_PRIVATE_SOURCE, hidden[h], "tmpfs", MS_NOSUID | MS_NODEV, opts), name, m)) return;
    }
    for (int i = 0; i < n; i++) {
        SbxpOp *o = &ops[i];
        char name[SBX_PATH_MAX + 16];
        if (o->kind == SBXP_DIR) {
            snprintf(name, sizeof name, "mkdir %s", o->path);
            if (sbxp_step(mkdir(o->path, o->mode) && errno != EEXIST ? -1 : 0, name, m)) return;
            (void)chmod(o->path, o->mode);   /* (the umask kept out) */
        } else if (o->kind == SBXP_LINK) {
            snprintf(name, sizeof name, "symlink %s", o->path);
            if (sbxp_step(symlink(o->target, o->path) && errno != EEXIST ? -1 : 0, name, m)) return;
        } else {
            snprintf(name, sizeof name, "mount point %s", o->path);
            int r = 0;
            if (o->dir) r = mkdir(o->path, 0700) && errno != EEXIST ? -1 : 0;
            else {
                const int fd = open(o->path, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
                r = fd < 0 && errno != EEXIST ? -1 : 0;
                if (fd >= 0) close(fd);
            }
            if (sbxp_step(r, name, m)) return;
            char from[64];
            snprintf(from, sizeof from, "/proc/self/fd/%d", o->fd);
            snprintf(name, sizeof name, "bind %s", o->path);
            if (sbxp_step(mount(from, o->path, NULL, MS_BIND | MS_REC, NULL), name, m)) return;
        }
    }
    m->status = SBX_PRIVATE_OK, m->err = 0, m->step[0] = 0;
}

/* (the game, after the join) every capability the user namespace gave dropped: the bounding set, the ambient set, then
   the effective, permitted and inheritable ones. 0 done, -1 not (the caller says so) */
static inline int sbxp_drop_caps(void) {
    for (int c = 0; c < 64; c++)
        if (prctl(PR_CAPBSET_DROP, (unsigned long)c, 0, 0, 0) && errno == EINVAL) break;
#ifndef PR_CAP_AMBIENT
#define PR_CAP_AMBIENT 47
#define PR_CAP_AMBIENT_CLEAR_ALL 4
#endif
    (void)prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0);
    struct { uint32_t version; int pid; } head = {0x20080522u /* _LINUX_CAPABILITY_VERSION_3 */, 0};
    struct { uint32_t effective, permitted, inheritable; } data[2];
    memset(data, 0, sizeof data);
    if (syscall(SYS_capset, &head, data)) return -1;
    memset(data, 0xff, sizeof data);
    if (syscall(SYS_capget, &head, data)) return -1;
    return data[0].effective | data[0].permitted | data[1].effective | data[1].permitted ? -1 : 0;
}

/* The private folders made and joined (hidden: sbx_hidden_dirs's; binds: sbx_private_binds's): out->status OK, else why,
   with the game as it was (but for JOIN's case above). The caller has checked the game runs alone (one thread) */
static inline void sbxp_enter(const char *const *hidden, int nh, const char *const *binds, int nb, SbxPrivate *out) {
    out->status = SBX_PRIVATE_STEP, out->err = 0, out->step = "the helper process";
    static char step[160];
    int sp[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sp)) {
        out->err = errno;
        return;
    }
    const pid_t pid = fork();
    if (pid < 0) {
        out->err = errno;
        close(sp[0]), close(sp[1]);
        return;
    }
    if (pid == 0) {   /* (the child: its namespace, then the two files that hold it, sent; then gone) */
        close(sp[0]);
        SbxpMsg m;
        memset(&m, 0, sizeof m);
        sbxp_make(hidden, nh, binds, nb, &m);
        int fds[2] = {-1, -1};
        if (m.status == SBX_PRIVATE_OK) {
            fds[0] = open("/proc/self/ns/user", O_RDONLY | O_CLOEXEC);
            fds[1] = open("/proc/self/ns/mnt", O_RDONLY | O_CLOEXEC);
            if (fds[0] < 0 || fds[1] < 0) m.status = SBX_PRIVATE_STEP, m.err = errno, snprintf(m.step, sizeof m.step, "open /proc/self/ns");
        }
        struct iovec io = {&m, sizeof m};
        union { struct cmsghdr h; char room[CMSG_SPACE(2 * sizeof(int))]; } c;
        memset(&c, 0, sizeof c);
        struct msghdr msg;
        memset(&msg, 0, sizeof msg);
        msg.msg_iov = &io, msg.msg_iovlen = 1;
        if (m.status == SBX_PRIVATE_OK) {
            msg.msg_control = c.room, msg.msg_controllen = sizeof c.room;
            struct cmsghdr *h = CMSG_FIRSTHDR(&msg);
            h->cmsg_level = SOL_SOCKET, h->cmsg_type = SCM_RIGHTS, h->cmsg_len = CMSG_LEN(2 * sizeof(int));
            memcpy(CMSG_DATA(h), fds, sizeof fds);
        }
        (void)sendmsg(sp[1], &msg, MSG_NOSIGNAL);
        _exit(0);
    }
    close(sp[1]);
    SbxpMsg m;
    memset(&m, 0, sizeof m);
    int fds[2] = {-1, -1};
    struct pollfd q = {sp[0], POLLIN, 0};
    ssize_t got = -1;
    if (poll(&q, 1, SBXP_WAIT_MS) == 1) {
        struct iovec io = {&m, sizeof m};
        union { struct cmsghdr h; char room[CMSG_SPACE(2 * sizeof(int))]; } c;
        struct msghdr msg;
        memset(&msg, 0, sizeof msg);
        msg.msg_iov = &io, msg.msg_iovlen = 1, msg.msg_control = c.room, msg.msg_controllen = sizeof c.room;
        got = recvmsg(sp[0], &msg, MSG_CMSG_CLOEXEC);
        for (struct cmsghdr *h = got > 0 ? CMSG_FIRSTHDR(&msg) : NULL; h; h = CMSG_NXTHDR(&msg, h))
            if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS && h->cmsg_len == CMSG_LEN(2 * sizeof(int)))
                memcpy(fds, CMSG_DATA(h), sizeof fds);
    } else {
        kill(pid, SIGKILL);
    }
    close(sp[0]);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    if (got != (ssize_t)sizeof m) {
        out->step = got < 0 ? "the helper process did not answer in time" : "the helper process's answer";
        if (fds[0] >= 0) close(fds[0]);
        if (fds[1] >= 0) close(fds[1]);
        return;
    }
    m.step[sizeof m.step - 1] = 0;
    snprintf(step, sizeof step, "%s", m.step);
    out->status = m.status, out->err = m.err, out->step = step;
    if (m.status != SBX_PRIVATE_OK || fds[0] < 0 || fds[1] < 0) {
        if (m.status == SBX_PRIVATE_OK) out->status = SBX_PRIVATE_STEP, out->step = "the namespace's files did not come";
        if (fds[0] >= 0) close(fds[0]);
        if (fds[1] >= 0) close(fds[1]);
        return;
    }
    char cwd[PATH_MAX];
    const int have_cwd = getcwd(cwd, sizeof cwd) != NULL;
    out->status = SBX_PRIVATE_JOIN;
    if (setns(fds[0], CLONE_NEWUSER)) {   /* (refused: the game is as it was) */
        out->err = errno, out->step = "join the user namespace";
        close(fds[0]), close(fds[1]);
        return;
    }
    const int joined = setns(fds[1], CLONE_NEWNS) == 0;
    const int err = errno;
    close(fds[0]), close(fds[1]);
    const int dropped = sbxp_drop_caps() == 0;
    if (!joined) {
        out->err = err, out->step = "join the mount namespace";
        return;
    }
    if (!dropped) {
        out->err = errno, out->step = "drop the namespace's capabilities";
        return;
    }
    /* (setns moved the working folder to the root: back to the same path, which the binds brought back when it was in a
       hidden folder) */
    if (!have_cwd || chdir(cwd)) {
        out->err = errno, out->step = "the working folder";
        if (chdir("/")) {}
        return;
    }
    out->status = SBX_PRIVATE_OK, out->err = 0, out->step = "";
}

#endif
