# PsychoV35 automatic upscaler compatibility

This dependent rollout is work in progress. Native HDR and PsychoV35 remain player choices; Vanilla remains the default tone mapper.

## Prerequisites

Do not merge the default change until these support fixes have merged and their required checks have passed:

- [Upscaling Off](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/527)
- [TAAU replacement](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/528)
- [FSR 3.1 upscaling](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/536)
- [FSR 3.1 frame generation](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/605)

The compatibility switch `RX_VK_PSYCHOV35_DLSS` defaults on when unset or empty, with explicit `0` retaining a troubleshooting rollback. The shared temporal chain and independent FSR FG path use the same policy. This does not opt into FSR frame generation, change its 2x limitation, or enable HDR on an SDR display. Off and the spatial/FXAA replacement remain independent of this switch.

## Validation before rollout

Test the combined dependency tree, including Linux builds and AMD HDR gameplay. Compare compatibility on/off in the same scene, retain normal format/camera/depth rejection, and check cold launch, saved settings, scale, tone, HDR and frame-generation transitions. Recheck the outstanding Lake Hylia/Field transfer symptom in [issue344](https://git.magicbean.dev/MagicBeanDev/Longshot/issues/344); the merged scene-permutation fix addresses the confirmed ranch cause, not every possible transition fallback.

The tone-mapper control appears only with Native HDR. A prior harness attempted to change it after turning HDR Off, when the control was correctly hidden. Set HDR Native before editing that row; skip it while HDR is Off or Expanded. That harness error is not an upscaler-dependent menu visibility defect.
