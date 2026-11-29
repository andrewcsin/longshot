# OPT-031: Staging arenas a load used a moment ago are kept, not made again every second frame

## ID

OPT-031

## Source location

- `gpu/vk/vk_texture.cpp:5943` (the rule and why), `gpu/vk/vk_texture.cpp:5949` (`RX_VK_STAGING_BURST_S`, 2 s)
- `gpu/vk/switches.def:858` (`RX_VK_STAGING_BURST_S`)
- `gpu/vk/device_policy.h:189` (`staging_keep`: what a card keeps between loads)
- Commit: `26ce01b5e` (#568, 2026-11-16)

## Original problem

On a card of 6.5 GB or less, a load that uploads textures in frames that follow each other made a new 64 MB staging arena
about every second frame and freed it a frame later: 14 to 17 arenas an arrival on a Steam Deck, about 13 ms of the replay
thread each (`26ce01b5e`). An arena is free for reuse only once the GPU finished the submission that read it, which
`texture_frame` learns after the next frame has already staged, so back-to-back staging needs two arenas taking turns; with
64 MB kept, the idle one went at every second present (`gpu/vk/vk_texture.cpp:5943`).

## Explanation

An idle arena staged into in the last 2 s stays, up to 256 MB of them, whatever the card's keep limit. Two seconds after the
load's last upload the old limits hold again. Not while VRAM is near the driver's allowance (`pool_pressure`): there the
arenas are VRAM behind the BAR, and the extra would come off what the load's textures need.

## Rationale

The arenas are needed again at once; freeing them between two frames of one load buys nothing. 256 MB is what a card over
6.5 GB keeps anyway, so nothing changes there (`26ce01b5e`).

## Hardware dependency

Cards whose keep limit is 64 MB (6.5 GB or less); measured on a Steam Deck OLED (RADV) (evidence: Steam Deck, not Intel).
A 12 GB B580 keeps 256 MB already by this rule, so the change does nothing there.

## Limitations

- The arrival as a whole is not measurably shorter, and no frame rate gain is claimed (`26ce01b5e`).
- Up to 192 MB more held for 2 s after a load on small cards.

## Evidence

`26ce01b5e` (Steam Deck OLED, RADV VANGOGH, headless, three runs each, not Intel): arenas made in a Hyrule Field arrival 16 to
4, time making them 225 to 58 ms, upload time in frames over 60 ms 292 to 170 ms; Kokiri Forest 15 to 5 arenas, 192 to 72 ms;
time in slow frames and GPU memory at the end within the spread.

## D3D12 equivalent

Not needed in this form: the D3D12 back end stages through one 256 MB upload ring made at start (`gpu/d3d12/d3d_draw.cpp:59`
`kUploadBytes`), reused as lists retire, so a load makes no staging allocations. An upload returns false when the ring has no room
(`gpu/d3d12/d3d_texture.cpp:1426`, `upload_astc`'s comment); what a load that needs more than the ring holds in flight then
costs on the B580: to verify.

## Class

C

## Lifecycle status

Adopted (Vulkan)

## Links

- Vulkan PR #568; issue #395
- Test: `tests/test_staging_burst.py`
- Related: OPT-021 (a refused submit frees the idle arenas), OPT-022 (where host-visible arenas are placed)
