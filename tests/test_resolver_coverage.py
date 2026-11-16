"""Every place the renderer binds guest memory is covered by the operation resolver (vk_internal.h memory_admit; no game, no GPU).

Under alias isolation (macOS) an import is made only where an operation's admission planned it: a binding whose range no
admission covered is held back by vk_memory.cpp's guard and comes back EMPTY for that operation. So every call of
gpu_buffer_bind / gpu_buffer, and of SegMem's per-piece forms gpu_span_bind / gpu_span, in gpu/ must be listed below with the
resolver function that admits the same bytes before the operation binds them, and the token that shows it computes them from the
binder's own helper. A new call site, a call site that moved to another function, a resolver that no longer names the binder's
helper, a seam after a binding, a binder called from an operation with no seam, a resolver that binds, imports or records
anything, or a gpu_span_bind / gpu_span that does not follow its own gpu_buffer_bind / gpu_buffer of the same arguments fails this
check.

The list is SITES_BASE plus one block per consumer lane (docs/segmented-binding.md): SITES_BIND (SegBind), SITES_XFER (SegXfer),
SITES_TEXEL (TexelDesc), merged when the check runs; each lane adds its new sites only to its own block, so their merges never
touch the same lines, and a key in two blocks fails.

    python -I -B tests/test_resolver_coverage.py [--source <tree>]
"""
import argparse
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
CALL = re.compile(r"\bgpu_(?:buffer|span)(?:_bind)?\(")   # (gpu_buffer, gpu_buffer_bind, and SegMem's gpu_span, gpu_span_bind)
HEAD = re.compile(r"^(?!\s)(?!#)(?!//)(?![{}])[^;=]*?\b((?:\w+::)?~?\w+)\s*\(")
NOT_FUNCTIONS = ("struct ", "class ", "namespace", "enum ", "typedef", "using ", "template")

