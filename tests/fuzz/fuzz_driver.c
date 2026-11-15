// The fallback driver for a compiler without libFuzzer, and the replay driver for a crash found by one: main() for a harness's
// LLVMFuzzerTestOneInput. Built with -fsanitize-coverage=inline-8bit-counters, it keeps an input that reaches code no earlier
// one did, as libFuzzer does, so the mutation loop is guided; without that flag it mutates blind. Deterministic: the same
// arguments make the same run.
//
//   fuzz_x [-runs=N] [-max_total_time=S] [-seed=N] [-max_len=N] [file-or-directory ...]
//
// Every file (and every file in a directory) runs first. With -runs or -max_total_time it then mutates what it kept.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
int LLVMFuzzerInitialize(int *argc, char ***argv) __attribute__((weak));
void __sanitizer_set_death_callback(void (*callback)(void));

// The input being run, written to a file when it brings the process down, as libFuzzer does: a crash can be replayed with
// "fuzz_x crash-file".
static const uint8_t *current;
static size_t current_n;
static void dump_current(void) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < current_n; i++) h = (h ^ current[i]) * 1099511628211ull;
    char name[64];
    snprintf(name, sizeof name, "crash-%016llx", (unsigned long long)h);
    FILE *f = fopen(name, "wb");
    if (f) fwrite(current, 1, current_n, f), fclose(f);
    fprintf(stderr, "the input that did it is in %s\n", name);
}
static void on_signal(int sig) {
    dump_current();
    signal(sig, SIG_DFL);
    raise(sig);
}

static uint8_t *cov_start, *cov_stop, *seen;
void __sanitizer_cov_8bit_counters_init(uint8_t *start, uint8_t *stop) {
    cov_start = start, cov_stop = stop;
    seen = calloc((size_t)(stop - start), 1);
}

typedef struct { uint8_t *p; size_t n; } Input;
static Input *corpus;
static size_t ncorpus, cap_corpus;
static uint64_t rng = 0x9E3779B97F4A7C15ull;
static size_t max_len = 1400;

static uint64_t rnd(void) {
    rng ^= rng >> 12, rng ^= rng << 25, rng ^= rng >> 27;
    return rng * 0x2545F4914F6CDD1Dull;
}

// Runs one input; 1 when it reached counters no earlier input did.
static int run(const uint8_t *p, size_t n) {
    if (cov_start) memset(cov_start, 0, (size_t)(cov_stop - cov_start));
    current = p, current_n = n;
    LLVMFuzzerTestOneInput(p, n);
    int fresh = 0;
    for (uint8_t *c = cov_start; c && c < cov_stop; c++)
        if (*c && !seen[c - cov_start]) seen[c - cov_start] = 1, fresh = 1;
    return fresh;
}

static void keep(const uint8_t *p, size_t n) {
    if (ncorpus == cap_corpus) corpus = realloc(corpus, (cap_corpus = cap_corpus ? cap_corpus * 2 : 64) * sizeof *corpus);
    corpus[ncorpus].p = malloc(n ? n : 1);
    memcpy(corpus[ncorpus].p, p, n);
    corpus[ncorpus++].n = n;
}

static void load(const char *path) {
    struct stat st;
    if (stat(path, &st)) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(2);
    }
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        struct dirent *e;
        char names[4096][256];
        size_t count = 0;
        while (d && (e = readdir(d)) && count < 4096)
            if (e->d_name[0] != '.') snprintf(names[count++], sizeof names[0], "%s", e->d_name);
        if (d) closedir(d);
        for (size_t i = 0; i < count; i++)   // (sorted, so that the run does not depend on the folder's order)
            for (size_t j = i + 1; j < count; j++)
                if (strcmp(names[j], names[i]) < 0) {
                    char t[256];
                    memcpy(t, names[i], 256), memcpy(names[i], names[j], 256), memcpy(names[j], t, 256);
                }
        for (size_t i = 0; i < count; i++) {
            char full[4096];
            snprintf(full, sizeof full, "%s/%s", path, names[i]);
            load(full);
        }
        return;
    }
    FILE *f = fopen(path, "rb");
    if (!f) return;
    uint8_t *buf = malloc((size_t)st.st_size + 1);
    size_t n = fread(buf, 1, (size_t)st.st_size, f);
    fclose(f);
    run(buf, n);
    keep(buf, n);
    free(buf);
}

static const uint8_t interesting[] = {0, 1, 2, 3, 4, 7, 8, 15, 16, 17, 31, 32, 63, 64, 127, 128, 129, 191, 192, 255};

