// NOT a Nintendo file, and nothing in it comes from the game. Longshot's own BC3 encode half: one 4x4 block of texels (0..255,
// as stored: sRGB data stays sRGB) to the 16 bytes of a BC3 block, the alpha block then the colour block. Included (through
// GL_GOOGLE_include_directive) by astc_decoder.comp built with ASTC_TO_BC3 (the one-pass ASTC to BC3 converter, which feeds it
// from the tile it decoded into shared memory) and by bc3_encoder.comp (an RGBA8 image region to BC3), so both encode alike.
// Written in this repository; first as the standalone bc3_encoder.comp of Longshot's texture-shader work (2026-11-22), whose
// method is stb_dxt's (Fabian Giesen's stb_dxt.h, MIT or Unlicense at the user's choice), written in GLSL from its method and its
// code-level choices as read in its source, no code copied: principal axis by power iteration seeded from the bounding box's
// diagonal (four rounds), the luma axis 0.299/0.587/0.114 when that fails, endpoints at the extremes along the axis, two
// least-squares refinement passes from the chosen indices, and the one-colour table's rule. It differs from stb_dxt in endpoints
// on the axis line, J.M.P. van Waveren's inset bounding box ("Real-Time DXT Compression", 2006) as a second candidate, the
// six-value alpha mode and keeping a refinement only if the error falls.
//   Colour (the BC1 four-colour block BC3 always decodes): a block of one colour takes, channel by channel, the 5- or 6-bit pair
//   whose 2/3 point is nearest that value (the smaller spread on a tie, so decoders that round the 2/3 point differently agree);
//   any other block the endpoints at the two ends of its texels' spread along the principal axis of their colours, then up to
//   BC3_LSQ_PASSES times the least-squares endpoints for the indices chosen, kept when the error falls; then (BC3_BOX) the
//   bounding box's diagonal, turned to the colours' covariance and inset by 1/16, where it errs less. Each texel takes the
//   nearest of the four colours.
//   Alpha: the eight-value block between the block's smallest and largest alpha, or, when the block holds 0 or 255, the six-value
//   block (0 and 255 exact) between its other values, whichever errs less; each texel the nearest value.
// BC3_LSQ_PASSES (0 to 2, default 2) and BC3_BOX (0 or 1, default 1) are build-time choices for measuring cheaper encoders; the
// renderer's headers are built with the defaults (scripts/shaders.py host), which the fixture's quality floors hold.

#ifndef BC3_LSQ_PASSES
#define BC3_LSQ_PASSES 2
#endif
#ifndef BC3_BOX
#define BC3_BOX 1
#endif

vec3 bc3_expand565(uint c) {
    const uvec3 q = uvec3(c >> 11, (c >> 5) & 63u, c & 31u);
    return vec3((q.x << 3) | (q.x >> 2), (q.y << 2) | (q.y >> 4), (q.z << 3) | (q.z >> 2));
}

// The 5- or 6-bit value whose expansion is nearest v (0..255)
uint bc3_quant_channel(float v, uint bits) {
    const float top = float((1u << bits) - 1u);
    const uint q0 = uint(clamp(round(v * top / 255.0), 0.0, top));
    uint best = q0;
    float best_d = 1e9;
    for (uint q = max(q0, 1u) - 1u; q <= min(q0 + 1u, uint(top)); q++) {
        const float e = bits == 5u ? float((q << 3) | (q >> 2)) : float((q << 2) | (q >> 4));
        const float d = abs(e - v);
        if (d < best_d) best_d = d, best = q;
    }
    return best;
}
uint bc3_quant565(vec3 c) {
    c = clamp(c, 0.0, 255.0);
    return bc3_quant_channel(c.r, 5u) << 11 | bc3_quant_channel(c.g, 6u) << 5 | bc3_quant_channel(c.b, 5u);
}

// The four colours of a four-colour block, as decoders compute them (the exact thirds)
void bc3_palette(uint c0, uint c1, out vec3 p[4]) {
    p[0] = bc3_expand565(c0);
    p[1] = bc3_expand565(c1);
    p[2] = (2.0 * p[0] + p[1]) / 3.0;
    p[3] = (p[0] + 2.0 * p[1]) / 3.0;
}