# (file, function, call) -> (resolver function, tokens the resolver must contain, tokens the binder's function must contain)
SITES_BASE = {
    ("vk_draw.cpp", "uniform_range", "gpu_buffer_bind(u.addr, n, false)"):
        ("descriptor_demands", ["uniform_bind_size(u, uniform_used(st, index))"], ["uniform_bind_size(u, used)", "uniform_used(st, index)"]),
    ("vk_draw.cpp", "build_descriptors", "gpu_buffer_bind(base, n, d.is_written && !bare)"):
        ("descriptor_demands", ["storage_binding(s, st, d, k, salign)", "{b.base, b.n,"], ["storage_binding(s, st, d, k, salign)"]),
    # (a table entry's smaller tries: the first is demanded, each later one lies inside it)
    ("vk_draw.cpp", "build_descriptors", "gpu_buffer_bind(base, m, d.is_written && !bare)"):
        ("descriptor_demands", ["end - b.base < b.n && end - b.base >= (1ull << 20)", "{b.base, end - b.base,"],
         ["m = std::min<uint64_t>(m, end - base)", "m >= (1ull << 20)"]),
    # (a bare written entry's head: inside the range bound just before, base with n or its smaller try)
    ("vk_draw.cpp", "build_descriptors", "gpu_buffer_bind(base, (head + 3) & ~3ull, true)"):
        ("descriptor_demands", ["{b.base, b.n,"], ["const uint64_t head = std::min<uint64_t>(n, (addr - base) + 0x40);"]),
    ("vk_draw.cpp", "build_descriptors", "gpu_buffer_bind(base, wide_n, false)"):
        ("descriptor_demands", ["{b.base, b.wide_n,"], ["wide_n = sb.wide_n"]),
    # (RX_VK_DUMP: the arguments a mesh draw noted, copied out where its pass ends; demanded by that draw)
    ("vk_draw.cpp", "end_pass", "gpu_buffer_bind(addr, 16, false)"):
        ("draw_demands", ["if (dump_on()) out.push_back({d.indirect, 16,"], ["dump_mesh_indirect()"]),
    ("vk_draw.cpp", "StatsQuery::copy_watch", "gpu_buffer_bind(w[k], 16, false)"):
        ("stats_demands", ["if (dispatch && stats_watch)", "{w, 16,"], ["watch_addrs()", "stats_watch"]),
    ("vk_draw.cpp", "StatsQuery::gpu_dump", "gpu_buffer_bind(b.addr, bytes, false)"):
        ("stats_demands", ["std::min<uint64_t>(b.size, kGpuDumpSlot) & ~3ull", "if ((stage == 5) != dispatch) continue;"],
         ["std::min<uint64_t>(b.size, kGpuDumpSlot) & ~3u", "if ((stage == 5) != is_dispatch_dump) continue;"]),
    ("vk_draw.cpp", "StatsQuery::copy_args", "gpu_buffer_bind(d.indirect, 16, false)"):
        ("stats_demands", ["if (stats_args && d.indirect)", "{d.indirect, 16,"], ["if (!d.indirect || !stats_args) return;"]),
    ("vk_draw.cpp", "StatsQuery::copy_args", "gpu_buffer_bind(d.count_addr, 4, false)"):
        ("stats_demands", ["{d.count_addr, 4,"], []),
    ("vk_draw.cpp", "mesh_indirect_convert", "gpu_buffer_bind(d.indirect, bytes, false)"):
        ("draw", ["if (const uint64_t n = mesh_convert_bytes(d))"], ["const uint64_t bytes = mesh_convert_bytes(d);"]),
    ("vk_draw.cpp", "fallback_record", "gpu_buffer_bind(d.indirect, 8, false)"):
        ("draw_demands", ["if (p.fallback_task && d.indirect) out.push_back({d.indirect, 8,"], ["p.fallback_task && d.indirect"]),
    ("vk_draw.cpp", "draw", "gpu_buffer_bind(d.indirect, mesh_rewrite_bytes(d), false)"):
        ("draw_demands", ["mesh_args_rewrite_on() && d.mesh && d.indirect", "mesh_rewrite_bytes(d)"], ["mesh_args_rewrite_on()"]),
    ("vk_draw.cpp", "draw", "gpu_buffer_bind(d.count_addr, 4, false)"):
        ("draw_demands", ["if (d.count_addr) out.push_back({d.count_addr, 4,"], []),
    ("vk_draw.cpp", "draw", "gpu_buffer_bind(d.indirect, mesh_args_bytes(d), false)"):
        ("draw_demands", ["{d.indirect, mesh_args_bytes(d),"], []),
    ("vk_draw.cpp", "draw", "gpu_buffer_bind(vb_addr, vb_size, false)"):
        ("draw_demands", ["std::max<uint64_t>(s.vbuf[b].size, 1)"], ["vb_size = std::max<uint64_t>(s.vbuf[b].size, 1)"]),
    ("vk_draw.cpp", "draw", "gpu_buffer_bind(d.indirect, indirect_bytes(d), false)"):
        ("draw_demands", ["{d.indirect, indirect_bytes(d),"], []),
    # (an indexed indirect draw's 4 bytes: inside the index extent its records may read, which is demanded: SegBind, O9)
    ("vk_draw.cpp", "draw", "gpu_buffer_bind(d.ibuf, 4, false)"):
        ("draw_demands", ["if (d.indexed) out.push_back({d.ibuf, index_extent(d),"], []),
    ("vk_draw.cpp", "draw", "gpu_buffer_bind(d.ibuf, index_bytes(d), false)"):
        ("draw_demands", ["{d.ibuf, index_bytes(d),"], []),
    ("vk_draw.cpp", "dispatch", "gpu_buffer_bind(indirect, 12, false)"):
        ("dispatch_demands", ["if (indirect) out.push_back({indirect, 12,"], []),
    # The whole request and the retry shortened by gpu_pool_piece share this spelling: both sites are counted below.
    # Their callers write only within the signal's 4 bytes, an admitted uniform update, or an admitted clear.
    ("vk_replay.cpp", "gpu_piece_bind", "gpu_buffer_bind(gpu, n, true)"):
        ("replay", ["op_admit(cmd, dry, {{payload<nvn_p_signal>(a, avail).gpu, 4, DemandClass::Gather, true}})",
                    "op_admit(cmd, dry, {{u.dst, u.size, DemandClass::Gather, true}})",
                    "op_admit(cmd, dry, {{c0.dst, c0.size, DemandClass::Gather, true}})"],
         ["if (const BufferRef b = gpu_buffer_bind(gpu, n, true)) return b;",
          "const uint64_t k = gpu_pool_piece(gpu, n, in_pool);", "if (k == n) return {};", "n = k;",
          "return in_pool ? gpu_buffer_bind(gpu, n, true) : BufferRef{};"]),
    ("vk_replay.cpp", "replay", "gpu_buffer_bind(c.src, c.size, false)"):
        ("replay", ["{c.src, c.size, DemandClass::Gather, false}"], []),
    ("vk_replay.cpp", "replay", "gpu_buffer_bind(c.dst, c.size, true)"):
        ("replay", ["{c.src, c.size, DemandClass::Gather, false}", "{c.dst, c.size, DemandClass::Gather, true}"], []),
    # (the pose's bones and origin only where actor_motion copies them from the game's memory: both decide it with
    # pose_read_at_draw, since #59 takes a pose read at its draw through the stage)
    ("vk_temporal.cpp", "actor_motion", "gpu_buffer_bind(reads.gpu[0], reads.size[0], false)"):
        ("temporal_actor_demands", ["actor_reads(k)", "k.k.depth != s.cam.depth", "pose_read_at_draw(s, k, staged) ? 2 : 0"],
         ["const ActorReads reads = actor_reads(k);", "pose_read_at_draw(s, k, stage.map != nullptr)"]),
    ("vk_temporal.cpp", "actor_motion", "gpu_buffer_bind(reads.gpu[1], reads.size[1], false)"):
        ("temporal_actor_demands", ["for (int i = pose_read_at_draw(s, k, staged) ? 2 : 0; i < 4; i++)"], []),
    ("vk_temporal.cpp", "actor_motion", "gpu_buffer_bind(reads.gpu[2], reads.size[2], false)"):
        ("temporal_actor_demands", ["for (int i = pose_read_at_draw(s, k, staged) ? 2 : 0; i < 4; i++)"], []),
    ("vk_temporal.cpp", "actor_motion", "gpu_buffer_bind(reads.gpu[3], reads.size[3], false)"):
        ("temporal_actor_demands", ["for (int i = pose_read_at_draw(s, k, staged) ? 2 : 0; i < 4; i++)"], []),
    ("vk_texture.cpp", "upload_unswizzle_gpu", "gpu_buffer(tex.gpu, total)"):
        ("texture_unswizzle_source", ["unswizzle_shape(", "*gpu = t->gpu, *size = t->L.size;", "unswizzle_may_run()"],
         ["unswizzle_shape(", "unswizzle_ready()"]),
    ("vk_texture.cpp", "texel_buffer_view", "gpu_buffer(t->gpu, size)"):
        ("descriptor_demands", ["texel_buffer_extent(&t, has_view ? &v : nullptr, &f, &bpb, &size)", "{t.gpu, size,"],
         ["texel_buffer_extent(t, v, &f, &bpb, &size)"]),
    ("vk_xfer.cpp", "buffer_side", "gpu_buffer_bind(addr, size, written)"):
        ("copy_b2t", ["buffer_extent(st, s, row, bytes)", "{p.buf, bytes,"], ["buffer_extent(st, s, row, size)"]),
    # (SegMem's consumer interface: the view a consumer's resolver demanded, whole or a piece a segment; every segment holding a
    # demand is planned and imported at the admission, so each piece lies in an admitted segment)
    ("vk_memory.cpp", "gpu_span_bind", "gpu_buffer_bind(gpu, size, written)"):
        ("seg_plan", ["needed |= m.lo < s_hi && s_lo < m.hi"], ["gpu_span_layout(guest, size, &l)"]),
    ("vk_memory.cpp", "gpu_span_bind", "gpu_buffer_bind(p.lo, p.hi - p.lo, written)"):
        ("seg_plan", ["static_cast<ss::ConsumerClass>(r.cls)"], ["span_segments::pieces(l.lo, l.hi, l.cuts, guest, guest + size,"]),
    # (gpu_span: gpu_buffer's flavour of gpu_span_bind, for the gpu_buffer readers: the texel views, the GPU unswizzle's source)
    ("vk_memory.cpp", "gpu_span", "gpu_buffer(gpu, size)"):
        ("seg_plan", ["needed |= m.lo < s_hi && s_lo < m.hi"], ["gpu_span_layout(guest, size, &l)"]),
    ("vk_memory.cpp", "gpu_span", "gpu_buffer(p.lo, p.hi - p.lo)"):
        ("seg_plan", ["static_cast<ss::ConsumerClass>(r.cls)"], ["span_segments::pieces(l.lo, l.hi, l.cuts, guest, guest + size,"]),
}

