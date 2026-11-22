/* The unsafe tier's raw access (Modding API spec 8.3, 12.4, 12.5; plan M11; assets/modding/docs/unsafe.md): longshot/memory, the
   running game's memory by guest address, and longshot/romfs, the game's files as it is served them. Behind memory.read,
   memory.write and romfs.read, which the generated thunks check first, and which the manifest reader never lets a mod hold
   with net: or session (host/mod_manifest.c: raw game data stays on the PC).

   The map (host/hos_mem.c hos_mem_part): every range is checked at the call, wholly inside one part of the game's memory,
   never across two:

     the image's segments, by the kernel's permissions (gen/hos_image.c hos_region_perm): each module's code (r-x),
     read-only data (r--) and data with its zeroed data (rw-); the heap as far as it has grown; each address region the
     game mapped. Longshot's own objects (the system region) and anything unmapped are refused (MemoryError "system",
     "unmapped"), never faulted.

   Reads (memory.read) copy at the call: a frozen ArrayBuffer of the mod's (bindings.c), at most MODMEM_READ_MAX bytes. The
   game's threads may be writing the same bytes: a read is not a snapshot of one moment, as a debugger's peek is not. A part
   can have pages with no memory behind them now (on Windows the heap is committed as the game touches it, and pages it
   gives back are decommitted): the copy says so (hos_mem_copy_out: it neither commits nor faults), and the read is a
   MemoryError "unmapped", never bytes nothing filled. tests/test_mod_memory_backing.py.

   Writes (memory.write) are the existing deny list's rule taken to memory: the game's code is compiled ahead of time (a write
   there would change bytes nothing runs, and cheats.c refuses the same), and read-only data is the game's constants: both are
   refused ("code", "readOnly"), as are Longshot's own objects and unmapped ranges. A write that passes is copied and queued;
   the queue is made at the frame's serial point after the update listeners, with the flags' writes (modrt_memory_apply,
   after modrt_writes_apply: host/modapi/loader.c), in the order of the calls. Each is checked again then: a region the game
   unmapped since, or a page of it given back, is dropped and logged. MODMEM_WRITES and MODMEM_WRITE_BYTES a frame for a mod (LimitError past them). Every
   write is logged at debug, a mod's first at info, as writes.c does.

   romfs.read: the path checked as a RomFS path (no leading '/', no '.' or '..' part, no '\\', no empty part, UTF-8), the file the
   game is served for it (host/romfs_layers.c hos_romfs_resolve: a mod's layer, or the dump's RomFS folder), read at the call
   from offset, at most MODMEM_ROMFS_MAX bytes. A path the game is served nothing for is UnknownNameError (list "romfs"). */
#include "modrt_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MODMEM_READ_MAX 65536
#define MODMEM_WRITES 64                  /* a mod's writes a frame */
#define MODMEM_WRITE_BYTES (256u << 10)   /* their bytes */
#define MODMEM_QUEUE 512                  /* every mod's together */
#define MODMEM_ROMFS_MAX ((size_t)4 << 20)
#define MODMEM_REGIONS 4096

static const char *const part_names[] = {"unmapped", "code", "readOnly", "data", "heap", "region", "system"};

static lsapi_status refuse(lsapi_ctx *ctx, uint64_t addr, uint64_t n, const char *reason, const char *what) {
    char at[24];
    snprintf(at, sizeof at, "0x%llx", (unsigned long long)addr);
    modrt_error_fields(ctx, at, reason);
    modrt_message(ctx, "0x%llx..0x%llx %s", (unsigned long long)addr, (unsigned long long)(addr + n), what);
    return LSAPI_E_MEMORY;
}

