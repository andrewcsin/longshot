# Segmented binding: the consumers of SegMem

On MoltenVK one device allocation, and so one host import, is capped
(41,747,087,360 bytes on an M4 Max). SegMem (`gpu/vk/vk_memory.cpp`) imports a
connected guest span that one operation needs and that is larger than the cap as
disjoint, adjacent segments. Each segment is one memory, cut where
`gpu/vk/span_segments.h`'s planner puts the cuts. A view inside one segment binds
as any other. A view across a cut is never one memory: `gpu_buffer_bind` and
`gpu_buffer` return it empty, and the consumer binds it piece by piece instead.
This page is about those consumers. They are four lanes, which code in parallel
against one frozen contract.

## The gate

Every new behaviour of the four lanes is gated to Apple (MoltenVK). On Windows
and Linux, behaviour, descriptor layouts, push ranges and SPIR-V stay byte for
byte what they are. That is the parent's decision for the owner's away time. The
changes that would reach every platform (the consumer plan's section 9, O1 to O7:
a feature gate instead of Apple, a default sampler, uniform reads past the bound
range, null substitutes elsewhere, native texel truncation elsewhere) wait for the
owner. Apple gets the full behaviour, including piece arrays for native texel views
over `maxTexelBufferElements`.

The segmented paths are Apple-only by construction. A domain is made only under
alias isolation (`memory_admission_on()`, macOS), so off it `gpu_span_any()` is
false for the whole run and every consumer stays on its single path. New Apple-only
code uses `#if defined(__APPLE__)`, the only spelling.

## The contract (C0)

C0 is one inert commit: declarations, stubs, fields and constants only. No SPIR-V,
layout or push range changes, and no new work while no domain exists.
`sizeof(Program)` is unchanged too, because `presence_words` sits in what was
padding. The doc comments at each declaration are the contract; the dated report
`reports/2026-11-14-seg-contract.md` (outside the repository) copies the final
signatures.

- `gpu/vk/vk_internal.h`, SegMem's consumer interface:
  - `gpu_span_any()`: is any domain live? This is the first test of every consumer.
    A relaxed count stored in `seg_commit`. Domains are kept for the run, so once
    true it stays true.
  - `gpu_span_bind` and `gpu_span` (the `gpu_buffer` flavour: import buffers, no
    written marks, no mirror).
  - Every piece's `guest` is the translated guest address. Its `address` is its
    buffer's device address: the import's, or the mirror's when the binding is the
    mirror; 0 only where `bufferDeviceAddress` is off.
  - Staleness: `cut_gen` keys piece counts; `cut_gen` plus `gpu_bind_stamp()`
    (`SpanLayout::bind_stamp`) key piece buffers. A segment can be imported again
    with its cuts kept.
  - `span_unused_piece`: returns `{null_storage, 0, 1}` (a 1-byte storage range has
    `OpArrayLength` 0 in every view the emitter measures). SegBind sets it.
  - The SegArena: `SegArenaRef`, `seg_arena_take`, `seg_gather` and `seg_scatter`,
    the current recording's gather buffer. An empty ref means no room, and the
    caller reports it loudly.
- `gpu/vk/vk_texture.h`: `texel_view_pieces` and `texel_piece_views`, the texel
  piece views.
- `gpu/vk/vk_shader.h`: `Program::presence_words`.
- The back end:
  - `emit_spirv.h`: `PRESENCE_PUSH_OFFSET` (88).
  - `profile.h`: `Profile::emulate_null_descriptors`.
  - `backend/bindings.h`: `Bindings::presence` and `presence_read`, with the bit
    numbering rule, which the emitter and the descriptor writer both follow.
- `tests/test_resolver_coverage.py`:
  - every `gpu_span_bind` and `gpu_span` call is a listed binding site;
  - each must follow its own `gpu_buffer_bind` or `gpu_buffer` with the same
    arguments;
  - the list is `SITES_BASE` plus one block per lane, merged when the check runs.
- `tests/test_segmented_domains.py` executes the contract: the count, the pieces,
  the addresses, the stamp and the translated guest.

Each lane writes only under its own heading below, and adds sites only to its own
block in `test_resolver_coverage.py`. Integration order: SegBind before or with
SegXfer (the arena's bodies), TexelDesc before or with NullShader (the presence
push), and all four in one release with the segmented shader and texel codec
commits (one program cache rebuild).

## SegBind (L1)

