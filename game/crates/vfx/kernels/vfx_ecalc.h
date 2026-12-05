#ifndef VFX_ECALC_H
#define VFX_ECALC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void *(*EcalcRange)(uint64_t address, uint64_t bytes);

enum EcalcPass { ECALC_CLOCKS, ECALC_LIVE_LIST };
enum EcalcReason { ECALC_DONE, ECALC_RANGE, ECALC_STORE, ECALC_RING, ECALC_ALIAS };

typedef struct EcalcCall {
    enum EcalcPass pass;
    uint64_t emitter;
    uint32_t step_bits;       /* clocks only, binary32 */
    uint32_t update_flags;    /* live list only, bit zero enables the scan */
    int fz;
    EcalcRange read_range;
    EcalcRange write_range;
} EcalcCall;

/* One invocation answers one pass. On success, writes guest memory. On a
   decline, leaves all guest bytes untouched. Sets reason on either return. */
int vfx_ecalc(const EcalcCall *call, enum EcalcReason *reason);

#ifdef __cplusplus
}
#endif
#endif