/* The part [addr, addr + n) lies in, refused unless a mod may read it (write: write it); LSAPI_OK with *part */
static lsapi_status check(lsapi_ctx *ctx, int64_t address, int64_t length, int write, int *part) {
    if (address < 0) {
        modrt_message(ctx, "address %lld is not a guest address (0 or more)", (long long)address);
        return LSAPI_E_ARGUMENT;
    }
    if (length < 1 || length > MODMEM_READ_MAX) {
        modrt_message(ctx, "%s %lld bytes: 1 to %d at once", write ? "writes" : "reads", (long long)length, MODMEM_READ_MAX);
        return LSAPI_E_ARGUMENT;
    }
    const uint64_t a = (uint64_t)address, n = (uint64_t)length;
    const int p = hos_mem_part(a, n);
    *part = p;
    if (p == HOS_MEM_PART_NONE)
        return refuse(ctx, a, n, "unmapped", "is not memory the game was given in one piece (memory.regions() lists it)");
    if (p == HOS_MEM_PART_SYSTEM) return refuse(ctx, a, n, "system", "is Longshot's own memory, not the game's");
    if (write && p == HOS_MEM_PART_CODE)
        return refuse(ctx, a, n, "code", "is the game's code: it is compiled ahead of time, so writing it changes nothing that "
                                         "runs (an ExeFS patch or a site of the mod's sites.toml is the way)");
    if (write && p == HOS_MEM_PART_READ_ONLY) return refuse(ctx, a, n, "readOnly", "is the game's read-only data");
    return LSAPI_OK;
}

/* ---- reads ---- */

static uint8_t read_buf[MODMEM_READ_MAX];   /* (the main thread's: a result is copied into the script before the next call) */

lsapi_status lsapi_impl_memory_read(lsapi_ctx *ctx, int64_t address, int64_t length, lsapi_bytes *out) {
    int part;
    const lsapi_status st = check(ctx, address, length, 0, &part);
    if (st != LSAPI_OK) return st;
    if (!hos_mem_copy_out((uint64_t)address, read_buf, (uint64_t)length))
        return refuse(ctx, (uint64_t)address, (uint64_t)length, "unmapped",
                      "has pages with no memory behind them now (the game has not used them, or gave them back)");
    out->ptr = read_buf, out->len = (size_t)length;
    return LSAPI_OK;
}

static lsapi_memory_region regions[MODMEM_REGIONS];

lsapi_status lsapi_impl_memory_regions(lsapi_ctx *ctx, lsapi_memory_region_list *out) {
    (void)ctx;
    static uint64_t start[MODMEM_REGIONS], size[MODMEM_REGIONS];
    static int kind[MODMEM_REGIONS];
    int n = hos_mem_parts(start, size, kind, MODMEM_REGIONS);
    if (n > MODMEM_REGIONS) n = MODMEM_REGIONS;
    int k = 0;
    for (int i = 0; i < n; i++) {
        lsapi_memory_kind mk;
        switch (kind[i]) {
        case HOS_MEM_PART_CODE: mk = LSAPI_MEMORY_KIND_CODE; break;
        case HOS_MEM_PART_READ_ONLY: mk = LSAPI_MEMORY_KIND_READ_ONLY; break;
        case HOS_MEM_PART_DATA: mk = LSAPI_MEMORY_KIND_DATA; break;
        case HOS_MEM_PART_HEAP: mk = LSAPI_MEMORY_KIND_HEAP; break;
        case HOS_MEM_PART_REGION: mk = LSAPI_MEMORY_KIND_REGION; break;
        default: continue;   /* (Longshot's own: never listed) */
        }
        if (!size[i] || start[i] > (uint64_t)LSAPI_INT_MAX || size[i] > (uint64_t)LSAPI_INT_MAX) continue;
        regions[k++] = (lsapi_memory_region){(int64_t)start[i], (int64_t)size[i], mk,
                                             mk != LSAPI_MEMORY_KIND_CODE && mk != LSAPI_MEMORY_KIND_READ_ONLY};
    }
    out->ptr = regions, out->len = (size_t)k;
    return LSAPI_OK;
}

/* ---- writes: checked at the call, made after update ---- */

typedef struct {
    ModRt *mod;
    uint64_t addr;
    uint32_t len;
    uint8_t *data;
} Write;
static Write queue[MODMEM_QUEUE];
static int nqueue;

