# OptiScaler

[OptiScaler](https://github.com/optiscaler/OptiScaler) is a separate open-source mod (GPL-3.0, by its own authors, not
Longshot's) that swaps one upscaler for another, from a menu of its own. Longshot ships it unchanged and leaves it off.

**Try Longshot's own upscalers first**: most players don't need OptiScaler. AMD FSR 3.1 is in every build. NVIDIA DLSS,
AMD FSR 4 and Intel XeSS are modules: turn them on in the launcher's build settings (each after its vendor's licence),
then choose one in **Graphics → Upscaler**. Frame generation is in the Graphics tab too.

OptiScaler is **Windows only**: it is a Windows DLL, and Longshot on Linux (a Steam Deck too) is a Linux program, which
can't load it. OptiScaler's own Linux notes are for Windows games under Proton or Wine.

## Turn it on

**Graphics → OptiScaler**, right under the Upscaler: **On**, then **Restart now**. The launcher's builder puts
OptiScaler beside the game when the game starts again (OptiScaler 0.9.5, its official signed release, checked by its
SHA-256), with its menu on <kbd>F5</kbd>. **Off** takes it out at the next
start (and renames a copy you put there yourself aside, `winmm.dll.off`, until you turn it On). Its AMD and Intel files
come from Longshot's own FSR 4 and XeSS modules.

OptiScaler is under the GPL-3.0, fakenvapi under the MIT licence: their texts and where their sources are come with the
game, in its `licenses` folder.

**OptiScaler's own frame generation stays off.** On Vulkan its only kind is Nukem's, which takes the frames of DLSS Frame
Generation and makes them with FSR 3: in Longshot it gave a black picture, and Longshot's own **Graphics → Frame
generation** already does both (FSR 3.1 FG on every GPU, DLSS FG on NVIDIA RTX 40 and 50). So Longshot doesn't ship
Nukem's file, and the builder keeps OptiScaler's frame generation and its key off before every start.

## Or put it there by hand

Only download OptiScaler from its [GitHub releases](https://github.com/optiscaler/OptiScaler/releases): its authors say it
has no other site. With **Graphics → OptiScaler** Off, the builder renames your copy aside when the game starts again
(`winmm.dll` becomes `winmm.dll.off`), and back when you turn it On; it never puts its own over yours.

1. **Open the game folder.** In the launcher, select the version and choose **Open folder**, then open `builds\default`:
   the folder with `longshot.exe` in it. (The `Longshot.exe` one level up starts the launcher's builder, not the game:
   OptiScaler does nothing there.)
2. **Copy OptiScaler's files there**, from its release's `.7z`. Keep the `longshot.exe` folder's own files: where
   OptiScaler has a file of the same name (`amd_fidelityfx_upscaler_vk.dll`, `libxess.dll`), keep Longshot's.
3. **Rename `OptiScaler.dll` to `winmm.dll`.** Longshot loads `winmm.dll` from its own folder when it starts. It loads
   `dxgi.dll` and `version.dll` only from Windows, so OptiScaler's usual `dxgi.dll` name does nothing here.
4. **Give OptiScaler's keys their own.** OptiScaler's defaults are Longshot's keys too: <kbd>Insert</kbd> opens both
   menus, and <kbd>Page Up</kbd>, <kbd>Page Down</kbd> and <kbd>End</kbd> move through Longshot's lists. In
   `OptiScaler.ini`, under `[Menu]`, set `ShortcutKey=0x74` (<kbd>F5</kbd>, its menu), and `FGShortcutKey=-1`,
   `FpsShortcutKey=-1` and `FpsCycleShortcutKey=-1` (its frame generation and FPS overlay: Longshot has its own). Or start
   the game and choose its menu key in **Controls** (it offers only keys Longshot doesn't use), then start the game again.
   Leave its frame generation off (`[FrameGen] Enabled=false`): it doesn't work in Longshot.

An update of Longshot keeps these files (it only replaces its own). A new version, or one from another channel, has a
game folder of its own: put them there too, or use the switch above.

## Use it

- In Longshot's **Graphics** tab, choose **NVIDIA DLSS** or **DLAA** as the **Upscaler**: OptiScaler takes DLSS's
  inputs and gives them to the upscaler its menu chooses. On a GPU that doesn't run DLSS, the launcher still builds it
  when you switch DLSS on in its build settings.
- **Graphics → Open OptiScaler** closes Longshot's menu and opens OptiScaler's. It shows only while OptiScaler is
  loaded, with its key, version and who signed it (OptiScaler's releases are signed by SignPath Foundation). In
  OptiScaler's menu, <kbd>Esc</kbd> closes it too.
- **Its key** (<kbd>F5</kbd> by default) opens OptiScaler's menu in play. With Longshot's menu open, it closes Longshot's
  menu and opens OptiScaler's, as Open OptiScaler does. When Longshot asks to restart for a change first, OptiScaler's
  menu waits for your answer: **Later** opens it, **Restart now** doesn't. On the Controls page the key does nothing,
  and no control can be bound to it.
- **Controls → OptiScaler menu key** changes its key (it takes effect when the game starts again).
- OptiScaler keeps its settings in `OptiScaler.ini` beside `longshot.exe`, and turning it **Off** keeps that file for
  the next time you turn it **On**. To have OptiScaler's defaults back, delete `OptiScaler.ini`: the next start puts a
  fresh one there.
- For frame generation, use Longshot's own **Graphics → Frame generation**, not OptiScaler's.

## When something goes wrong

Turn **Graphics → OptiScaler** Off and start the game again before you report a bug: Longshot isn't
made or tested with it. The game's log, `longshot_log.txt`, says which DLLs that aren't Longshot's were loaded, in a
`report: foreign` line, and a crash report has them under **DLLs beside the game that are not Longshot's**: a crash at
`winmm.dll+0x…` there is OptiScaler's, not Windows'.
