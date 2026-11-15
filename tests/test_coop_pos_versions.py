"""POS2, POS3 and POS4 must refuse each other rather than misread a richer or poorer tail.
The frozen version-2 and version-3 parsers below are the production parsers at bfc7a99b and at 5137c513a, with only their symbols renamed.
They use unchanged wire scalar helpers from the current production translation unit.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
ROOT=Path(__file__).resolve().parents[1]
RUN_ALL_ARGS=['--cc','gcc']
C=r'''
#define _CRT_SECURE_NO_WARNINGS
#include "coop_proto.c"
#include <assert.h>
#include <stdio.h>
static int legacy_parse(const uint8_t *p, size_t n, CoopPos *out, int version) {
    if (n < POS_HEAD || p[0] != version || p[10] > COOP_POS_TEXT || n < POS_HEAD + p[10] + 17u ||
        !printable(p + POS_HEAD, p[10]))
        return 0;
    CoopPos r;
    memset(&r, 0, sizeof r);
    r.pseq = get32(p + 1), r.t_ms = get32(p + 5), r.flags = p[9];
    memcpy(r.area, p + POS_HEAD, p[10]);
    size_t at = POS_HEAD + (size_t)p[10];
    int finite = 1;
    for (int k = 0; k < 3; k++) finite &= getf(p + at + 4 * k, &r.pos[k]);
    finite &= getf(p + at + 12, &r.yaw);
    r.nslots = p[at + 16], at += 17;
    if (!finite || r.nslots > COOP_POS_SLOTS) return 0;
    for (int i = 0; i < r.nslots; i++) {
        if (at >= n || p[at] > COOP_POS_TEXT || at + 1 + p[at] + 4 > n || !printable(p + at + 1, p[at]) ||
            !getf(p + at + 1 + p[at], &r.slot[i].frame))
            return 0;
        memcpy(r.slot[i].node, p + at + 1, p[at]);
        at += 1u + p[at] + 4;
    }
    if (version == 2 && at != n) return 0;
    if (version == 3) {   // the version-3 tail: gear (sword, shield, hands) and health, nothing after
        if (at + 7 != n || (p[at + 2] & ~COOP_HAND_MASK)) return 0;
        r.sword = p[at], r.shield = p[at + 1], r.hands = p[at + 2];
        r.health_q = get16(p + at + 3), r.max_health_q = get16(p + at + 5);
        if (r.health_q > r.max_health_q || r.max_health_q > COOP_POS_HEALTH_MAX) return 0;
    }
    *out = r;
    return 1;
}
int main(void) {
    CoopPos pose={.pseq=42,.t_ms=200,.flags=COOP_POS_IN_WORLD,.area="Fixture",.pos={1,2,3},.nslots=1,
                  .slot={{"Walk",2}},.health_q=9,.max_health_q=12,.tunic=COOP_TUNIC_GORON,.boots=COOP_BOOTS_IRON,.mask=COOP_MASK_BUNNY},out;
    uint8_t current[COOP_MAX_MESSAGE],old[COOP_MAX_MESSAGE];
    const size_t n=coop_pos_pack(current,sizeof current,&pose);
    assert(n && coop_pos_parse(current,n,&out) && out.tunic==COOP_TUNIC_GORON && out.boots==COOP_BOOTS_IRON && out.mask==COOP_MASK_BUNNY);
    assert(!legacy_parse(current,n,&out,3) && !legacy_parse(current,n,&out,2));
    // Three outfit bytes close the tail: version 3 is the same message without them, version 2 also without gear and health.
    memcpy(old,current,n-3);old[0]=3;
    assert(legacy_parse(old,n-3,&out,3) && out.pseq==42 && out.nslots==1 && out.slot[0].frame==2 && out.max_health_q==12);
    assert(!coop_pos_parse(old,n-3,&out));
    old[0]=COOP_POS_VERSION;assert(!coop_pos_parse(old,n-3,&out));
    memcpy(old,current,n-10);old[0]=2;
    assert(legacy_parse(old,n-10,&out,2) && out.pseq==42);
    assert(!coop_pos_parse(old,n-10,&out));
    old[0]=COOP_POS_VERSION;assert(!coop_pos_parse(old,n-10,&out));
    current[0]=3;assert(!legacy_parse(current,n,&out,3));assert(!coop_pos_parse(current,n,&out));
    current[0]=2;assert(!legacy_parse(current,n,&out,2));
    puts("PASS POS versions: frozen v2 and v3 accept their own, refuse v4; current v4 accepts v4 and refuses v3 and v2; changing only the version cannot bypass length checks");
}
'''
def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--cc',default=os.environ.get('CC','gcc'));a=p.parse_args()
    with tempfile.TemporaryDirectory(prefix='coop-pos-versions-') as tmp:
        d=Path(tmp);(d/'test.c').write_text(C)
        subprocess.run([a.cc,'-std=gnu11','-Wall','-Wextra','-Werror','-I'+str(ROOT/'host'),str(d/'test.c'),str(ROOT/'third_party/monocypher/monocypher.c'),'-o',str(d/'test')],check=True)
        subprocess.run([str(d/'test')],check=True)
if __name__=='__main__':main()
