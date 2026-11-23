// tex_cache (gpu/vk/tex_cache.h): the key, the stamp, the file's header, the payload's layout and regions, which files go when
// the folder is over its size, the size rules and the cost model. tests/test_tex_cache.py
#include "../gpu/vk/tex_cache.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace tc = mkwvk::tex_cache;

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        failures++;
    }
}

// (the shapes the game has: a terrain material array kept as BC3, its 683 twin, an RGBA8 texture, a BC1 one)
static tc::Shape bc3_array(uint32_t size, uint32_t levels, uint32_t layers) {
    tc::Shape s;
    s.format = 137;   // (VK_FORMAT_BC3_UNORM_BLOCK; only a number here)
    s.width = s.height = size, s.levels = levels, s.layers = layers;
    s.block_w = s.block_h = 4, s.block_bytes = 16;
    s.nvn_format = 0x80, s.astc_w = 6, s.astc_h = 6, s.layout = 4;
    s.d_width = s.d_height = size, s.d_depth = 1, s.d_levels = levels, s.d_flags = 0;
    s.layer_size = 1234567ull * 16, s.storage_size = s.layer_size * layers;
    return s;
}
static tc::Shape rgba8(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers) {
    tc::Shape s = bc3_array(w, levels, layers);
    s.format = 37, s.height = h, s.d_height = h, s.block_w = s.block_h = 1, s.block_bytes = 4;
    return s;
}
/// The payload's bytes worked out here, texel by texel row, not by the header's formula
static uint64_t bytes_by_hand(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, uint32_t bw, uint32_t bb) {
    uint64_t n = 0;
    for (uint32_t l = 0; l < levels; l++) {
        const uint32_t lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1;
        uint64_t bx = 0, by = 0;
        for (uint32_t x = 0; x < lw; x += bw) bx++;
        for (uint32_t y = 0; y < lh; y += bw) by++;
        n += bx * by * bb * layers;
    }
    return n;
}

// The producer stamp: each component that determines a file's bytes is in it, one at a time
static void stamp_components() {
    static const uint32_t dec[4] = {0x07230203, 1, 2, 3}, enc[3] = {0x07230203, 4, 5}, enc7[3] = {0x07230203, 6, 7};
    tc::StampInputs base;
    base.astc_decoder = {dec, sizeof dec}, base.bc_encoder = {enc, sizeof enc}, base.bc7_encoder = {enc7, sizeof enc7};
    base.srgb_formats[2] = 0xFFFFFFFFull << 7;   // (NVN 0x87 to 0x94 are bits 7 to 20 of word 2: 128 + 7)
    const uint64_t s0 = tc::make_stamp(base);
    expect(s0 == tc::make_stamp(base) && (s0 & 1), "the same inputs: the same stamp");
    static uint32_t dec2[4] = {0x07230203, 1, 2, 4}, enc2[3] = {0x07230203, 4, 6}, enc72[3] = {0x07230203, 6, 8};
    {
        tc::StampInputs x = base;
        x.astc_decoder = {dec2, sizeof dec2};
        expect(tc::make_stamp(x) != s0, "the ASTC decoder's SPIR-V changed by one word: another stamp");
        x = base, x.astc_decoder = {dec, sizeof dec - 4};
        expect(tc::make_stamp(x) != s0, "the ASTC decoder's SPIR-V one word shorter: another stamp");
    }
    {
        tc::StampInputs x = base;
        x.bc_encoder = {enc2, sizeof enc2};
        expect(tc::make_stamp(x) != s0, "the BC encoder's SPIR-V changed: another stamp");
    }
    {
        tc::StampInputs x = base;
        x.bc7_on = true;
        const uint64_t on = tc::make_stamp(x);
        expect(on != s0, "BC7 turned on: another stamp");
        x.bc7_encoder = {enc72, sizeof enc72};
        expect(tc::make_stamp(x) != on, "BC7 on and its encoder's SPIR-V changed: another stamp");
        x = base, x.bc7_encoder = {enc72, sizeof enc72};
        expect(tc::make_stamp(x) == s0, "BC7 off: its encoder's SPIR-V is not in the stamp (no BC7 file is made)");
    }
    {
        tc::StampInputs x = base;
        x.srgb_formats[2] ^= 1ull << 20;   // (the rule that picks the decode mode, changed for one format)
        expect(tc::make_stamp(x) != s0, "the sRGB decode mode's formats changed: another stamp");
    }
    {   // (the decoder's and the encoder's words are not interchangeable)
        tc::StampInputs x = base;
        x.astc_decoder = {enc, sizeof enc}, x.bc_encoder = {dec, sizeof dec};
        expect(tc::make_stamp(x) != s0, "the decoder's and the encoder's words swapped: another stamp");
    }
    // the file format is in it too: a stamp is made of kFormat first (a header or layout change raises it)
    tc::Stamp format_only;
    expect(format_only.value() != 0, "the empty stamp is not 0");
    // and the stamp is in the key and the header: a file of another stamp is at another name, and refused by its header
    const tc::Shape sh = bc3_array(256, 9, 1);
    expect(tc::fold_key(0x55, sh, s0) != tc::fold_key(0x55, sh, tc::make_stamp([&] { auto x = base; x.srgb_formats[0] = 1; return x; }())),
           "a file of another stamp is not at the key this run looks up");
    tc::Header h, want;
    h.stamp = s0, h.key = tc::fold_key(0x55, sh, s0), h.blocks_hash = 0x55, h.shape = sh, h.payload_bytes = tc::payload_bytes(sh);
    want = h, want.stamp = s0 ^ 2;
    uint8_t hdr[tc::kHeaderBytes];
    tc::encode(h, hdr);
    expect(tc::decode(hdr, tc::kHeaderBytes + h.payload_bytes, h) == tc::Check::ok, "the header's own stamp: accepted");
    expect(tc::decode(hdr, tc::kHeaderBytes + h.payload_bytes, want) == tc::Check::stamp, "another stamp in the header: refused");
}

