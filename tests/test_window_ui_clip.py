"""A resized marked canvas keeps its partial scissor aligned with its projection."""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from compiler_command import compiler_command, parse_compiler  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=None)
    args = parser.parse_args()
    cc = parse_compiler(args.cc) if args.cc else compiler_command("CC", "gcc", "clang")
    if not cc or not cc[0]:
        raise SystemExit("missing C compiler (set CC or install gcc or clang)")
    source = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include "gpu/vk/ui_squeeze.h"
int main(void) {
    // The same canvas-space clip, projected with the old and live scales.
    const float scales[][2] = {{1.1851852f, .8831169f}, {.75f, 1}, {1, 1}};
    for (int from=0; from<3; ++from) for (int to=0; to<3; ++to) {
        for (int axis=0; axis<2; ++axis) {
            const float old=scales[from][axis], live=scales[to][axis];
            const float center=1000, start=1300, end=1500;
            int32_t lo=(int32_t)floorf(center+(start-center)*old);
            uint32_t size=(uint32_t)ceilf(center+(end-center)*old)-lo;
            ui_clip_axis(&lo,&size,0,2000,2000,live/old);
            assert(lo <= center+(start-center)*live+1);
            assert(lo+size >= center+(end-center)*live-1);
            assert(fabsf(lo-(center+(start-center)*live)) < 3);
            assert(fabsf(lo+size-(center+(end-center)*live)) < 3);
        }
    }
    // A whole-picture clip is still the whole picture, not squeezed to a band.
    int32_t start=0; uint32_t size=2000;
    ui_clip_axis(&start,&size,0,2000,2000,.5f);
    assert(start==0 && size==2000);
    // Observed minimap scissor after a tall -> wide resize. The game already
    // clipped its far edge at 1920; reprojecting that clipped edge loses the map.
    start=1880;size=40;
    ui_clip_axis(&start,&size,0,1920,1920,.75f/1.1851852f);
    assert(start==1542 && start+size==1920);
    // The corresponding top/left clipped half spaces stay clipped at the target.
    start=0;size=40;
    ui_clip_axis(&start,&size,0,1920,1920,.75f/1.1851852f);
    assert(start==0 && size==378);
    // Nonzero viewport origins and clipping at the target's boundary.
    start=1300;size=200;
    ui_clip_axis(&start,&size,200,1600,2000,1.5f);
    assert(start==1450 && size==300);
    start=1900;size=100;
    ui_clip_axis(&start,&size,0,2000,2000,2);
    assert(start==2000 && size==0);
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="window-ui-clip-") as tmp:
        path=Path(tmp); (path/'test.c').write_text(source)
        exe = path / 'test.exe'
        subprocess.run(cc + ['-std=c11','-Wall','-Wextra','-Werror','-I',str(ROOT),str(path/'test.c'),'-lm','-o',str(exe)],check=True)
        subprocess.run([str(exe)],check=True)
    print('PASS: partial UI scissors follow both projection axes; whole-picture scissors stay whole')


if __name__ == '__main__':
    main()