# ---- SegBind's sites (L1 alone adds to this block): vk_draw.cpp's descriptor core, gathers, draw() and dispatch() ----
SITES_BIND = {
    # (a uniform buffer across a segment's cut: its pieces, gathered into the arena; the range uniform_range binds whole)
    ("vk_draw.cpp", "uniform_range", "gpu_span_bind(u.addr, n, false)"):
        ("descriptor_demands", ["uniform_bind_size(u, uniform_used(st, index))"], ["uniform_bind_size(u, used)", "uniform_used(st, index)"]),
    # (a segmented variant's storage entry across a cut: its pieces over the demanded range; the prefix rule's shorter runs, the
    # bare head and a wide binding lie inside what descriptor_demands demands for the same entry)
    ("vk_draw.cpp", "build_descriptors", "gpu_span_bind(base, n, d.is_written && !bare)"):
        ("descriptor_demands", ["storage_binding(s, st, d, k, salign)", "{b.base, b.n,"], ["storage_binding(s, st, d, k, salign)"]),
    ("vk_draw.cpp", "build_descriptors", "gpu_span_bind(base, m, d.is_written && !bare)"):
        ("descriptor_demands", ["{b.base, b.n,"], ["const uint64_t m = *c - base;", "if (*--c <= base) break;"]),
    ("vk_draw.cpp", "build_descriptors", "gpu_span_bind(base, (head + 3) & ~3ull, true)"):
        ("descriptor_demands", ["{b.base, b.n,"], ["const uint64_t head = std::min<uint64_t>(n, (addr - base) + 0x40);"]),
    ("vk_draw.cpp", "build_descriptors", "gpu_span_bind(base, wide_n, false)"):
        ("descriptor_demands", ["{b.base, b.wide_n,"], ["wide_n = sb.wide_n"]),
    # (draw()'s pre-pass gathers, design 3.1: a vertex stream (one bound whole: to its pool's end in its domain), the indices (an
    # indexed indirect draw's whole extent), the indirect and mesh arguments, the mesh-args rewrite's records)
    ("vk_draw.cpp", "draw", "gpu_buffer_bind(vx_addr, vx_bytes, false)"):
        ("draw_demands", ["std::max<uint64_t>(s.vbuf[b].size, 1)", "vertex_gather_bytes(s, b)"], ["vx_bytes = vertex_gather_bytes(s, b)"]),
    ("vk_draw.cpp", "draw", "gpu_span_bind(vx_addr, vx_bytes, false)"):
        ("draw_demands", ["std::max<uint64_t>(s.vbuf[b].size, 1)", "vertex_gather_bytes(s, b)"], ["vx_bytes = vertex_gather_bytes(s, b)"]),
    ("vk_draw.cpp", "draw", "gpu_span_bind(d.indirect, indirect_bytes(d), false)"):
        ("draw_demands", ["{d.indirect, indirect_bytes(d),"], []),
    ("vk_draw.cpp", "draw", "gpu_buffer_bind(d.ibuf, ix_bytes, false)"):
        ("draw_demands", ["if (d.indexed) out.push_back({d.ibuf, index_extent(d),"], ["std::min(index_extent(d), l.hi - d.ibuf)"]),
    ("vk_draw.cpp", "draw", "gpu_span_bind(d.ibuf, ix_bytes, false)"):
        ("draw_demands", ["if (d.indexed) out.push_back({d.ibuf, index_extent(d),"], ["std::min(index_extent(d), l.hi - d.ibuf)"]),
    ("vk_draw.cpp", "draw", "gpu_span_bind(d.ibuf, index_bytes(d), false)"):
        ("draw_demands", ["{d.ibuf, index_bytes(d),"], []),
    ("vk_draw.cpp", "draw", "gpu_span_bind(d.indirect, mesh_args_bytes(d), false)"):
        ("draw_demands", ["{d.indirect, mesh_args_bytes(d),"], []),
    ("vk_draw.cpp", "draw", "gpu_span_bind(d.indirect, mesh_rewrite_bytes(d), false)"):
        ("draw_demands", ["mesh_args_rewrite_on() && d.mesh && d.indirect", "mesh_rewrite_bytes(d)"], ["mesh_args_rewrite_on()"]),
    # (an indirect dispatch's grid across a cut: gathered with the uniform buffers after its build)
    ("vk_draw.cpp", "dispatch", "gpu_span_bind(indirect, 12, false)"):
        ("dispatch_demands", ["if (indirect) out.push_back({indirect, 12,"], []),
}