Scope: `gpu/vk/vk_draw.cpp`'s descriptor core:
- storage piece arrays (singles, tables, bare, wide and shrink entries, with
  `span_unused_piece` for unused, unbound and post-failure slots);
- uniform gathers;
- vertex, index, indirect and dispatch-argument gathers in `draw()` and
  `dispatch()`;
- descriptor counts and layouts from `Program::seg`, with the push range grown by
  `presence_words`;
- segmented variant selection;
- the pipe-note and compute-note exclusions;
- the 16-byte `zero_buffer` storage fix and the 64 KiB uniform null;
- the SegArena's bodies.

Sites: `SITES_BIND`.

## SegXfer (L2)

Scope: replay writes, copies and fills (`gpu_write`, `NOP_COPY_B2B`,
`NOP_CLEAR_BUF`); B2T and T2B (`vk_xfer.cpp`); the GPU unswizzle's source
(`upload_unswizzle_gpu`, through `gpu_span`); and the side readers:
- the temporal actor;
- the diagnostic copies;
- the mesh-indirect convert;
- the mesh fallback's indirect input.

Gathers and scatters go through the SegArena. Sites: `SITES_XFER`.

## TexelDesc (L3)

Scope: the renderer's half of the texel codecs (views of the carrier format,
whole-texel ranges, zero views); the texel piece views (`texel_view_pieces`,
`texel_piece_views`, through `gpu_span`); the null dummies by view type and format
class, and the null samplers (`null_dummies.h`, `make_dummies`); and the presence
words, written per the numbering rule and pushed at offset 88. Sites:
`SITES_TEXEL`.

What it does (all of it Apple-gated where it is new, by the parent's rule):
- **Views.** `texel_buffer_view(t, v, storage, plan)` binds `plan.view` over the
  texture's bytes: the format's own, an alias (D16, D32F, S8), a typed access's
  declared format, or a carrier (R8, R16, R32 UINT, k elements a texel). The range
  is whole texels, at most `maxTexelBufferElements` of the view's elements.
  `plan.zero` gives a cached 16-byte view over zeros. The key stays
  `(format, offset, range)` with the backing. With codecs off, nothing changes.
- **Pieces.** `texel_view_pieces` counts as `texel_piece_views` cuts: at a domain's
  cuts (`span_segments::texel_pieces`, in view elements) and at runs of at most
  `maxTexelBufferElements` on Apple, even with no domain (an over-long view). The
  count can pass 255; SegBind then refuses the variant loudly.
  - Each piece view sits on its segment's buffer, in the same cache.
  - A seam (a native 3- or 12-byte texel a cut splits, codecs off only) is refused
    loudly, as is a written seam. The whole element is then absent.
- **Stand-ins.** These exist only where `null_dummies_on()`: Apple without
  nullDescriptor. An absent texel element gets the zero view of the format its
  variant's shader declares (from its texel answer), every slot of it. Sampled
  and storage images get 1x1 zero images by view type and class or format. A
  stand-in element samples through the null samplers (nearest, clamp to edge,
  LOD 0; NEVER for a depth one). A real view whose sampler failed takes the
  default sampler. Elsewhere a failed descriptor stays `VK_NULL_HANDLE`, byte for
  byte as before.
- **Presence.** `DescWriter::presence` holds one bit per element of the four
  kinds, in build order: set for a real resource, clear for a stand-in, including
  a zero plan on a bound slot. A graphics build's words are kept per thread, so a
  dispatch in between leaves them alone. `push_presence` pushes
  `Program::presence_words` of them at offset 88, after the 88-byte push.

Checks: `tests/test_texel_buffer_ownership.py` (views, pieces, release),
`test_texel_views_plan.py` (the lambda's plans, zero formats, pieces, the
emitted modules), `test_null_dummies.py` (the tables and `null_dummies_make`),
`test_null_descriptors.py` (stand-ins, bits, B2 identity, `presence-map.json`) and
`test_null_layout_push.py` (the push). Probe: `reports/TexelDescProbe-files/`.

## NullShader (L4)

Scope: the back end's half of the null-descriptor design:
- direct storage accesses guarded against `OpArrayLength`;
- presence-bit reads before size and LOD queries and before texel and
  storage-image accesses;
- the segmented helpers' last piece made conditional;
- `Profile::emulate_null_descriptors`, set in `make_profile` on Apple only, with
  its translator stamp word;
- `Program::presence_words` set from the emitted `Bindings`;
- `presence_words` kept by the program cache.

With the profile bit off, every module stays byte for byte as it is
(`tests/test_seg_shader.py --base-tree`).