static void keys_and_stamps() {
    const tc::Shape s = bc3_array(1365, 11, 90);
    const uint64_t k = tc::fold_key(0x1234, s, 0x77);
    expect(k == tc::fold_key(0x1234, s, 0x77), "the same blocks, shape and stamp: the same key");
    expect(k & 1, "a key is never 0");
    expect(k != tc::fold_key(0x1235, s, 0x77), "other blocks: another key");
    expect(k != tc::fold_key(0x1234, s, 0x79), "another stamp: another key");
    // (every field of the shape is in the key)
    int fields_missing = 0;
    for (int f = 0; f < 23; f++) {
        tc::Shape t = s;
        uint32_t* words[] = {&t.format, &t.width, &t.height, &t.levels, &t.layers, &t.skip, &t.block_w, &t.block_h,
                             &t.block_bytes, &t.nvn_format, &t.astc_w, &t.astc_h, &t.layout, &t.d_width, &t.d_height,
                             &t.d_depth, &t.d_levels, &t.d_flags, &t.decode_srgb};
        if (f < 19) *words[f] ^= 1;
        else if (f == 19) t.layer_size ^= 1;
        else if (f == 20) t.layer_size ^= 1ull << 40;
        else if (f == 21) t.storage_size ^= 1;
        else t.storage_size ^= 1ull << 40;
        if (tc::fold_key(0x1234, t, 0x77) == k) fields_missing++;
        expect(!(t == s), "a field changed: another shape");
    }
    expect(!fields_missing, "every field of the shape (both halves of the 64-bit ones) changes the key");
    uint8_t w[4 * tc::kShapeWords];
    tc::Shape big = s;
    big.layer_size = 0x123456789ull, big.storage_size = 0xABCDEF012345ull;
    tc::shape_words(big, w);
    expect(tc::shape_from_words(w) == big, "the shape's words read back as the shape, both halves of the 64-bit fields");

    tc::Stamp a, b, c, d;
    const uint32_t dec[3] = {1, 2, 3}, enc[2] = {4, 5};
    a.add(dec, sizeof dec), a.add(enc, sizeof enc);
    b.add(dec, sizeof dec), b.add(enc, sizeof enc);
    expect(a.value() == b.value() && (a.value() & 1), "the same pieces: the same stamp");
    const uint32_t dec2[3] = {1, 2, 4};
    c.add(dec2, sizeof dec2), c.add(enc, sizeof enc);
    expect(c.value() != a.value(), "one word of a shader changed: another stamp");
    d.add(dec, 8), d.add((const uint8_t*)dec + 8, 4), d.add(enc, sizeof enc);
    expect(d.value() != a.value(), "where the pieces end is part of the stamp");
    tc::Stamp e;
    e.add(dec, sizeof dec), e.add(enc, sizeof enc), e.add32(0);
    expect(e.value() != a.value(), "one more word: another stamp");

    stamp_components();
}

