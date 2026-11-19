# ReShade FX presets

Open **Graphics → Post-processing** in the Insert menu. The **ReShade preset** row offers Off, Warm, Cool and User.
Warm and Cool are built-in SDR grades. The renderer prepares an effect after it sees the gameplay scene at its
current size. The row shows the preparation result. If an import fails, the last working preset can continue at
the same scene size until you select Off or another preset.

## Import a preset

Select User and activate **Rescan ReShade presets** to create the folders beside the active `longshot_options.ini`.
Place the original INI in `reshade/presets`, FX and FXH files in `reshade/shaders`, and PNG textures in
`reshade/textures`. Rescan again and select the file on **User preset file**. The file name is saved separately so
adding a new preset preserves the selection. Rescan also reloads the selected user preset after an edit.

Longshot reads `Techniques`, `TechniqueSorting`, global and per-effect `PreprocessorDefinitions`, and numeric
uniform values under each `[shader.fx]` section. This INI selects the upstream Daltonize shader.

```ini
Techniques=Daltonize@Daltonize.fx

[Daltonize.fx]
Type=0
```

Copy `Daltonize.fx` and `ReShade.fxh` from reshade-shaders into the shader folder. If shaders in different
subfolders share a file name, give the relative file path in `Techniques`. An older bare technique name can resolve
to a shader with the same name. The menu and the run log report missing FX files, includes, texture files and
unsupported pass features.

## Supported effects

The first implementation targets fullscreen SDR graphics passes with a `COLOR` input, numeric scalar and vector
uniforms, single-level RGBA8 render targets and PNG textures. It runs after gameplay upscaling and before the game's
HUD. HDR and frame generation suspend it. Menus and movies have no gameplay scene on which to run the effect.
Effects that require depth, compute, mip chains, blending, stencil, multiple render targets or dynamic sources such
as timers and input are outside this implementation. Imported includes and textures must resolve within the shader
and texture folders. Paths containing a parent component or a drive name are refused.

Off performs no asset scan, shader compilation or extra GPU work. GPU resources from a previous active preset
are retired after their submissions complete.