# ---- SegXfer's sites (L2 alone adds to this block): replay writes and copies, B2T/T2B, the GPU unswizzle, the side readers ----
SITES_XFER = {
    # (each in the failure branch of the site SITES_BASE lists with the same arguments: the same bytes, the same demand)
    ("vk_replay.cpp", "replay", "gpu_span_bind(c.src, c.size, false)"):
        ("replay", ["{c.src, c.size, DemandClass::Gather, false}"], ["if ((!src || !dst) && gpu_span_any())"]),
    ("vk_replay.cpp", "replay", "gpu_span_bind(c.dst, c.size, true)"):
        ("replay", ["{c.src, c.size, DemandClass::Gather, false}", "{c.dst, c.size, DemandClass::Gather, true}"],
         ["if ((!src || !dst) && gpu_span_any())"]),
    ("vk_xfer.cpp", "buffer_side", "gpu_span_bind(addr, size, written)"):
        ("copy_b2t", ["buffer_extent(st, s, row, bytes)", "{p.buf, bytes,"],
         ["buffer_extent(st, s, row, size)", "if (addr && !span && pieces && gpu_span_any())"]),
    ("vk_texture.cpp", "upload_unswizzle_gpu", "gpu_span(tex.gpu, total)"):
        ("texture_unswizzle_source", ["unswizzle_shape(", "*gpu = t->gpu, *size = t->L.size;", "unswizzle_may_run()"],
         ["unswizzle_shape(", "unswizzle_ready()", "if (!src && gpu_span_any())"]),
    # (the bones and origin across a cut where actor_motion copies them from the game's memory, as SITES_BASE's: both decide
    # it with pose_read_at_draw, main's #59)
    ("vk_temporal.cpp", "actor_motion", "gpu_span_bind(reads.gpu[0], reads.size[0], false)"):
        ("temporal_actor_demands", ["actor_reads(k)", "k.k.depth != s.cam.depth", "pose_read_at_draw(s, k, staged) ? 2 : 0"],
         ["const ActorReads reads = actor_reads(k);", "pose_read_at_draw(s, k, stage.map != nullptr)", "if (gpu_span_any())"]),
    ("vk_temporal.cpp", "actor_motion", "gpu_span_bind(reads.gpu[1], reads.size[1], false)"):
        ("temporal_actor_demands", ["for (int i = pose_read_at_draw(s, k, staged) ? 2 : 0; i < 4; i++)"], ["if (gpu_span_any())"]),
    ("vk_temporal.cpp", "actor_motion", "gpu_span_bind(reads.gpu[2], reads.size[2], false)"):
        ("temporal_actor_demands", ["for (int i = pose_read_at_draw(s, k, staged) ? 2 : 0; i < 4; i++)"],
         ["if ((!vb || !ib) && gpu_span_any()"]),
    ("vk_temporal.cpp", "actor_motion", "gpu_span_bind(reads.gpu[3], reads.size[3], false)"):
        ("temporal_actor_demands", ["for (int i = pose_read_at_draw(s, k, staged) ? 2 : 0; i < 4; i++)"],
         ["if ((!vb || !ib) && gpu_span_any()"]),
    ("vk_draw.cpp", "end_pass", "gpu_span_bind(addr, 16, false)"):
        ("draw_demands", ["if (dump_on()) out.push_back({d.indirect, 16,"], ["dump_mesh_indirect()", "else if (gpu_span_any())"]),
    ("vk_draw.cpp", "StatsQuery::copy_watch", "gpu_span_bind(w[k], 16, false)"):
        ("stats_demands", ["if (dispatch && stats_watch)", "{w, 16,"], ["watch_addrs()", "if (gpu_span_any())"]),
    ("vk_draw.cpp", "StatsQuery::gpu_dump", "gpu_span_bind(b.addr, bytes, false)"):
        ("stats_demands", ["std::min<uint64_t>(b.size, kGpuDumpSlot) & ~3ull", "if ((stage == 5) != dispatch) continue;"],
         ["std::min<uint64_t>(b.size, kGpuDumpSlot) & ~3u", "!gpu_span_any() ||"]),
    ("vk_draw.cpp", "StatsQuery::copy_args", "gpu_span_bind(d.indirect, 16, false)"):
        ("stats_demands", ["if (stats_args && d.indirect)", "{d.indirect, 16,"], ["(!args || (d.count_addr && !cnt)) && gpu_span_any()"]),
    ("vk_draw.cpp", "StatsQuery::copy_args", "gpu_span_bind(d.count_addr, 4, false)"):
        ("stats_demands", ["{d.count_addr, 4,"], ["(!args || (d.count_addr && !cnt)) && gpu_span_any()"]),
    ("vk_draw.cpp", "mesh_indirect_convert", "gpu_span_bind(d.indirect, bytes, false)"):
        ("draw", ["if (const uint64_t n = mesh_convert_bytes(d))"], ["const uint64_t bytes = mesh_convert_bytes(d);", "if (!args && gpu_span_any())"]),
    ("vk_draw.cpp", "fallback_record", "gpu_span_bind(d.indirect, 8, false)"):
        ("draw_demands", ["if (p.fallback_task && d.indirect) out.push_back({d.indirect, 8,"],
         ["p.fallback_task && d.indirect && !input && gpu_span_any()"]),
}


# ---- TexelDesc's sites (L3 alone adds to this block): the texel views and their pieces ----
SITES_TEXEL = {
    # (texel_piece_views: the element's bytes as texel_buffer_view binds them, one memory, else one piece a segment; both inside the
    # texel buffer's demand, which descriptor_demands takes from texel_buffer_extent as texel_buffer_view does)
    ("vk_texture.cpp", "texel_piece_views", "gpu_buffer(t->gpu, size)"):
        ("descriptor_demands", ["texel_buffer_extent(&t, has_view ? &v : nullptr, &f, &bpb, &size)", "{t.gpu, size,"],
         ["texel_buffer_extent(t, v, &f, &bpb, &size)"]),
    ("vk_texture.cpp", "texel_piece_views", "gpu_span(t->gpu, size)"):
        ("descriptor_demands", ["texel_buffer_extent(&t, has_view ? &v : nullptr, &f, &bpb, &size)", "{t.gpu, size,"],
         ["texel_buffer_extent(t, v, &f, &bpb, &size)"]),
}
# (TexelDesc's binders: called only from the seamed descriptor build)
CALLERS_TEXEL = {"texel_piece_views": {"build_descriptors"}}


