// The per-program fade reader (gpu/vk/rt_fade_spirv.h) on modules glslang makes from fragment stages of our own that have the shape of the game's cut-out programs, and the rule that uses it
// (gpu/vk/rt_fade_rule.h). argv[1]: the folder tests/test_rt_fadeout.py compiled the fixtures into (<name>.spv). No game file, no Vulkan.
#include "../gpu/vk/rt_fade_rule.h"
#include "../gpu/vk/rt_fade_spirv.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::rt_fade_spirv;

static std::vector<uint32_t> load(const std::string& dir, const char* name) {
    std::ifstream in(dir + "/" + name + ".spv", std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<uint32_t> w(bytes.size() / 4);
    std::memcpy(w.data(), bytes.data(), w.size() * 4);
    return w;
}

static Decoded read(const std::string& dir, const char* name) {
    const std::vector<uint32_t> w = load(dir, name);
    return w.empty() ? Decoded{} : decode(w.data(), w.size());
}

/// A draw's constant words by block and word, floats
struct Words {
    std::map<std::pair<uint32_t, uint32_t>, float> f;
    Env env() const {
        return Env{[this](uint32_t block, uint32_t word) {
            const auto it = f.find({block, word});
            uint32_t v = 0;
            if (it != f.end()) std::memcpy(&v, &it->second, 4);
            return v;
        }};
    }
};

static bool has(const Decoded& d, uint32_t block, uint32_t word) {
    for (const auto& w : d.words)
        if (w.first == block && w.second == word) return true;
    return false;
}

int main(int argc, char** argv) {
    if (argc < 2) return std::fprintf(stderr, "usage: test_rt_fadeout <folder of fixtures>\n"), 2;
    const std::string dir = argv[1];
    const float far3[3] = {0, 0, 40}, near3[3] = {0, 0, 3};

    // a plain alpha test: decoded, nothing extra, a share of 0 whatever the places
    {
        const Decoded d = read(dir, "plain");
        CHECK("plain decodes", d.ok && d.alpha_ref);
        CHECK("plain has no extra term", !d.extra() && d.text() == "alpha only");
        Words w;
        w.f[{5, 108}] = 0.5f;
        CHECK("plain share is 0", share_at(d, w.env(), far3) == 0.0f);
    }
    // a distance term of the camera-relative place with the camera's own word: the share is what the distance says
    {
        const Decoded d = read(dir, "distance");
        CHECK("distance decodes", d.ok && d.alpha_ref && d.rel_pos);
        CHECK("distance names its words", has(d, 5, 41) && has(d, 4, 16) && !has(d, 5, 108) && d.text().find("in_attr2") != std::string::npos);
        Words w;
        w.f[{5, 108}] = 0.5f, w.f[{5, 41}] = 20.0f, w.f[{4, 16}] = 5.0f;   // (the model is faded out past 25 m)
        CHECK("drawn at 3 m", share_at(d, w.env(), near3) == 0.0f);
        CHECK("nothing drawn at 40 m", share_at(d, w.env(), far3) == 1.0f);
        w.f[{5, 41}] = 100.0f;
        CHECK("drawn at 40 m with the word raised", share_at(d, w.env(), far3) == 0.0f);
    }
    // a constant fade word that discards everything at 1 or over
    {
        const Decoded d = read(dir, "constword");
        CHECK("constword decodes", d.ok && has(d, 5, 40) && !d.rel_pos && !d.fragcoord && !d.noise);
        Words w;
        w.f[{5, 108}] = 0.5f;
        w.f[{5, 40}] = 0.0f;
        CHECK("word 0: all drawn", share_at(d, w.env(), far3) == 0.0f);
        w.f[{5, 40}] = 1.0f;
        CHECK("word 1: nothing drawn", share_at(d, w.env(), far3) == 1.0f);
        w.f[{5, 40}] = 3.0f;
        CHECK("word 3: nothing drawn", share_at(d, w.env(), far3) == 1.0f);
    }
    // a Bayer pattern of the pixel's place: the share is the word's fraction of the sixteen steps
    {
        const Decoded d = read(dir, "bayer");
        CHECK("bayer decodes with the pixel's place", d.ok && d.fragcoord && has(d, 5, 42));
        Words w;
        w.f[{5, 108}] = 0.5f;
        for (const float word : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
            w.f[{5, 42}] = word;
            CHECK("bayer share is the word", std::fabs(share_at(d, w.env(), far3) - word) < 1e-6f);
        }
    }
    // a noise texture: the share follows the word to within the draws
    {
        const Decoded d = read(dir, "noise");
        CHECK("noise decodes and says noise", d.ok && d.noise && has(d, 5, 43));
        Words w;
        w.f[{5, 108}] = 0.5f;
        w.f[{5, 43}] = 0.0f;
        CHECK("noise word 0: all drawn", share_at(d, w.env(), far3) == 0.0f);
        w.f[{5, 43}] = 1.5f;
        CHECK("noise word past 1: nothing drawn", share_at(d, w.env(), far3) == 1.0f);
        w.f[{5, 43}] = 0.5f;
        const float half = share_at(d, w.env(), far3, 8);
        CHECK("noise word 0.5: about half", half > 0.3f && half < 0.7f);
    }
    // an integer hash of the pixel (the game's noise by multiplies)
    {
        const Decoded d = read(dir, "hash");
        CHECK("hash decodes", d.ok && d.fragcoord && has(d, 5, 44));
        Words w;
        w.f[{5, 108}] = 0.5f;
        w.f[{5, 44}] = 0.0f;
        CHECK("hash word 0: all drawn", share_at(d, w.env(), far3) == 0.0f);
        w.f[{5, 44}] = 2.0f;
        CHECK("hash word 2: nothing drawn", share_at(d, w.env(), far3) == 1.0f);
        w.f[{5, 44}] = 0.5f;
        const float s = share_at(d, w.env(), far3, 4);
        CHECK("hash word 0.5: between", s > 0.1f && s < 0.9f);
    }
    // programs left as they are
    {
        const Decoded loop = read(dir, "loop");
        CHECK("a loop is not decoded", !loop.ok && loop.why == Why::kLoop);
        const Decoded constalpha = read(dir, "constalpha");
        CHECK("an alpha test against a constant, nothing else, is not decoded", !constalpha.ok && constalpha.why == Why::kNoAlpha);
        const Decoded wordonly = read(dir, "wordonly");
        Words ww;
        CHECK("a discard by a word alone is decoded, with no alpha test", wordonly.ok && !wordonly.alpha_ref && has(wordonly, 5, 40));
        ww.f[{5, 40}] = 0.0f;
        CHECK("its word 0 draws all", share_at(wordonly, ww.env(), far3) == 0.0f);
        ww.f[{5, 40}] = 1.0f;
        CHECK("its word 1 draws none", share_at(wordonly, ww.env(), far3) == 1.0f);
        const Decoded vertex = read(dir, "vertexalpha");
        CHECK("an alpha from a vertex attribute is not decoded", !vertex.ok && vertex.why == Why::kInput);
        const Decoded none = read(dir, "nodiscard");
        CHECK("no discard is not decoded", !none.ok && none.why == Why::kNoDiscard);
        Words w;
        CHECK("an undecoded program's share is 0", share_at(loop, w.env(), far3) == 0.0f && share_at(Decoded{}, w.env(), far3) == 0.0f);
        const uint32_t junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        CHECK("not SPIR-V is not decoded", !decode(junk, 8).ok && decode(junk, 8).why == Why::kNotSpirv);
    }

    // the rule
    using namespace mkwvk::rt_fade;
    CHECK("a share of 1 hides", hidden(false, 1.0f));
    CHECK("0.85 hides, under does not", hidden(false, kHide) && !hidden(false, kHide - 0.01f));
    CHECK("a hidden instance stays hidden down to 0.6", hidden(true, kShow) && hidden(true, 0.7f) && !hidden(true, kShow - 0.01f));
    CHECK("between the values an instance stays as it was", hidden(true, 0.7f) && !hidden(false, 0.7f));
    CHECK("a share of 0, NaN or under 0 is drawn", !hidden(false, 0.0f) && !hidden(true, 0.0f) && !hidden(false, std::nanf("")) && !hidden(true, -1.0f));
    CHECK("a fade crossed back and forth does not flicker", [] {
        bool was = false;
        int flips = 0;
        for (int i = 0; i < 400; i++) {
            const float share = 0.72f + 0.1f * std::sin(static_cast<float>(i) * 0.7f);   // (wanders between 0.62 and 0.82: inside the two values)
            const bool now = hidden(was, share);
            flips += now != was ? 1 : 0;
            was = now;
        }
        return flips == 0;
    }());
    CHECK("a fade through the whole range flips once each way", [] {
        bool was = false;
        int flips = 0;
        for (int i = 0; i <= 100; i++) was = [&] { const bool now = hidden(was, static_cast<float>(i) / 100.0f); flips += now != was; return now; }();
        for (int i = 100; i >= 0; i--) was = [&] { const bool now = hidden(was, static_cast<float>(i) / 100.0f); flips += now != was; return now; }();
        return flips == 2;
    }());
    CHECK("the share is the smaller of the two ends", share_of(1.0f, 0.0f) == 0.0f && share_of(0.4f, 0.9f) == 0.4f && share_of(1.0f, 1.0f) == 1.0f);
    CHECK("share classes", share_class(0.0f) == 0 && share_class(0.3f) == 1 && share_class(0.999f) == 1 && share_class(1.0f) == 2);
    std::printf("ok\n");
    return 0;
}