float bc3_dist2(vec3 a, vec3 b) {
    const vec3 d = a - b;
    return dot(d, d);
}

// Each texel's nearest palette colour: the indices, and the summed squared error. The four colours lie evenly on one line, so the
// nearest is the one nearest the texel's projection on it
uint bc3_pick(const vec3 t[16], uint c0, uint c1, out float err) {
    vec3 p[4];
    bc3_palette(c0, c1, p);
    const vec3 d = p[1] - p[0];
    const float scale = 3.0 / max(dot(d, d), 1e-6);
    const uint code[4] = uint[](0u, 2u, 3u, 1u);   // (steps from c0 to the index: c0, 2/3 c0, 1/3 c0, c1)
    uint idx = 0u;
    err = 0.0;
    for (int i = 0; i < 16; i++) {
        const uint k = code[uint(clamp(round(dot(t[i] - p[0], d) * scale), 0.0, 3.0))];
        idx |= k << (2 * i);
        err += bc3_dist2(t[i], p[k]);
    }
    return idx;
}

// For each 8-bit value v, the pair (a, b) of 5-bit values and the pair of 6-bit values whose 2/3 point (2 E(a) + E(b)) / 3 (E the
// bit-replicating expansion) is nearest v, plus 3/100 of the pair's expanded spread (so decoders that round the 2/3 point
// differently still agree), the first such pair in (a, b) order: a5 | b5 << 6 | a6 << 16 | b6 << 22. Held to that rule by
// tests/test_astc_decoder_gpu.py, which prints it with --print-table
const uint bc3_solid[256] = uint[](
    0x00000000u, 0x00400000u, 0x00400040u, 0x00010040u, 0x00410040u, 0x00810001u, 0x00810001u, 0x00420041u,
    0x00820041u, 0x00C20041u, 0x00C20081u, 0x00830081u, 0x00C30081u, 0x01030042u, 0x01030042u, 0x00C40082u,
    0x01040082u, 0x01440082u, 0x014400C2u, 0x010500C2u, 0x014500C2u, 0x01850083u, 0x01850102u, 0x014600C3u,
    0x018600C3u, 0x01C600C3u, 0x01C60103u, 0x01870103u, 0x01C70084u, 0x02070143u, 0x020700C4u, 0x01C800C4u,
    0x02080104u, 0x02480104u, 0x02480104u, 0x020900C5u, 0x02490144u, 0x02890144u, 0x02890105u, 0x024A0105u,
    0x028A0145u, 0x02CA0145u, 0x02CA0145u, 0x028B0185u, 0x02CB0185u, 0x030B0185u, 0x030B0146u, 0x02CC0146u,
    0x030C0186u, 0x034C0186u, 0x034C0186u, 0x030D01C6u, 0x034D01C6u, 0x038D01C6u, 0x038D0187u, 0x034E0206u,
    0x038E01C7u, 0x03CE01C7u, 0x02D001C7u, 0x040E0207u, 0x03CF0207u, 0x03500188u, 0x03900247u, 0x044F01C8u,
    0x048F01C8u, 0x04100208u, 0x03D10208u, 0x050F0208u, 0x041101C9u, 0x04510248u, 0x04910248u, 0x04910209u,
    0x04520209u, 0x04920249u, 0x04D20249u, 0x04D20249u, 0x04930289u, 0x04D30289u, 0x05130289u, 0x0513024Au,
    0x04D4024Au, 0x0514028Au, 0x0554028Au, 0x0554028Au, 0x051502CAu, 0x055502CAu, 0x059502CAu, 0x0595028Bu,
    0x0556030Au, 0x059602CBu, 0x05D602CBu, 0x05D602CBu, 0x0597030Bu, 0x05D7030Bu, 0x0617028Cu, 0x0617034Bu,
    0x05D802CCu, 0x061802CCu, 0x0658030Cu, 0x0658030Cu, 0x0619030Cu, 0x065902CDu, 0x0699034Cu, 0x0699034Cu,
    0x065A030Du, 0x069A030Du, 0x06DA034Du, 0x06DA034Du, 0x069B034Du, 0x06DB038Du, 0x071B038Du, 0x071B038Du,
    0x06DC034Eu, 0x071C034Eu, 0x075C038Eu, 0x075C038Eu, 0x071D038Eu, 0x075D03CEu, 0x079D03CEu, 0x079D03CEu,
    0x075E038Fu, 0x079E040Eu, 0x07DE03CFu, 0x06E003CFu, 0x081E03CFu, 0x07DF040Fu, 0x0760040Fu, 0x07A00390u,
    0x085F044Fu, 0x089F03D0u, 0x082003D0u, 0x07E10410u, 0x091F0410u, 0x08210410u, 0x086103D1u, 0x08A10450u,
    0x08A10450u, 0x08620411u, 0x08A20411u, 0x08E20451u, 0x08E20451u, 0x08A30451u, 0x08E30491u, 0x09230491u,
    0x09230491u, 0x08E40452u, 0x09240452u, 0x09640492u, 0x09640492u, 0x09250492u, 0x096504D2u, 0x09A504D2u,
    0x09A504D2u, 0x09660493u, 0x09A60512u, 0x09E604D3u, 0x09E604D3u, 0x09A704D3u, 0x09E70513u, 0x0A270513u,
    0x0A270494u, 0x09E80553u, 0x0A2804D4u, 0x0A6804D4u, 0x0A680514u, 0x0A290514u, 0x0A690514u, 0x0AA904D5u,
    0x0AA90554u, 0x0A6A0554u, 0x0AAA0515u, 0x0AEA0515u, 0x0AEA0555u, 0x0AAB0555u, 0x0AEB0555u, 0x0B2B0595u,
    0x0B2B0595u, 0x0AEC0595u, 0x0B2C0556u, 0x0B6C0556u, 0x0B6C0596u, 0x0B2D0596u, 0x0B6D0596u, 0x0BAD05D6u,
    0x0BAD05D6u, 0x0B6E05D6u, 0x0BAE0597u, 0x0BEE0616u, 0x0AF005D7u, 0x0C2E05D7u, 0x0BEF05D7u, 0x0B700617u,
    0x0BB00617u, 0x0C6F0598u, 0x0CAF0657u, 0x0C3005D8u, 0x0BF105D8u, 0x0D2F0618u, 0x0C310618u, 0x0C710618u,
    0x0CB105D9u, 0x0CB10658u, 0x0C720658u, 0x0CB20619u, 0x0CF20619u, 0x0CF20659u, 0x0CB30659u, 0x0CF30659u,
    0x0D330699u, 0x0D330699u, 0x0CF40699u, 0x0D34065Au, 0x0D74065Au, 0x0D74069Au, 0x0D35069Au, 0x0D75069Au,
    0x0DB506DAu, 0x0DB506DAu, 0x0D7606DAu, 0x0DB6069Bu, 0x0DF6071Au, 0x0DF606DBu, 0x0DB706DBu, 0x0DF706DBu,
    0x0E37071Bu, 0x0E37071Bu, 0x0DF8069Cu, 0x0E38075Bu, 0x0E7806DCu, 0x0E7806DCu, 0x0E39071Cu, 0x0E79071Cu,
    0x0EB9071Cu, 0x0EB906DDu, 0x0E7A075Cu, 0x0EBA075Cu, 0x0EFA071Du, 0x0EFA071Du, 0x0EBB075Du, 0x0EFB075Du,
    0x0F3B075Du, 0x0F3B079Du, 0x0EFC079Du, 0x0F3C079Du, 0x0F7C075Eu, 0x0F7C075Eu, 0x0F3D079Eu, 0x0F7D079Eu,
    0x0FBD079Eu, 0x0FBD07DEu, 0x0F7E07DEu, 0x0FBE07DEu, 0x0FFE079Fu, 0x0FFE079Fu, 0x0FBF07DFu, 0x0FFF07DFu
);