static void payload() {
    // BC3 1365 x 1365 x 90, 11 levels: no level a multiple of 4 (682, 341, ... 1), down to a 1 x 1 tail
    const tc::Shape t = bc3_array(1365, 11, 90);
    expect(tc::valid(t), "the terrain array's shape is valid");
    expect(tc::payload_bytes(t) == bytes_by_hand(1365, 1365, 11, 90, 4, 16), "BC3 1365 x 1365 x 90, 11 levels: the payload's bytes");
    expect(tc::layer_bytes(t, 0) == 342ull * 342 * 16, "level 0: 342 x 342 blocks");
    expect(tc::layer_bytes(t, 10) == 16, "level 10 (1 x 1): one block");
    expect(tc::level_offset(t, 1) == 342ull * 342 * 16 * 90, "level 1 starts after level 0's 90 layers");
    const tc::Shape u = bc3_array(683, 10, 90);
    expect(tc::payload_bytes(u) == bytes_by_hand(683, 683, 10, 90, 4, 16), "BC3 683 x 683 x 90, 10 levels");
    tc::Shape one = bc3_array(683, 10, 1);
    expect(tc::payload_bytes(one) == bytes_by_hand(683, 683, 10, 1, 4, 16), "BC3 683, one layer");
    // BC1 (8-byte blocks), odd sizes
    tc::Shape bc1 = bc3_array(5, 3, 1);
    bc1.height = 3, bc1.block_bytes = 8;
    expect(tc::payload_bytes(bc1) == 16 + 8 + 8, "BC1 5 x 3, 3 levels: 2 blocks, then 1, then 1");
    // RGBA8, a long mip tail of one side
    const tc::Shape r = rgba8(2048, 2, 12, 1);
    expect(tc::valid(r), "RGBA8 2048 x 2, 12 levels is valid");
    expect(tc::payload_bytes(r) == bytes_by_hand(2048, 2, 12, 1, 1, 4), "RGBA8 2048 x 2, 12 levels: the long tail at 1 texel high");
    expect(tc::layer_bytes(r, 11) == 4, "its 1 x 1 level: one texel");
    const tc::Shape r3 = rgba8(1365, 1365, 11, 3);
    expect(tc::payload_bytes(r3) == bytes_by_hand(1365, 1365, 11, 3, 1, 4), "RGBA8 1365 x 1365 x 3, 11 levels");
    // shapes the file cannot hold
    tc::Shape bad = t;
    bad.levels = 12;
    expect(!tc::valid(bad) && !tc::payload_bytes(bad), "more levels than 1365 halves to: refused");
    bad = t, bad.width = 0;
    expect(!tc::payload_bytes(bad), "no width: refused");
    bad = t, bad.layers = 0;
    expect(!tc::payload_bytes(bad), "no layers: refused");
    bad = t, bad.block_bytes = 12;
    expect(!tc::payload_bytes(bad), "a block of 12 bytes: refused");
    bad = r, bad.block_w = 4;
    expect(!tc::payload_bytes(bad), "4 x 1 blocks: refused");
    bad = t, bad.width = 20000;
    expect(!tc::payload_bytes(bad), "over 16384 wide: refused");

    // the checksum: the chained hash of 4 MiB pieces
    std::vector<uint8_t> p(tc::kCheckPiece + 77);
    for (size_t i = 0; i < p.size(); i++) p[i] = (uint8_t)(i * 2654435761u >> 11);
    astc_reuse::Hasher h;
    h.add(p.data(), tc::kCheckPiece), h.add(p.data() + tc::kCheckPiece, 77);
    expect(tc::payload_check(p.data(), p.size()) == h.h, "the checksum is the chained hash of its 4 MiB pieces");
    const uint64_t c0 = tc::payload_check(p.data(), p.size());
    p[tc::kCheckPiece + 3] ^= 0x10;
    expect(tc::payload_check(p.data(), p.size()) != c0, "one bit of the last piece changed: another checksum");
}