lsapi_status lsapi_impl_memory_write(lsapi_ctx *ctx, int64_t address, lsapi_bytes data) {
    int part;
    lsapi_status st = check(ctx, address, (int64_t)data.len, 1, &part);
    if (st != LSAPI_OK) return st;
    ModRt *m = ctx->mod;
    int writes = 0;
    size_t bytes = 0;
    for (int i = 0; i < nqueue; i++)
        if (queue[i].mod == m) writes++, bytes += queue[i].len;
    if (writes >= MODMEM_WRITES || bytes + data.len > MODMEM_WRITE_BYTES || nqueue >= MODMEM_QUEUE) {
        modrt_message(ctx, "a mod writes at most %d times and %u KB a frame (this frame's are made after update)", MODMEM_WRITES,
                      MODMEM_WRITE_BYTES >> 10);
        return LSAPI_E_LIMIT;
    }
    uint8_t *copy = (uint8_t *)malloc(data.len);
    if (!copy) {
        modrt_message(ctx, "out of memory");
        return LSAPI_E_LIMIT;
    }
    memcpy(copy, data.ptr, data.len);
    queue[nqueue++] = (Write){m, (uint64_t)address, (uint32_t)data.len, copy};
    return LSAPI_OK;
}

void modrt_memory_apply(void) {
    for (int i = 0; i < nqueue; i++) {
        Write *w = &queue[i];
        const int p = w->mod->stopped ? -1 : hos_mem_part(w->addr, w->len);
        const int writable = p == HOS_MEM_PART_DATA || p == HOS_MEM_PART_HEAP || p == HOS_MEM_PART_REGION;
        if (writable && !hos_mem_copy_in(w->addr, w->data, w->len)) {
            hos_log_at(MODRT_LOG_WARN, "mod runtime: %s: its write of %u bytes at 0x%llx is dropped: a page of it has no memory "
                       "behind it now", w->mod->id, w->len, (unsigned long long)w->addr);
        } else if (writable) {
            hos_log_at(w->mod->writes++ ? MODRT_LOG_DEBUG : MODRT_LOG_INFO,
                       "mod runtime: %s changed the game's memory: %u bytes at 0x%llx", w->mod->id, w->len,
                       (unsigned long long)w->addr);
        } else if (p >= 0) {
            hos_log_at(MODRT_LOG_WARN, "mod runtime: %s: its write of %u bytes at 0x%llx is dropped: the range is %s now",
                       w->mod->id, w->len, (unsigned long long)w->addr,
                       (unsigned)p < sizeof part_names / sizeof *part_names ? part_names[p] : "?");
        }
        free(w->data);
    }
    nqueue = 0;
}

void modrt_memory_gone(ModRt *m) {
    int k = 0;
    for (int i = 0; i < nqueue; i++) {
        if (queue[i].mod == m) free(queue[i].data);
        else queue[k++] = queue[i];
    }
    nqueue = k;
}

/* ---- the RomFS ---- */

/* A RomFS path as the game names its files: parts of UTF-8 text between single '/', none of them "." or "..", none empty, no
   '\\' or ':' (no drive, no mount) and no control character */
static int romfs_path_ok(lsapi_str p) {
    if (!p.len || p.len > 512 || p.ptr[0] == '/' || p.ptr[p.len - 1] == '/' || !modrt_utf8(p.ptr, p.len)) return 0;
    size_t part = 0;
    for (size_t i = 0; i <= p.len; i++) {
        const unsigned char c = i < p.len ? (unsigned char)p.ptr[i] : '/';
        if (c == '/') {
            const char *s = p.ptr + i - part;
            if (!part || (part == 1 && s[0] == '.') || (part == 2 && s[0] == '.' && s[1] == '.')) return 0;
            part = 0;
            continue;
        }
        if (c < 0x20 || c == 0x7f || c == '\\' || c == ':') return 0;
        part++;
    }
    return 1;
}

/* The host file the game is served for the path (a mod's layer, else the dump's RomFS folder), opened: NULL when none */
static FILE *romfs_open(lsapi_str path, char *host, size_t cap) {
    char rel[520];
    memcpy(rel, path.ptr, path.len);
    rel[path.len] = 0;
    if (!hos_romfs_resolve(rel, host, cap)) {
        if (!hos_romfs_dir || (size_t)snprintf(host, cap, "%s/%s", hos_romfs_dir, rel) >= cap) return NULL;
    }
    FILE *f = fopen(host, "rb");   /* (a UTF-8 path: the game's code page is UTF-8, tests/test_utf8_paths.py) */
    return f;
}