uvec2 bc3_encode_color(const vec3 t[16]) {
    vec3 lo = t[0], hi = t[0], mean = vec3(0.0);
    for (int i = 0; i < 16; i++) lo = min(lo, t[i]), hi = max(hi, t[i]), mean += t[i];
    mean /= 16.0;
    uint c0, c1, idx;
    if (all(equal(lo, hi))) {
        // one colour: every texel index 2, the 2/3 point of the best pair a channel
        const uint r = bc3_solid[uint(lo.r)], g = bc3_solid[uint(lo.g)], b = bc3_solid[uint(lo.b)];
        c0 = (r & 31u) << 11 | ((g >> 16) & 63u) << 5 | (b & 31u);
        c1 = ((r >> 6) & 31u) << 11 | ((g >> 22) & 63u) << 5 | ((b >> 6) & 31u);
        idx = 0xAAAAAAAAu;
    } else {
        // the principal axis of the colours (power iteration from the bounding box's diagonal)
        float cxx = 0.0, cxy = 0.0, cxz = 0.0, cyy = 0.0, cyz = 0.0, czz = 0.0;
        for (int i = 0; i < 16; i++) {
            const vec3 d = t[i] - mean;
            cxx += d.x * d.x, cxy += d.x * d.y, cxz += d.x * d.z, cyy += d.y * d.y, cyz += d.y * d.z, czz += d.z * d.z;
        }
        const mat3 cov = mat3(cxx, cxy, cxz, cxy, cyy, cyz, cxz, cyz, czz);
        vec3 axis = hi - lo;
        for (int it = 0; it < 4; it++) {
            const vec3 n = cov * axis;
            const float m = max(max(abs(n.x), abs(n.y)), abs(n.z));
            if (m < 1e-6) break;
            axis = n / m;
        }
        if (dot(axis, axis) < 1e-12) axis = vec3(0.299, 0.587, 0.114);
        axis = normalize(axis);
        float tmin = 1e30, tmax = -1e30;
        for (int i = 0; i < 16; i++) {
            const float s = dot(t[i] - mean, axis);
            tmin = min(tmin, s), tmax = max(tmax, s);
        }
        c0 = bc3_quant565(mean + axis * tmax);
        c1 = bc3_quant565(mean + axis * tmin);
        float err;
        idx = bc3_pick(t, c0, c1, err);
        // least-squares endpoints for those indices (index 0: all c0, 1: all c1, 2: 2/3 c0, 3: 1/3 c0), kept while the error falls
        for (int pass = 0; pass < BC3_LSQ_PASSES && err > 0.0; pass++) {
            float aa = 0.0, ab = 0.0, bb = 0.0;
            vec3 ax = vec3(0.0), bx = vec3(0.0);
            for (int i = 0; i < 16; i++) {
                const uint k = (idx >> (2 * i)) & 3u;
                const float w = k == 0u ? 1.0 : k == 1u ? 0.0 : k == 2u ? 2.0 / 3.0 : 1.0 / 3.0;
                aa += w * w, ab += w * (1.0 - w), bb += (1.0 - w) * (1.0 - w);
                ax += w * t[i], bx += (1.0 - w) * t[i];
            }
            const float det = aa * bb - ab * ab;
            if (abs(det) < 1e-6) break;
            const uint n0 = bc3_quant565((bb * ax - ab * bx) / det), n1 = bc3_quant565((aa * bx - ab * ax) / det);
            float nerr;
            const uint nidx = bc3_pick(t, n0, n1, nerr);
            if (nerr >= err) break;
            c0 = n0, c1 = n1, idx = nidx, err = nerr;
        }
#if BC3_BOX
        // the bounding box's diagonal too, turned to the colours' covariance with the widest channel and inset by 1/16 of its size
        // (van Waveren's real-time method): kept where it errs less, so no block is worse than that simpler fit (none can be
        // better than an exact one: skipped then)
        if (err > 0.0) {
            const vec3 ext = hi - lo;
            const int major = ext.g >= ext.r && ext.g >= ext.b ? 1 : ext.r >= ext.b ? 0 : 2;
            const vec3 along = vec3(major == 0 ? cxx : major == 1 ? cxy : cxz, major == 0 ? cxy : major == 1 ? cyy : cyz,
                                    major == 0 ? cxz : major == 1 ? cyz : czz);
            const vec3 e_hi = mix(hi, lo, lessThan(along, vec3(0.0))), e_lo = mix(lo, hi, lessThan(along, vec3(0.0)));
            const vec3 d = (e_hi - e_lo) / 16.0;
            const uint b0 = bc3_quant565(e_hi - d), b1 = bc3_quant565(e_lo + d);
            float berr;
            const uint bidx = bc3_pick(t, b0, b1, berr);
            if (berr < err) c0 = b0, c1 = b1, idx = bidx, err = berr;
        }
#endif
    }
    // four-colour order: c0 > c1 (swapping exchanges indices 0 and 1, 2 and 3); equal endpoints: index 0 everywhere
    if (c0 < c1) {
        const uint s = c0;
        c0 = c1, c1 = s;
        idx ^= 0x55555555u;
    } else if (c0 == c1) {
        idx = 0u;
    }
    return uvec2(c0 | c1 << 16, idx);
}