static void copy_regions() {
    tc::Shape tall = bc3_array(1024, 11, 3);   // (whole blocks across, not down: 1024 x 1366)
    tall.height = tall.d_height = 1366;
    for (const tc::Shape& s : {bc3_array(1365, 11, 90), bc3_array(683, 10, 3), bc3_array(683, 10, 1), rgba8(1365, 1365, 11, 3),
                               rgba8(2048, 2, 12, 1), bc3_array(1024, 11, 8), tall}) {
        for (int split = 0; split < 2; split++) {
            const std::vector<tc::Region> rs = tc::regions(s, split == 1);
            uint64_t at = 0, sum = 0;
            bool contiguous = true, whole_blocks = true, in_order = true, split_right = true, one_a_level = true;
            uint32_t last_level = 0, layers_seen = 0;
            for (size_t i = 0; i < rs.size(); i++) {
                const tc::Region& g = rs[i];
                const uint64_t per = tc::layer_bytes(s, g.level);
                if (g.offset != at) contiguous = false;
                at = g.offset + per * g.layers;
                sum += per * g.layers;
                if (g.row_texels % s.block_w || g.rows % s.block_h || g.row_texels < g.width || g.row_texels - g.width >= s.block_w ||
                    g.rows < g.height || g.rows - g.height >= s.block_h)
                    whole_blocks = false;
                if ((uint64_t)g.row_texels / s.block_w * (g.rows / s.block_h) * s.block_bytes != per) whole_blocks = false;
                if (g.width != tc::level_dim(s.width, g.level) || g.height != tc::level_dim(s.height, g.level)) in_order = false;
                if (i && g.level != last_level) {
                    if (layers_seen != s.layers || g.level != last_level + 1) in_order = false;
                    layers_seen = 0;
                }
                if (g.layer != layers_seen) in_order = false;
                layers_seen += g.layers;
                last_level = g.level;
                const bool uneven = (g.width & 3) || (g.height & 3);
                const bool want_split = split && s.block_w == 4 && s.layers > 1 && uneven;
                if (want_split != (g.layers == 1 && s.layers > 1)) split_right = false;
                if (!split && g.layers != s.layers) one_a_level = false;
            }
            expect(!rs.empty() && rs.back().level == s.levels - 1 && layers_seen == s.layers, "regions reach the last level's last layer");
            expect(contiguous && sum == tc::payload_bytes(s), "regions cover the payload once, in order, packed");
            expect(whole_blocks, "rows and layers given in whole blocks (#2015), the level's texels as the extent");
            expect(in_order, "regions go level after level, layer after layer");
            expect(split_right, "a layer a region exactly where a BC level of several layers is not a multiple of 4");
            expect(one_a_level, "without the split: one region a level, every layer");
        }
    }
    const std::vector<tc::Region> t = tc::regions(bc3_array(1365, 11, 90));
    expect(t.size() == 11 * 90, "the terrain array: every level uneven, 990 regions of a layer");
    const std::vector<tc::Region> a = tc::regions(bc3_array(1024, 11, 8));
    // (1024 halves to 4 evenly down to level 8; levels 9 and 10 are 2 and 1)
    expect(a.size() == 9 + 2 * 8, "1024 x 8 layers: one region for each even level, a layer each for 2 x 2 and 1 x 1");
    expect(tc::regions(rgba8(1365, 1365, 11, 3)).size() == 11, "RGBA8: never split");
    expect(tc::regions(tall).size() == 11 * 3, "1024 x 1366 x 3: every level's height uneven, a layer a region");
    tc::Shape bad = bc3_array(1365, 11, 90);
    bad.levels = 40;
    expect(tc::regions(bad).empty(), "an invalid shape: no regions");
}