# ---- MeshCountDraws' sites (that lane alone adds to this block): a mesh count draw on the fallback, its records and count ----
SITES_MESH = {
    ("vk_draw.cpp", "fallback_record_count", "gpu_buffer_bind(d.indirect, bytes, false)"):
        ("draw_demands", ["{d.indirect, fallback_count_bytes(d),"], ["const uint64_t bytes = fallback_count_bytes(d);"]),
    ("vk_draw.cpp", "fallback_record_count", "gpu_span_bind(d.indirect, bytes, false)"):
        ("draw_demands", ["{d.indirect, fallback_count_bytes(d),"],
         ["const uint64_t bytes = fallback_count_bytes(d);", "if (!args && gpu_span_any())"]),
    ("vk_draw.cpp", "fallback_record_count", "gpu_buffer_bind(d.count_addr, 4, false)"):
        ("draw_demands", ["out.push_back({d.count_addr, 4,"], []),
}
# (its binder: called only from fallback_record, which draw() calls after its seam)
CALLERS_MESH = {"fallback_record_count": {"fallback_record"}}


# ---- Widen8's sites (that lane alone adds to this block): a restart-off 8-bit draw's own index binding, asked for before begin_pass
# (widen8_before_draw, index8_raw) with the arguments draw()'s 8-bit binds use: a direct draw's index_bytes(d), an indirect draw's 4
# bytes inside its demanded index extent ----
SITES_WIDEN8 = {
    ("vk_draw.cpp", "widen8_before_draw", "gpu_buffer_bind(d.ibuf, indirect ? 4 : index_bytes(d), false)"):
        ("draw_demands", ["{d.ibuf, index_bytes(d),", "if (d.indexed) out.push_back({d.ibuf, index_extent(d),"],
         ["indirect ? 4 : index_bytes(d)"]),
}
# (its binder: called only from draw(), after its seam)
CALLERS_WIDEN8 = {"widen8_before_draw": {"draw"}}


def merged_sites():
    """SITES_BASE and the lanes' blocks as one list, with every key named in more than one block (two owners of one site)"""
    sites, twice = {}, []
    for name, part in (("SITES_BASE", SITES_BASE), ("SITES_BIND", SITES_BIND), ("SITES_XFER", SITES_XFER),
                       ("SITES_TEXEL", SITES_TEXEL), ("SITES_MESH", SITES_MESH), ("SITES_WIDEN8", SITES_WIDEN8)):
        for key, value in part.items():
            if key in sites:
                twice.append("%s %s in %s: listed in %s and in an earlier block" % (key[0], key[2], key[1], name))
            sites[key] = value
    return sites, twice


SITES, SITES_TWICE = merged_sites()

# A function holding a binding (or reaching one) -> the only functions that may call it: each runs where its operation's seam came first
CALLERS = {
    "uniform_range": {"build_descriptors"}, "texel_buffer_view": {"build_descriptors"}, "buffer_side": {"copy_b2t"},
    "mesh_indirect_convert": {"draw"}, "fallback_record": {"draw"}, "gpu_write": {"replay", "flush_ub_updates"},
    "gpu_piece_bind": {"gpu_write", "gpu_fill"}, "gpu_fill": {"replay"},
    "flush_ub_updates": {"split_part", "admission_handoff", "bench_replay", "finish_recording"},
    "build_descriptors": {"draw", "dispatch"}, "upload_unswizzle_gpu": {"upload_inner"}, "upload_inner": {"upload"},
    "upload": {"texture_touch"}, "actor_motion": {"temporal_upscale"},
    "temporal_upscale": {"temporal_stand_in", "temporal_rejected_network"}, "temporal_rejected_network": {"upscale_stub"},
    "upscale_stub": {"dispatch"}, "temporal_stand_in": {"dispatch"}, "fsr3_stand_in": {"dispatch"}, "taau_stand_in": {"dispatch"},
    "movie_upscale": {"upscale_stub"}, "copy_b2t": {"replay"}, "copy_t2t": {"replay"}, "clear_tex": {"replay"},
    "resolve": {"copy_b2t", "copy_t2t", "clear_tex"},
    # (texture_view_of makes a view, and texture_get for sampling may upload: only from seamed operations; dry_mark_written only
    # outside alias isolation's batch admission, checked below)
    "texture_view_of": {"build_descriptors", "fsr3_stand_in", "temporal_stand_in", "taau_stand_in", "movie_upscale", "dry_mark_written"},
    "temporal_actor_demands": {"dispatch_demands", "upscale_stub_demands"},
    "texture_unswizzle_source": {"texture_demand", "texture_admit"},
}
CALLER_FILES = ("vk_draw.cpp", "vk_replay.cpp", "vk_xfer.cpp", "vk_texture.cpp", "vk_temporal.cpp", "vk_memory.cpp")
CALLERS.update(CALLERS_TEXEL)
CALLERS.update(CALLERS_WIDEN8)

# The resolver's own functions: no binding, import, upload, view or command may happen in them
RESOLVER = {
    "vk_draw.cpp": ["descriptor_demands", "draw_demands", "dispatch_demands", "upscale_stub_demands", "stats_demands", "texture_demand",
                    "storage_binding", "uniform_used", "uniform_bind_size", "mesh_convert_bytes", "mesh_rewrite_bytes",
                    "mesh_args_bytes", "indirect_bytes", "index_bytes", "stats_query_may_begin"],
    "vk_texture.cpp": ["texture_unswizzle_source", "unswizzle_shape", "unswizzle_may_run", "texel_buffer_extent"],
    "vk_temporal.cpp": ["temporal_actor_demands", "actor_reads", "pose_read_at_draw"],
    "vk_xfer.cpp": ["buffer_extent"],
    "vk_memory.cpp": ["seg_plan", "seg_invariants", "gpu_span_layout", "gpu_span_pieces", "gpu_span_any", "gpu_pool_piece", "seg_domain_of"],
}
FORBIDDEN = ("gpu_buffer", "pool_of(", "pool_lookup(", "import_pool(", "texture_get(", "texture_touch(", "texture_view_of(",
             "upload(", "unswizzle_ready(", "replay_admit(", "memory_admit(")
