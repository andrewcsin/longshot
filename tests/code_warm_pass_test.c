/* Exercise the actual Linux pass without the game. */
#define _GNU_SOURCE
#include "../host/code_warm.c"
#include <fcntl.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stdarg.h>
#include <signal.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/wait.h>

void hos_log(const char *fmt, ...) { (void)fmt; }

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

static int present(int fd, void *p, long page) {
    uint64_t entry = 0;
    off_t offset = (off_t)((uintptr_t)p / (uintptr_t)page * sizeof entry);
    if (pread(fd, &entry, sizeof entry, offset) != sizeof entry) return -1;
    return (int)(entry >> 63);
}

typedef struct { void *address; size_t size; } Mapping;
static void *unload(void *arg) {
    Mapping *m = (Mapping *)arg;
    for (int i = 0; i < 10000; i++) {
        munmap(m->address, m->size);
        mmap(m->address, m->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    }
    return NULL;
}

/* Under a sandbox that refuses process_vm_readv (as the game's does), a run whose call fails is copied through
   /proc/self/mem: a child process installs such a filter, unmaps a page of a 5-page run after mincore, and must still
   count the other 4. Exit 0: it held; 77: no filter could be installed here, or /proc/self/mem cannot be opened
   (skipped); else failed. */
static int sandboxed_copy(long page) {
    pid_t child = fork();
    if (child < 0) return 1;
    if (!child) {
        struct sock_filter f[] = {
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_process_vm_readv, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        };
        struct sock_fprog prog = {(unsigned short)(sizeof f / sizeof f[0]), f};
        if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog)) _exit(77);
        int file = memfd_create("code-warm-sandbox", 0);
        if (file < 0 || ftruncate(file, page * 5)) _exit(2);
        for (int i = 0; i < 5; i++)
            if (pwrite(file, "x", 1, (off_t)i * page) != 1) _exit(3);
        char *map = mmap(NULL, (size_t)page * 5, PROT_READ, MAP_SHARED, file, 0);
        unsigned char vec[5], byte;
        struct iovec local = {&byte, 1}, remote = {map, 1};
        if (map == MAP_FAILED || process_vm_readv(getpid(), &local, 1, &remote, 1, 0) != -1 || errno != EPERM) _exit(4);
        if (mincore(map, (size_t)page * 5, vec) || munmap(map + 2 * (size_t)page, (size_t)page)) _exit(5);
        int memfd = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
        if (memfd < 0) _exit(77);   /* (a container that refuses /proc/self/mem: nothing to test) */
        populate_failed = 0;
        _exit(touch_runs((uintptr_t)map, vec, 5, page, memfd) == 4 && populate_failed >= 1 ? 0 : 6);
    }
    int status = 0;
    if (waitpid(child, &status, 0) != child) return 1;
    if (WIFSIGNALED(status) && WTERMSIG(status) == SIGSYS) return 77;   /* (an outer filter that kills on seccomp) */
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

