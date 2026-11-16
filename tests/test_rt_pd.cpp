// The path-traced mode's denoiser rules (gpu/vk/rt_pd_policy.h), run on invented values. tests/test_rt_pd.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_pd_policy.h"
#include "../gpu/vk/rt_pt_policy.h"

#include <cmath>
#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace pd = mkwvk::rt_pd;
namespace pt = mkwvk::rt_pt;

static bool near(float a, float b, float tol = 1e-4f) { return std::fabs(a - b) <= tol * (1.0f + std::fabs(a) + std::fabs(b)); }

int main() {
    pd::Settings s;
    CHECK("the defaults: on, three steps, 8 frames while moving", s.on && s.passes == 3 && s.move_cap == 8 && s.keep == 2 && s.fade == 64 && s.virtual_motion);
    CHECK("the words", pd::word(s, "denoise=0") && !s.on && pd::word(s, "dnpasses=9") && s.passes == 5 && pd::word(s, "dnpasses=0") && s.passes == 0 && pd::word(s, "dncap=0") && s.move_cap == 1 &&
                           pd::word(s, "dnkeep=3") && s.keep == 3 && pd::word(s, "dnfade=2") && s.fade == 4 && pd::word(s, "dnclamp=2.5") && s.clamp_k == 2.5f && pd::word(s, "dnclamp=0") && s.clamp_k == 2.5f &&
                           pd::word(s, "dnvirtual=0") && !s.virtual_motion && !pd::word(s, "bounce=1") && !pd::word(s, "denoise"));
    CHECK("the memory: short while the camera moves, the long one when it stands", pd::cap_for(true, 1024, pd::Settings{}) == 8 && pd::cap_for(false, 1024, pd::Settings{}) == 1024 && pd::cap_for(true, 4, pd::Settings{}) == 4);
    CHECK("the history is cut once, on the first frame the camera stands", pd::keep_for(false, 1, pd::Settings{}) == 2 && pd::keep_for(false, 2, pd::Settings{}) == -1 && pd::keep_for(true, 1, pd::Settings{}) == -1 &&
                                                                          pd::keep_for(true, 0, pd::Settings{}) == -1);
    // the filter's share: all of it while the history is short, none from the fade on, monotone between: the still picture is the mean's
    CHECK("the filter's share", near(pd::filter_share(0.0f, 64), 1.0f) && near(pd::filter_share(16.0f, 64), 1.0f) && near(pd::filter_share(64.0f, 64), 0.0f) && near(pd::filter_share(1000.0f, 64), 0.0f));
    {
        float last = 2.0f;
        bool monotone = true;
        for (int n = 0; n <= 80; n++) {
            const float v = pd::filter_share(static_cast<float>(n), 64);
            monotone = monotone && v <= last + 1e-6f && v >= 0.0f && v <= 1.0f;
            last = v;
        }
        CHECK("it falls monotonely, with no step", monotone && near(pd::filter_share(40.0f, 64), 0.5f, 0.1f));
    }
    CHECK("the running mean's weight", near(pd::blend(0.0f, 1024), 1.0f) && near(pd::blend(3.0f, 1024), 0.25f) && near(pd::blend(5000.0f, 1024), 1.0f / 1024.0f) && near(pd::blend(20.0f, 8), 0.125f));
    {
        // a mean carried from a short history to a long one meets the plain mean: the same weights as the plain running mean after the history is cut to `keep`
        float plain = 0.0f, carried = 0.0f;
        float n_plain = 0.0f, n_carried = 2.0f;
        carried = 5.0f;   // (a history of 2 frames, blurred by the move: its value is off)
        for (int i = 0; i < 400; i++) {
            const float sample = 1.0f;
            plain += (sample - plain) * pd::blend(n_plain, 1024), n_plain = std::fmin(n_plain + 1.0f, 1024.0f);
            carried += (sample - carried) * pd::blend(n_carried, 1024), n_carried = std::fmin(n_carried + 1.0f, 1024.0f);
        }
        CHECK("what a cut history carried is gone after a few hundred frames, no jump on the way", std::fabs(carried - plain) < 0.05f);
    }
    CHECK("the virtual place is for smooth surfaces whose ray met something", pd::use_virtual(pd::Settings{}, 0.1f, 5.0f, 1000.0f) && !pd::use_virtual(pd::Settings{}, 0.5f, 5.0f, 1000.0f) && !pd::use_virtual(pd::Settings{}, 0.1f, 1000.0f, 1000.0f));
    CHECK("the filter's steps double", pd::atrous_step(0) == 1 && pd::atrous_step(1) == 2 && pd::atrous_step(4) == 16);
    CHECK("the denoiser's views", pd::view_of(12) == pd::View::kHistory && pd::view_of(13) == pd::View::kValid && pd::view_of(15) == pd::View::kFilteredSpecular && pd::view_of(11) == pd::View::kNone && pd::view_of(16) == pd::View::kNone &&
                                  static_cast<int>(pt::View::kHistory) == pd::kFirstView && pt::view_from("valid") == pt::View::kValid);
    // a camera that moves is no reset with the denoiser, and a sun that changes still is
    {
        pt::Camera a, b;
        a.width = b.width = 64, a.height = b.height = 64, a.view[0] = b.view[0] = 1.0f, b.eye[0] = 3.0f;
        CHECK("moving: no reset with the history carried, a reset without", pt::reset_between(a, b, false, false) == pt::Reset::kNone && pt::reset_between(a, b, false, true) == pt::Reset::kCamera);
        b.lights = 5;
        CHECK("moving and the lights changed: the lights", pt::reset_between(a, b, false, false) == pt::Reset::kLights);
    }
    std::puts("ok");
    return 0;
}
