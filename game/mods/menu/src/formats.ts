// The menu's texts that hold printf conversions (%d, %s ...), as the renderer makes texts from them ("%d of %d" made
// "3 of 9"): a text made from one is translated through its format (tr.ts). Written from strings/'s keys; a format a
// renderer text adds goes here with its translations in strings/<lang>.json.
export const FORMATS: readonly string[] = [
  "%d items",
  "%d nits",
  "%d of %d",
  "%d: Device %d",
  "%d–%d of %d",
  "%s (monitor's)",
  "%s is already bound to %s. Remove that assignment and bind it to %s?",
  "%s is set: it chooses for this run.",
  "%s is used by %s.",
  "Base %.0f",
  "Base %.0f, %s",
  "Controller waits %d ms",
  "DLSS FG cannot run: %s",
  "Its runtime makes %u made frames at most: a lower Frame generation, or a newer nvngx_dlssg.dll.",
  "Key %d",
  "Native (%s, %ux%u)",
  "Not DLSS FG now: %s",
  "Page %d of %d",
  "Preset %c (RX_VK_DLSS_PRESET)",
  "Quantity %d",
  "Restore the default bindings and toggle for %s?",
  "Restoring in %d seconds.",
  "TV waits %d ms",
  "Testing: %d%% -> %d%%",
];