static size_t mutate(uint8_t *b, size_t n, size_t cap) {
    int rounds = 1 + (int)(rnd() % 4);
    for (int r = 0; r < rounds; r++) {
        switch (rnd() % 9) {
        case 0: if (n) b[rnd() % n] ^= (uint8_t)(1u << (rnd() % 8)); break;
        case 1: if (n) b[rnd() % n] = (uint8_t)rnd(); break;
        case 2: if (n) b[rnd() % n] = interesting[rnd() % sizeof interesting]; break;
        case 3: if (n) { size_t at = rnd() % n; b[at] = (uint8_t)(b[at] + (int)(rnd() % 9) - 4); } break;
        case 4:   // insert a few bytes
            if (n < cap) {
                size_t at = n ? rnd() % (n + 1) : 0, k = 1 + rnd() % 8;
                if (n + k > cap) k = cap - n;
                memmove(b + at + k, b + at, n - at);
                for (size_t i = 0; i < k; i++) b[at + i] = (uint8_t)rnd();
                n += k;
            }
            break;
        case 5:   // delete a few
            if (n) {
                size_t at = rnd() % n, k = 1 + rnd() % 8;
                if (at + k > n) k = n - at;
                memmove(b + at, b + at + k, n - at - k);
                n -= k;
            }
            break;
        case 6:   // copy a block over another place
            if (n > 1) {
                size_t from = rnd() % n, to = rnd() % n, k = 1 + rnd() % 16;
                if (from + k > n) k = n - from;
                if (to + k > n) k = n - to;
                memmove(b + to, b + from, k);
            }
            break;
        case 7:   // splice from another kept input
            if (ncorpus) {
                const Input *o = &corpus[rnd() % ncorpus];
                if (o->n) {
                    size_t from = rnd() % o->n, k = 1 + rnd() % (o->n - from), at = n ? rnd() % (n + 1) : 0;
                    if (at + k > cap) k = cap - at;
                    if (at + k > n) n = at + k;
                    memcpy(b + at, o->p + from, k);
                }
            }
            break;
        default:   // a 16 or 32 bit value written whole
            if (n >= 4) {
                size_t at = rnd() % (n - 3);
                uint32_t v = (uint32_t)rnd();
                memcpy(b + at, &v, rnd() % 2 ? 4 : 2);
            }
            break;
        }
    }
    return n;
}

int main(int argc, char **argv) {
    unsigned long long runs = 0, seconds = 0;
    __sanitizer_set_death_callback(dump_current);
    signal(SIGABRT, on_signal), signal(SIGSEGV, on_signal), signal(SIGBUS, on_signal), signal(SIGFPE, on_signal), signal(SIGILL, on_signal);
    if (LLVMFuzzerInitialize) LLVMFuzzerInitialize(&argc, &argv);
    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "-runs=", 6)) runs = strtoull(argv[i] + 6, NULL, 10);
        else if (!strncmp(argv[i], "-max_total_time=", 16)) seconds = strtoull(argv[i] + 16, NULL, 10);
        else if (!strncmp(argv[i], "-seed=", 6)) rng ^= strtoull(argv[i] + 6, NULL, 10) * 0x2545F4914F6CDD1Dull | 1;
        else if (!strncmp(argv[i], "-max_len=", 9)) max_len = strtoull(argv[i] + 9, NULL, 10);
        else if (argv[i][0] == '-') continue;   // (libFuzzer's other flags mean nothing here)
    }
    for (int i = 1; i < argc; i++)
        if (argv[i][0] != '-') load(argv[i]);
    size_t files = ncorpus;
    if (!ncorpus) keep((const uint8_t *)"", 0);
    if (!runs && !seconds) {
        printf("replayed %zu inputs\n", files);
        return 0;
    }
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    uint8_t *buf = malloc(max_len + 64);
    unsigned long long done = 0;
    for (; !runs || done < runs; done++) {
        if (seconds && (done & 255) == 0) {
            struct timespec t;
            clock_gettime(CLOCK_MONOTONIC, &t);
            if ((unsigned long long)(t.tv_sec - t0.tv_sec) >= seconds) break;
        }
        const Input *from = &corpus[rnd() % ncorpus];
        size_t n = from->n < max_len ? from->n : max_len;
        memcpy(buf, from->p, n);
        n = mutate(buf, n, max_len);
        if (run(buf, n) && ncorpus < 100000) keep(buf, n);
    }
    printf("ran %llu mutations of %zu inputs, kept %zu\n", done, files, ncorpus);
    return 0;
}
