/* (longshot) No shared memory in a core dump (Linux). The guest window is a memfd's, mapped shared (host/hos_main.c
   reserve_guest: when udmabuf can be used, and always with the renderer's process), and the kernel counts a memfd's
   shared mapping as shared anonymous memory, which the default /proc/self/coredump_filter (0x33) dumps whole: every page
   of the 512 GB window read for the dump, holes and all. An 8 GB window took 42 s to dump on this PC, so a crash with
   the whole window would hold the process for most of an hour. 0x31 keeps private anonymous memory, the ELF headers and
   private huge pages: the crash record is the builder's (host/hos_crash_record.h) in any case.
   tests/test_core_filter.py checks it; build_core::render_proc's role sets the same for the renderer's process. */
#pragma once
#ifdef __linux__
#include <fcntl.h>
#include <unistd.h>
static inline int hos_core_without_shared(void) {
    const int fd = open("/proc/self/coredump_filter", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    const int ok = write(fd, "0x31", 4) == 4;
    close(fd);
    return ok;
}
#endif