FORBIDDEN_CALLS = re.compile(r"\bvk(?:Cmd|Create|Allocate|Bind)\w*\(")   # (a Vulkan command or object: a pointer's test is not one)


def strip_comment(line):
    i = line.find("//")
    return line if i < 0 else line[:i]


def block(text, marker):
    start = text.index(marker)
    at = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[at] == "{") - (text[at] == "}")
        at += 1
    return text[start:at]


def function_of(lines, n):
    for k in range(n, -1, -1):
        h = HEAD.match(lines[k])
        if h and not lines[k].startswith(NOT_FUNCTIONS):
            return h.group(1), k
    return None, -1


def call_text(text, at):
    j, depth = text.index("(", at), 0
    while True:
        depth += (text[j] == "(") - (text[j] == ")")
        j += 1
        if depth == 0:
            return " ".join(text[at:j].split())


def sources(root):
    for path in sorted((root / "gpu").rglob("*")):
        if path.suffix in (".cpp", ".h", ".inc", ".c") and path.is_file():
            yield path


def vulkan(root, path):
    """path is the Vulkan renderer's (gpu/vk): SegMem's names are its own (gpu/render, the other renderer, has an rx::gpu_span of
    its own, a host pointer to guest bytes, which binds nothing)"""
    return path.relative_to(root / "gpu").parts[0] == "vk"


def call_sites(root):
    found = []
    for path in sources(root):
        text = path.read_text(encoding="utf-8", errors="replace")
        lines = text.splitlines(keepends=True)
        offset = 0
        for n, line in enumerate(lines):
            code = strip_comment(line)
            for m in CALL.finditer(code):
                if re.match(r"\s*(?:BufferRef|SpanRef)\s+$", code[:m.start()]):
                    continue   # (the definitions in vk_memory.cpp, the declarations in vk_internal.h)
                if m.group(0).startswith("gpu_span") and not vulkan(root, path):
                    continue
                fn, _ = function_of(lines, n)
                found.append((path.name, fn, call_text(text, offset + m.start()), n + 1))
            offset += len(line)
    return found


def callers(root, name):
    pat = re.compile(r"(?<![\w:.>])" + re.escape(name) + r"\(")
    out = set()
    for path in sources(root):
        if path.name not in CALLER_FILES:
            continue
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines(keepends=True)
        for n, line in enumerate(lines):
            for _ in pat.finditer(strip_comment(line)):
                h = HEAD.match(line)
                if h and h.group(1).split("::")[-1] == name:
                    continue   # (its definition or declaration)
                fn, _ = function_of(lines, n)
                out.add(fn)
    return out


def body(root, file, name):
    """The definition of function name in gpu/vk/file (not a declaration, not a comment)"""
    text = (root / "gpu/vk" / file).read_text(encoding="utf-8")
    for m in re.finditer(r"^(?![\s#/])[^\n;=]*?\b" + re.escape(name) + r"\s*\(", text, re.M):
        semi, brace = text.find(";", m.end()), text.find("{", m.end())
        if brace >= 0 and (semi < 0 or brace < semi):
            return block(text[m.start():], text[m.start():m.end()])
    raise SystemExit("%s: no function %s" % (file, name))


def code_of(text):
    """text without its // comments: a token in a comment proves nothing"""
    return "\n".join(strip_comment(line) for line in text.splitlines())