// The alpha block for endpoints a0, a1 (eight values when a0 > a1, else six and 0, 255): indices and summed squared error
uvec2 bc3_alpha_fit(const float a[16], uint a0, uint a1, out float err) {
    float p[8];
    p[0] = float(a0), p[1] = float(a1);
    if (a0 > a1) {
        for (int k = 2; k < 8; k++) p[k] = (float(8 - k) * p[0] + float(k - 1) * p[1]) / 7.0;
    } else {
        for (int k = 2; k < 6; k++) p[k] = (float(6 - k) * p[0] + float(k - 1) * p[1]) / 5.0;
        p[6] = 0.0, p[7] = 255.0;
    }
    uvec2 bits = uvec2(a0 | a1 << 8, 0u);
    err = 0.0;
    // (the ramp's values lie evenly from a0 to a1: the nearest is the rounded position on it; in the six-value block 0 and 255 too)
    const float steps = a0 > a1 ? 7.0 : 5.0;
    const float span = float(a1) - float(a0);
    for (uint i = 0u; i < 16u; i++) {
        const float s = span == 0.0 ? 0.0 : clamp(round((a[i] - float(a0)) / span * steps), 0.0, steps);
        uint best = s == 0.0 ? 0u : s == steps ? 1u : uint(s) + 1u;
        float bd = abs(a[i] - p[best]);
        if (a0 <= a1) {
            if (a[i] < bd) bd = a[i], best = 6u;
            if (255.0 - a[i] < bd) bd = 255.0 - a[i], best = 7u;
        }
        err += bd * bd;
        const uint bit = 16u + 3u * i;   // (texel 0's index at bit 16 of the block)
        if (bit < 32u) {
            bits.x |= best << bit;
            if (bit > 29u) bits.y |= best >> (32u - bit);
        } else {
            bits.y |= best << (bit - 32u);
        }
    }
    return bits;
}