static void header() {
    tc::Header h;
    h.shape = bc3_array(683, 10, 3);
    h.stamp = 0x1111, h.blocks_hash = 0x2223, h.key = tc::fold_key(h.blocks_hash, h.shape, h.stamp);
    h.payload_bytes = tc::payload_bytes(h.shape), h.payload_check = 0xABCDEF;
    uint8_t b[tc::kHeaderBytes];
    tc::encode(h, b);
    expect(tc::kHeaderBytes == 160, "the header is 160 bytes");
    const uint64_t file = tc::kHeaderBytes + h.payload_bytes;
    tc::Header got;
    expect(tc::decode(b, file, h, &got) == tc::Check::ok, "the header as written is taken");
    expect(got.payload_check == 0xABCDEF && got.shape == h.shape && got.key == h.key, "and reads back field for field");
    expect(tc::decode(b, tc::kHeaderBytes - 1, h) == tc::Check::short_file, "shorter than a header: refused");
    expect(tc::decode(b, file - 1, h) == tc::Check::size, "a byte of payload missing: refused");
    expect(tc::decode(b, file + 1, h) == tc::Check::size, "a byte too many: refused");
    tc::Header w = h;
    w.stamp = 0x1113;
    expect(tc::decode(b, file, w) == tc::Check::stamp, "another stamp: refused");
    w = h, w.key ^= 2;
    expect(tc::decode(b, file, w) == tc::Check::key, "another key: refused");
    w = h, w.blocks_hash ^= 2;
    expect(tc::decode(b, file, w) == tc::Check::key, "other blocks: refused");
    w = h, w.shape.layers = 4;
    expect(tc::decode(b, file, w) == tc::Check::shape, "another shape: refused");
    uint8_t c[tc::kHeaderBytes];
    std::memcpy(c, b, sizeof c);
    c[0] = 'X';
    expect(tc::decode(c, file, h) == tc::Check::magic, "another magic: refused");
    std::memcpy(c, b, sizeof c);
    tc::put32(c + 8, tc::kFormat + 1);
    expect(tc::decode(c, file, h) == tc::Check::format, "another format: refused");
    std::memcpy(c, b, sizeof c);
    tc::put64(c + 40, h.payload_bytes + 16);
    expect(tc::decode(c, file + 16, h) == tc::Check::size, "a payload size that is not the shape's: refused");
    expect(!std::strcmp(tc::check_name(tc::Check::stamp), "another stamp"), "the checks have names for the log");

    uint64_t k = 0;
    expect(tc::file_name(0x0123456789abcdefull) == "0123456789abcdef.ltc" && tc::sub_dir(0x0123456789abcdefull) == "01",
           "a file's name: its key in 16 hex digits, under its top byte");
    expect(tc::parse_name("0123456789abcdef.ltc", &k) && k == 0x0123456789abcdefull, "a file's name gives its key back");
    expect(!tc::parse_name("0123456789ABCDEF.ltc", &k) && !tc::parse_name("0123456789abcdef.ltc.tmp-1-2", &k) &&
               !tc::parse_name("123456789abcdef.ltc", &k),
           "other names are not cache files");
    expect(tc::parse_stamp_dir("00000000000000ff", &k) && k == 0xff && !tc::parse_stamp_dir("ff", &k), "stamp folders by name");
}

static void sizes() {
    using tc::kGB;
    using tc::kMB;
    expect(tc::cap_bytes(8192, 500 * kGB, 0) == 8192 * kMB, "8 GB where the disk has 500 GB free");
    expect(tc::cap_bytes(8192, 30 * kGB, 0) == 3 * kGB, "a tenth of 30 GB free");
    expect(tc::cap_bytes(8192, 25 * kGB, 5 * kGB) == 3 * kGB, "the folder's own files counted as free (it does not shrink as it fills)");
    expect(tc::cap_bytes(8192, 4 * kGB, 0) == kGB, "at least 1 GB");
    expect(tc::cap_bytes(512, 4 * kGB, 0) == 512 * kMB, "never more than the setting");
    expect(tc::may_write(50 * kGB, 500 * kGB) && !tc::may_write(9 * kGB, 100 * kGB) && !tc::may_write(40 * kGB, 1000 * kGB),
           "writes stop below 10 GB free or a twentieth of the disk");
    expect(tc::pending_cap(32 * kGB) == 512 * kMB && tc::pending_cap(16 * kGB) == 512 * kMB && tc::pending_cap(8 * kGB) == 256 * kMB,
           "read-backs waiting: 512 MB from 16 GB of RAM, else 256");

    std::vector<tc::File> f = {{100, 50, true}, {100, 10, false}, {100, 40, true}, {100, 30, false}, {100, 20, true}};
    uint64_t left = 0;
    // (another stamp's files are unreachable: they go whatever the cap is; this stamp's are 300 bytes here)
    std::vector<size_t> go = tc::evict(f, 500, &left);
    expect(go.size() == 2 && go[0] == 1 && go[1] == 3 && left == 300, "within the cap: only the other stamps' files go, the oldest first");
    go = tc::evict(f, 300, &left);
    expect(go.size() == 2 && left == 300, "at the cap exactly: this stamp's files all stay");
    go = tc::evict(f, 299, &left);
    // (over 299: down to 261, so one goes: the least recently read, the file with time 20)
    expect(go.size() == 3 && go[2] == 4 && left == 200, "over the cap: the least recently used of this stamp's, down to nine tenths");
    go = tc::evict(f, 250, &left);
    expect(go.size() == 3 && go[2] == 4 && left == 200, "250: down to 225, two of this stamp's files stay");
    go = tc::evict(f, 150, &left);
    expect(go.size() == 4 && go[2] == 4 && go[3] == 2 && left == 100, "the longest unread first, the newest stays");
    go = tc::evict(f, 0, &left);
    expect(go.size() == 5 && left == 0, "a cap of 0: all");
    std::vector<tc::File> g = {{100, 5, true}, {100, 1, true}};
    expect(tc::evict(g, 200, &left).empty() && left == 200, "one stamp, within the cap: nothing goes");
}

