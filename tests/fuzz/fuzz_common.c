// The parts of the host that the co-op sources call and a harness does not link: the log (silent unless FZ_LOG is set, for a
// crash being looked at), the options file (empty), and the signature hook of fuzz_common.h.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../host/coop_proto.h"
#include "fuzz_common.h"

int fz_sig_mode;

int fz_sign_check(const uint8_t sig[64], const uint8_t pk[32], const void *msg, size_t n) {
    if (fz_sig_mode == 0) return coop_sign_check(sig, pk, msg, n);
    if (fz_sig_mode == 2) return !(sig[0] & 1);
    return 1;
}

void hos_log(const char *fmt, ...) {
    static int on = -1;
    if (on < 0) on = getenv("FZ_LOG") != NULL;
    if (!on) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}
void hos_log_flush(void) {}
int hos_ini_text(const char *key, char *out, size_t size) { (void)key, (void)out, (void)size; return 0; }
int hos_ini_option(const char *key, int otherwise) { (void)key; return otherwise; }

int fz_logging(void) {
    static int on = -1;
    if (on < 0) on = getenv("FZ_LOG") != NULL;
    return on;
}