uvec2 bc3_encode_alpha(const float a[16]) {
    float lo = 255.0, hi = 0.0, lo_in = 255.0, hi_in = 0.0;
    bool extreme = false;
    for (int i = 0; i < 16; i++) {
        lo = min(lo, a[i]), hi = max(hi, a[i]);
        if (a[i] == 0.0 || a[i] == 255.0) extreme = true;
        else lo_in = min(lo_in, a[i]), hi_in = max(hi_in, a[i]);
    }
    if (lo == hi) return uvec2(uint(lo) | uint(lo) << 8, 0u);   // (a0 == a1: every index 0 is that value)
    float err8;
    uvec2 best = bc3_alpha_fit(a, uint(hi), uint(lo), err8);
    if (extreme && err8 > 0.0) {
        // (six values between the others, 0 and 255 exact; with no other value, the six-value block of 0 and 255 alone)
        const uint l = lo_in <= hi_in ? uint(lo_in) : 0u, h = lo_in <= hi_in ? uint(hi_in) : 0u;
        float err6;
        const uvec2 six = bc3_alpha_fit(a, l, h, err6);
        if (err6 < err8) best = six;
    }
    return best;
}

/// The BC3 block of 16 texels, each RGBA8 packed as R | G << 8 | B << 16 | A << 24, row by row: alpha block, colour block
uvec4 bc3_encode_block(const uint texels[16]) {
    vec3 t[16];
    float a[16];
    for (int i = 0; i < 16; i++) {
        const uint v = texels[i];
        t[i] = vec3(float(v & 0xFFu), float((v >> 8) & 0xFFu), float((v >> 16) & 0xFFu));
        a[i] = float(v >> 24);
    }
    return uvec4(bc3_encode_alpha(a), bc3_encode_color(t));
}