int main(void) {
    long page = sysconf(_SC_PAGESIZE);
    CHECK(page > 0);
    int file = memfd_create("code-warm-test", 0);
    CHECK(file >= 0 && !ftruncate(file, page * 2));
    CHECK(pwrite(file, "x", 1, 0) == 1); /* first page cached; second is not */
    char *map = mmap(NULL, (size_t)page * 2, PROT_READ, MAP_SHARED, file, 0);
    CHECK(map != MAP_FAILED);
    int pagemap = open("/proc/self/pagemap", O_RDONLY);
    CHECK(pagemap >= 0);
    unsigned char vec[2];
    CHECK(!mincore(map, (size_t)page * 2, vec));
    CHECK((vec[0] & 1) && !(vec[1] & 1));
    CHECK(present(pagemap, map, page) == 0 && present(pagemap, map + page, page) == 0);
    /* by runs (where this kernel has MADV_POPULATE_READ), then by the copy: the cached page touched, the other not read in */
    for (int populate = populate_supported(); populate >= 0; populate--) {
        CHECK(!madvise(map, (size_t)page * 2, MADV_DONTNEED));
        CHECK(present(pagemap, map, page) == 0 && present(pagemap, map + page, page) == 0);
        CHECK(warm_range((uintptr_t)map, (uintptr_t)map + (uint64_t)page * 2, page, vec, -1, populate) == 1);
        CHECK(present(pagemap, map, page) == 1 && present(pagemap, map + page, page) == 0);
        CHECK(!mincore(map, (size_t)page * 2, vec) && !(vec[1] & 1));
    }
    munmap(map, (size_t)page * 2);
    close(file);

    /* 32 pages, all cached but 5 and 26: runs of 5, 20 and 5 pages, cut into calls of at most 64 KB (4 calls with 4 KB
       pages: the 20 split, 30 with 64 KB pages), each page touched, none of the two read in, by either way. (32 pages:
       one 2 MB chunk even with 64 KB pages, so no run is split at a chunk's end.) The expectations come from what mincore
       says is cached: where shmem's large folios cache the two unwritten pages too, the runs are longer, not wrong */
    enum { kPages = 32 };
    file = memfd_create("code-warm-runs", 0);
    CHECK(file >= 0 && !ftruncate(file, page * kPages));
    for (int i = 0; i < kPages; i++)
        if (i != 5 && i != 26) CHECK(pwrite(file, "x", 1, (off_t)i * page) == 1);
    map = mmap(NULL, (size_t)page * kPages, PROT_READ, MAP_SHARED, file, 0);
    CHECK(map != MAP_FAILED);
    unsigned char runs_vec[kPages];
    /* (the runs must be on where the kernel is 6.10 or later and knows the advice: else the runs' checks below would be
       skipped without a word) */
    struct utsname u;
    unsigned major = 0, minor = 0;
    CHECK(!uname(&u) && sscanf(u.release, "%u.%u", &major, &minor) == 2);
    if (major > 6 || (major == 6 && minor >= 10)) CHECK(populate_supported() == !madvise(NULL, 0, MADV_POPULATE_READ));
    /* the gate: 6.10 and later, never 6.9 (its release candidates came before the kernel's retry fix) */
    CHECK(populate_release_ok("6.10.0") && populate_release_ok("6.12.9-arch1-1") && populate_release_ok("7.2.7-valve2-2"));
    CHECK(!populate_release_ok("6.9.0-rc4") && !populate_release_ok("6.9.12") && !populate_release_ok("6.8.0-45-generic"));
    CHECK(!populate_release_ok("5.15.0-1") && !populate_release_ok("5.14") && !populate_release_ok("x"));
    /* HOS_CODE_WARM_COPY=1 turns the runs off; unset or 0 leaves them to the kernel */
    CHECK(!setenv("HOS_CODE_WARM_COPY", "1", 1) && !populate_chosen());
    CHECK(!setenv("HOS_CODE_WARM_COPY", "0", 1) && populate_chosen() == populate_supported());
    CHECK(!unsetenv("HOS_CODE_WARM_COPY") && populate_chosen() == populate_supported());
    if (populate_supported()) fprintf(stderr, "code_warm_pass: the runs tested (Linux %s)\n", u.release);
    else fprintf(stderr, "code_warm_pass: the runs not tested: Linux %s has them off\n", u.release);
    const uint64_t most = (64u << 10) / (uint64_t)page ? (64u << 10) / (uint64_t)page : 1;   /* (64 KB a call) */
    unsigned char cached[kPages];
    CHECK(!madvise(map, (size_t)page * kPages, MADV_DONTNEED) && !mincore(map, (size_t)page * kPages, cached));
    uint64_t resident = 0, calls = 0, longest = 0;
    for (int i = 0; i < kPages;) {
        if (!(cached[i] & 1)) {
            i++;
            continue;
        }
        int e = i;
        while (e < kPages && (cached[e] & 1)) e++;
        const uint64_t len = (uint64_t)(e - i);
        resident += len, calls += (len + most - 1) / most, longest = len > longest ? len : longest;
        i = e;
    }
    if ((cached[5] & 1) || (cached[26] & 1))
        fprintf(stderr, "code_warm_pass: the kernel caches the unwritten pages too (large folios): runs from mincore\n");
    CHECK(resident >= kPages - 2 && longest > most);   /* (a run over the cap, whatever the folios) */
    for (int populate = populate_supported(); populate >= 0; populate--) {
        CHECK(!madvise(map, (size_t)page * kPages, MADV_DONTNEED));
        populate_calls = populate_failed = populate_most = 0;
        CHECK(warm_range((uintptr_t)map, (uintptr_t)map + (uint64_t)page * kPages, page, runs_vec, -1, populate) ==
              resident);
        CHECK(populate_calls == (populate ? calls : 0u));
        CHECK(populate_most == (populate ? most : 0u));   /* (no call over 64 KB, and the longest run cut at it) */
        CHECK(populate_failed == 0);   /* (each call took its run: a kernel that refused them all would pass by the copy) */
        for (int i = 0; i < kPages; i++) CHECK(present(pagemap, map + (size_t)i * page, page) == (cached[i] & 1));
    }
    /* a page of a run made unreadable (EINVAL) or unmapped (ENOMEM) between mincore and the touch: the call fails, the
       run is copied, the pages around it still touched and counted. (With 64 KB pages a call is one page, so the failed
       call holds only the bad page and the copy has nothing to add: these prove the copy with smaller pages) */
    if (populate_supported()) {
        CHECK(!madvise(map, (size_t)page * kPages, MADV_DONTNEED));
        CHECK(!mincore(map, (size_t)page * kPages, runs_vec));
        CHECK(!mprotect(map + 2 * (size_t)page, (size_t)page, PROT_NONE));
        populate_failed = 0;
        CHECK(touch_runs((uintptr_t)map, runs_vec, 5, page, -1) == 4);
        CHECK(populate_failed == 1);
        CHECK(present(pagemap, map, page) == 1 && present(pagemap, map + 4 * (size_t)page, page) == 1);
        CHECK(!madvise(map + 8 * (size_t)page, (size_t)page * 8, MADV_DONTNEED));
        CHECK(!mincore(map + 8 * (size_t)page, (size_t)page * 8, runs_vec));
        CHECK(!munmap(map + 10 * (size_t)page, (size_t)page));
        populate_failed = 0;
        CHECK(touch_runs((uintptr_t)(map + 8 * (size_t)page), runs_vec, 5, page, -1) == 4);
        CHECK(populate_failed == 1);
        CHECK(present(pagemap, map + 8 * (size_t)page, page) == 1 && present(pagemap, map + 12 * (size_t)page, page) == 1);
        const int sandbox = sandboxed_copy(page);
        if (sandbox == 77) fprintf(stderr, "code_warm_pass: the sandboxed copy not tested (no seccomp filter or /proc/self/mem here)\n");
        else CHECK(sandbox == 0);
    }
    close(pagemap);
    munmap(map, (size_t)page * kPages);
    close(file);

    Mapping m = {mmap(NULL, (size_t)page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), (size_t)page};
    CHECK(m.address != MAP_FAILED);
    *(volatile char *)m.address = 1;
    pthread_t thread;
    CHECK(!pthread_create(&thread, NULL, unload, &m));
    for (int i = 0; i < 10000; i++)   /* (both ways: an unmap between mincore and the touch faults neither) */
        warm_range((uintptr_t)m.address, (uintptr_t)m.address + m.size, page, vec, -1, (i & 1) && populate_supported());
    CHECK(!pthread_join(thread, NULL));
    munmap(m.address, m.size);
    return 0;
}