def before(text, first, second, what):
    if first not in text or second not in text:
        raise SystemExit("%s: missing %r or %r" % (what, first, second))
    if text.index(first) > text.index(second):
        raise SystemExit("%s: %r comes after %r" % (what, first, second))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--source", type=Path, default=ROOT)
    root = ap.parse_args().source.resolve()
    failures = list(SITES_TWICE)
    seen = {}
    for file, fn, call, line in call_sites(root):
        key = (file, fn, call)
        seen.setdefault(key, []).append(line)
        if key not in SITES:
            failures.append("%s:%d %s in %s: a binding no resolver covers (list it with the demand that admits it)" % (file, line, call, fn))
    for key in SITES:
        if key not in seen:
            failures.append("%s %s in %s: listed, but no such call site (moved or gone: update the list)" % (key[0], key[2], key[1]))
    piece_key = ("vk_replay.cpp", "gpu_piece_bind", "gpu_buffer_bind(gpu, n, true)")
    if len(seen.get(piece_key, [])) != 2:
        failures.append("gpu_piece_bind: expected both the whole binding and the bounded retry, found %d sites" %
                        len(seen.get(piece_key, [])))
    vk = root / "gpu/vk"
    files = {f: (vk / f).read_text(encoding="utf-8") for f in CALLER_FILES}
    for (file, fn, call), (resolver, tokens, binder_tokens) in SITES.items():
        if (file, fn, call) not in seen:
            continue
        rfile = {"texture_unswizzle_source": "vk_texture.cpp", "temporal_actor_demands": "vk_temporal.cpp", "copy_b2t": "vk_xfer.cpp",
                 "replay": "vk_replay.cpp", "seg_plan": "vk_memory.cpp"}.get(resolver, "vk_draw.cpp")
        try:
            rbody = code_of(body(root, rfile, resolver))
        except SystemExit as e:
            failures.append(str(e))
            continue
        for t in tokens:
            if t not in rbody:
                failures.append("%s: %s does not admit %s's %s (missing %r)" % (file, resolver, fn, call, t))
        try:
            bbody = code_of(block(files[file], "void " + fn + "(") if fn.startswith("StatsQuery::") else body(root, file, fn))
        except SystemExit as e:
            failures.append(str(e))
            continue
        for t in binder_tokens:
            if t not in bbody:
                failures.append("%s: %s no longer binds from the resolver's helper (missing %r)" % (file, fn, t))
    for name, allowed in CALLERS.items():
        got = callers(root, name)
        if not got:
            failures.append("%s: no caller found (renamed? update the check)" % name)
        elif not got <= allowed:
            failures.append("%s: called from %s, outside the seamed operations %s" % (name, sorted(got - allowed), sorted(allowed)))
    for file, names in RESOLVER.items():
        for name in names:
            try:
                b = code_of(body(root, file, name))
            except SystemExit as e:
                failures.append(str(e))
                continue
            stripped = b.replace("texture_unswizzle_source(", "").replace("temporal_actor_demands(", "")
            for f in FORBIDDEN:
                if f in stripped:
                    failures.append("%s %s: the resolver may not bind, import, upload or record (%r)" % (file, name, f))
            for m in FORBIDDEN_CALLS.finditer(stripped):
                failures.append("%s %s: the resolver may not record or make Vulkan objects (%r)" % (file, name, m.group(0)))
    # (the seams: each operation's admission before the first thing it binds)
    try:
        draw = block(files["vk_draw.cpp"], "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
        before(draw, "mesh_convert_bytes(d)", "mesh_indirect_convert(cmd, d);", "draw(): the records' seam")
        seam = "draw_demands(s, d, plain, dl);"   # (SegBind: the plain variant is admitted; the segmented one has its Info)
        before(draw, seam, "cmd = replay_admit(cmd, dl.data(), dl.size());", "draw(): the main seam")
        for later in ("build_descriptors(", "fallback_record(", "StatsQuery stats_query(", "dump_mesh_indirect().push_back(",
                      "skin_check(s, p, d, at);", "seg_sig_of(s, plain, &refused)", "program_segmented(s, plain, sig, types)"):
            before(draw, seam, later, "draw(): its seam before " + later)
        tail = draw[draw.index(seam):]
        head = draw[:draw.index(seam)]
        if CALL.search(head.replace("mesh_indirect_convert", "")):
            failures.append("draw(): a binding before its seam")
        if "gpu_buffer_bind(" not in tail:
            failures.append("draw(): its bindings moved: update the check")
        dispatch = block(files["vk_draw.cpp"], "void dispatch(VkCommandBuffer cmd, NvnState& s, uint32_t x, uint32_t y, uint32_t z, uint64_t indirect) {")
        before(dispatch, "upscale_stub_demands(s, dl);", "upscale_stub(cmd, s, compute_code_key(s))", "dispatch(): the stand-in's seam")
        mseam = "dispatch_demands(s, plain, indirect, dl);"   # (SegBind: as draw()'s)
        for later in ("build_descriptors(s, p);", "fsr3_stand_in(cmd, s, p)", "temporal_stand_in(cmd, s, p)", "taau_stand_in(cmd, s, p)",
                      "StatsQuery stats_query(", "gpu_buffer_bind(indirect, 12, false)", "dump_ssbos(cmd, p,",
                      "seg_sig_of(s, plain, &refused)", "program_segmented(s, plain, sig, types)"):
            before(dispatch, mseam, later, "dispatch(): its seam before " + later)
        b2t = block(files["vk_xfer.cpp"], "void copy_b2t(")
        before(b2t, "cmd = replay_admit(cmd, &dm, 1);", "buffer_side(st, s, p.buf", "copy_b2t(): the buffer's seam")
        replay = files["vk_replay.cpp"]
        for case, call in (("case NOP_COPY_B2T:", "copy_b2t("), ("case NOP_COPY_T2B:", "copy_b2t("), ("case NOP_COPY_T2T:", "copy_t2t("),
                           ("case NOP_CLEAR_TEX:", "clear_tex(")):
            line = replay[replay.index(case):replay.index("\n", replay.index(case))]
            before(line, "texture_admit(cmd, dry,", call, "replay(): " + case + " its textures' seam")
        for case, bind in (("case NOP_COPY_B2B: {", "gpu_buffer_bind(c.src"),
                           ("case NOP_CLEAR_BUF: {", "gpu_fill(cmd, c.dst, c.size, c.value, in_stream)"),
                           ("case NOP_SIGNAL_EVENT: {", "gpu_write(cmd, e.gpu, &v, 4);")):
            region = code_of(block(replay, case))
            before(region, "op_admit(cmd, dry,", bind, "replay(): " + case + " its seam")
        clear = code_of(block(replay, "case NOP_CLEAR_BUF: {"))
        before(clear, "op_admit(cmd, dry, {{c0.dst, c0.size, DemandClass::Gather, true}})", "const auto c = c0;",
               "replay(): clear passes the admitted destination and size to gpu_fill")
        before(clear, "const auto c = c0;", "gpu_fill(cmd, c.dst, c.size, c.value, in_stream)", "replay(): clear's copied arguments")
        update = code_of(block(replay, "case NOP_UPDATE_UB: {"))
        valid_update = block(update, "if (u.size && u.size <= avail - sizeof u) {")
        queued = "UbUpdate up{rec_value_now, u.dst, std::vector<uint8_t>(a + sizeof u, a + sizeof u + u.size)};"
        before(valid_update, "op_admit(cmd, dry, {{u.dst, u.size, DemandClass::Gather, true}})", queued,
               "replay(): uniform update's exact bytes admitted before they are queued")
        before(valid_update, queued, "ub_updates.push_back(std::move(up));", "replay(): only the admitted uniform update is queued")
        worker_update = block(update, "if (worker) {")
        before(worker_update, "if (admit_fallback && u.size && u.size <= avail - sizeof u) op_admit(cmd, dry, {{u.dst, u.size, DemandClass::Gather, true}})",
               "ub_limit++, ub_gen++", "replay(): in-order worker fallback admits an update before advancing the flush limit")
        flush = code_of(body(root, "vk_replay.cpp", "flush_ub_updates"))
        before(flush, "end = std::min(end, ub_updates.size());", "for (size_t i = ub_first_of_recording; i < end; i++)",
               "flush_ub_updates(): only this recording's queued updates")
        before(flush, "for (size_t i = ub_first_of_recording; i < end; i++)",
               "gpu_write(cmd, ub_updates[i].dst, ub_updates[i].bytes.data(), ub_updates[i].bytes.size())",
               "flush_ub_updates(): bind exactly the queued destination and bytes")
        for fn, chain in (
            ("gpu_write", ("uint64_t k = std::min<uint64_t>(n, 65536);", "gpu_piece_bind(gpu, k)", "gpu += k, d += k, n -= k;")),
            ("gpu_fill", ("for (uint64_t done = 0; done < n;)", "const uint64_t at = gpu + done;", "uint64_t k = n - done;",
                          "gpu_piece_bind(at, k)", "done += k;")),
            ("gpu_piece_bind", ("if (const BufferRef b = gpu_buffer_bind(gpu, n, true)) return b;",
                                "const uint64_t k = gpu_pool_piece(gpu, n, in_pool);", "if (k == n) return {};", "n = k;",
                                "return in_pool ? gpu_buffer_bind(gpu, n, true) : BufferRef{};")),
        ):
            region = code_of(body(root, "vk_replay.cpp", fn))
            for first, second in zip(chain, chain[1:]):
                before(region, first, second, fn + ": pieces stay within the operation's requested range")
        boundary = code_of(body(root, "vk_memory.cpp", "gpu_pool_piece"))
        for token in ("n = std::min(n, avail);", "n = std::min(n, (cut == d->cuts.end() ? d->hi : *cut) - guest);",
                      "return std::min(n, (it - 1)->hi - guest);", "return it == guest_pools.end() ? n : std::min(n, it->lo - guest);"):
            if token not in boundary:
                failures.append("gpu_pool_piece: requested bytes no longer bounded by the virtual mapping, segment, or pool (%r)" % token)
        admit = code_of(block(replay, "void op_admit(VkCommandBuffer& cmd, bool dry, const BufferDemand* d, size_t n) {"))
        before(admit, "if (dry) {", "dry_demands->insert(dry_demands->end(), d, d + n)", "op_admit(): collect every demand in a dry pass")
        before(admit, "return;", "cmd = replay_admit(cmd, d, n);", "op_admit(): live operations use the same demands")
        batch = code_of(body(root, "vk_replay.cpp", "replay_handle"))
        before(batch, "if (batch_admit) dry_demands = &dry_batch, dry_unknown = false;", "replay(none, state, h);",
               "replay_handle(): collect the operations' demands during the dry pass")
        before(batch, "replay(none, state, h);", "memory_admit(dry_batch.data(), dry_batch.size())", "replay_handle(): admit the collected batch")
        before(batch, "memory_admit(dry_batch.data(), dry_batch.size())", "record_segment(cmd, seg[0]);", "replay_handle(): admit before a segment binds")
        before(batch, "memory_admit(dry_batch.data(), dry_batch.size())", "thread_stack::thread(par_worker_main).detach();",
               "replay_handle(): admit before parallel workers can bind")
        fallback = block(batch, "if (admitted == Admit::Split) {")
        before(fallback, "admit_fallback = true;", "record_segment(cmd, whole);", "replay_handle(): unknown batch admitted operation by operation")
        before(fallback, "record_segment(cmd, whole);", "admit_fallback = false;", "replay_handle(): fallback admission stays active through recording")
        if "!dry_demands) dry_mark_written(" not in replay:
            failures.append("replay(): the dry pass's view-making marks run under alias isolation's batch admission")
        memory = files["vk_memory.cpp"]
        for fn in ("uint64_t gpu_pool_end(", "uint64_t gpu_pool_start("):
            b = block(memory, fn)
            before(b, "pool_end_imported()", "pool_of(gpu, 1)", fn + ": the A/B import-to-ask off under alias isolation")
        if "asked && !alias_isolation" not in block(memory, "bool pool_end_imported("):
            failures.append("pool_end_imported(): RX_VK_POOL_END_IMPORTED would import from the resolver under alias isolation")
        # (gpu_span_bind / gpu_span only from a consumer's failure branch: after its own gpu_buffer_bind / gpu_buffer of the same
        # arguments came back empty, earlier in the same function; whitespace and // comments aside, the arguments' text alike)
        span_call = re.compile(r"\bgpu_span(_bind)?\(")
        for path in sources(root):
            if path.name == "vk_memory.cpp" or path.suffix == ".h" or not vulkan(root, path):
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            lines = text.splitlines(keepends=True)
            offset = 0
            for n, line in enumerate(lines):
                code = strip_comment(line)
                for m in span_call.finditer(code):
                    fn, head = function_of(lines, n)
                    call = call_text(text, offset + m.start())
                    single = ("gpu_buffer_bind" if m.group(1) else "gpu_buffer") + call[call.index("("):]
                    earlier = " ".join((code_of("".join(lines[head:n])) + "\n" + code[:m.start()]).split())
                    if single not in earlier:
                        failures.append("%s:%d %s in %s: not in the failure branch of the same %s" % (path.name, n + 1, call, fn, single))
                offset += len(line)
    except (ValueError, SystemExit) as e:
        failures.append(str(e))
    if failures:
        print("\n".join("FAIL: " + f for f in failures))
        sys.exit(1)
    print("PASS: %d binding call sites in %d functions, each covered by the operation resolver before it binds; %d binder "
          "callers seamed; %d resolver functions bind nothing" % (sum(len(v) for v in seen.values()), len({k[1] for k in seen}),
                                                                  len(CALLERS), sum(len(v) for v in RESOLVER.values())))


if __name__ == "__main__":
    main()