static void cost() {
    const tc::Rates i = tc::seed(true), d = tc::seed(false);
    const uint64_t arrays = 224ull * tc::kMB;   // (one terrain array as BC3)
    expect(tc::read_pays(i, arrays, true), "integrated GPU: a terrain array is read, not decoded");
    expect(!tc::read_pays(d, arrays, true), "discrete GPU: the same array is decoded (3 GB/s against 0.5)");
    expect(tc::read_pays(i, 4 * tc::kMB, true), "integrated GPU: 4 MB of BC3 read");
    expect(!tc::read_pays(i, 128 * 1024, true), "integrated GPU: 128 KB is not worth a file's open");
    expect(tc::read_ns(i, 256 * 1024) < tc::decode_ns(i, 256 * 1024, true) && !tc::read_pays(i, 256 * 1024, true),
           "256 KB: a read faster than the decode, but not twice as fast, is not taken");
    tc::Rates warm = d;
    warm.read_bps = 50e9;
    warm.open_ns = 1e5;
    expect(tc::read_pays(warm, arrays, true), "the rule follows the rates: a fast read beats a slower decode");
    double rate = 100e6;
    tc::learn(rate, 1000, 1000);   // (1 GB/s)
    expect(rate > 324e6 && rate < 326e6, "a sample moves a rate a quarter of the way");
    rate = 100e6;
    tc::learn(rate, 1, 1e12);
    expect(rate > 0.74 * 100e6 + 0.25 * 1e6 - 1 && rate < 0.75 * 100e6 + 0.25 * 1e6 + 1, "a sample is held to 1 MB/s at least");
    const double before = rate;
    tc::learn(rate, 0, 5);
    tc::learn(rate, 5, 0);
    expect(rate == before, "no bytes or no time: nothing learnt");
    expect(!tc::default_on(), "unset: off");

    tc::Candidate c;
    c.two_d = c.single_sample = c.gpu_route = true;
    c.storage = 1 << 20;
    c.shape = bc3_array(683, 10, 3);
    expect(!tc::refused(c), "a 2D BC3 array from 1 MB of storage is taken");
    tc::Candidate x = c;
    x.storage = tc::kMinStorage - 1;
    expect(tc::refused(x) && !std::strcmp(tc::refused(x), "small"), "under 64 KB of storage: refused");
    x = c, x.bc_resized = true;
    expect(tc::refused(x) != nullptr, "a resized BC image: refused");
    x = c, x.sparse = true;
    expect(tc::refused(x) != nullptr, "sparse: refused");
    x = c, x.two_d = false;
    expect(tc::refused(x) != nullptr, "not 2D: refused");
    x = c, x.gpu_route = false;
    expect(tc::refused(x) != nullptr, "the CPU route: refused");
    x = c, x.shape.levels = 0;
    expect(tc::refused(x) != nullptr, "a shape the file cannot hold: refused");
}

int main() {
    keys_and_stamps();
    payload();
    copy_regions();
    header();
    sizes();
    cost();
    if (failures) return 1;
    std::printf("tex_cache: all passed\n");
    return 0;
}