static int64_t file_size(FILE *f) {
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END)) return -1;
    const int64_t n = _ftelli64(f);
#else
    if (fseeko(f, 0, SEEK_END)) return -1;
    const int64_t n = (int64_t)ftello(f);
#endif
    return n;
}

static int file_seek(FILE *f, int64_t at) {
#ifdef _WIN32
    return !_fseeki64(f, at, SEEK_SET);
#else
    return !fseeko(f, (off_t)at, SEEK_SET);
#endif
}

static uint8_t *romfs_buf;   /* (the last read's bytes, kept for the result until the next read: main thread) */

lsapi_status lsapi_impl_romfs_read(lsapi_ctx *ctx, lsapi_str path, const lsapi_romfs_read *options, lsapi_bytes *out) {
    if (!romfs_path_ok(path)) {
        modrt_message(ctx, "\"%.*s\" is not a RomFS path (folders joined by '/', no leading '/', no '.' or '..')",
                      (int)(path.len > 200 ? 200 : path.len), path.ptr);
        return LSAPI_E_ARGUMENT;
    }
    const int64_t offset = options->has_offset ? options->offset : 0;
    const int64_t want = options->has_length ? options->length : (int64_t)MODMEM_ROMFS_MAX;
    if (offset < 0 || want < 0) {
        modrt_message(ctx, "offset and length are 0 or more");
        return LSAPI_E_ARGUMENT;
    }
    if (want > (int64_t)MODMEM_ROMFS_MAX) {
        modrt_message(ctx, "at most %zu bytes a read (4 MiB): read a larger file in parts, with offset", MODMEM_ROMFS_MAX);
        return LSAPI_E_LIMIT;
    }
    char host[1024];
    FILE *f = romfs_open(path, host, sizeof host);
    if (!f) {
        modrt_message(ctx, "the game is served no file \"%.*s\"", (int)(path.len > 200 ? 200 : path.len), path.ptr);
        return LSAPI_E_UNKNOWN_NAME;
    }
    const int64_t size = file_size(f);
    if (size < 0) {
        fclose(f);
        modrt_message(ctx, "\"%.*s\" cannot be read", (int)(path.len > 200 ? 200 : path.len), path.ptr);
        return LSAPI_E_UNKNOWN_NAME;
    }
    if (!options->has_length && size - (offset < size ? offset : size) > (int64_t)MODMEM_ROMFS_MAX) {
        fclose(f);
        modrt_message(ctx, "\"%.*s\" is %lld bytes, more than the %zu a read takes: read it in parts (offset, length)",
                      (int)(path.len > 200 ? 200 : path.len), path.ptr, (long long)size, MODMEM_ROMFS_MAX);
        return LSAPI_E_LIMIT;
    }
    const int64_t n = offset >= size ? 0 : (size - offset < want ? size - offset : want);
    free(romfs_buf);
    romfs_buf = (uint8_t *)malloc(n ? (size_t)n : 1);
    size_t got = 0;
    if (romfs_buf && n && file_seek(f, offset)) got = fread(romfs_buf, 1, (size_t)n, f);
    fclose(f);
    if (!romfs_buf || got != (size_t)n) {
        modrt_message(ctx, "\"%.*s\" could not be read whole", (int)(path.len > 200 ? 200 : path.len), path.ptr);
        return LSAPI_E_LIMIT;
    }
    out->ptr = romfs_buf, out->len = (size_t)n;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_romfs_size(lsapi_ctx *ctx, lsapi_str path, bool *present, int64_t *out) {
    if (!romfs_path_ok(path)) {
        modrt_message(ctx, "\"%.*s\" is not a RomFS path (folders joined by '/', no leading '/', no '.' or '..')",
                      (int)(path.len > 200 ? 200 : path.len), path.ptr);
        return LSAPI_E_ARGUMENT;
    }
    char host[1024];
    FILE *f = romfs_open(path, host, sizeof host);
    *present = false;
    if (!f) return LSAPI_OK;
    const int64_t size = file_size(f);
    fclose(f);
    if (size >= 0) *present = true, *out = size;
    return LSAPI_OK;
}
