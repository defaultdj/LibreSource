# LibreSource usage reference

Start with the [quick start](../README.md#open-your-first-map) to build LibreSource and open a map. The examples below use a POSIX shell and a single-config CMake build. With a Windows multi-config generator, the Release executable is typically at `build\Release\libresource.exe`.

## Launchers

After building, use `./build/libresource gui` for the graphical launcher. Supply an explicit path as `./build/libresource gui "$game"` to bypass auto-detection. Change the game folder from the map browser. If the native folder picker is unavailable or the chosen folder is invalid, enter or paste the path in the fallback screen. During map preparation, use **Esc** or **Cancel** to return to the browser.

Use `./build/libresource launch "$game"` for the terminal launcher. Both launchers accept a game folder containing `gameinfo.txt` or an installation folder that contains such a game folder directly below it. The terminal map list includes BSPs in mounted folders and VPKs. Use **Up/Down**, **Page Up/Page Down**, or **Home/End** to navigate, then choose an action.

| Key | Action |
| --- | --- |
| **Enter** | Inspect the selected map's metadata |
| **V** | Open the interactive preview with SDL3, Vulkan, and `glslc` |
| **E** | Export world geometry and supported props as OBJ/MTL |
| **R** | Render a 960×540 PPM preview with Vulkan and `glslc` |

Terminal menu exports go to `libresource-previews/` in the working directory. The **R** action also writes an `_albedo.ppm` image with lighting disabled and a four-angle `_views.ppm` contact sheet. Menu navigation uses recognized UI WAVs from the mounted files when available and synthesized tones otherwise.

## Command-line tools

Set these paths to match your installation. Commands that take a BSP or VTF filename directly need a file on disk. Commands taking a game-relative asset path can read from mounted archives.

```sh
game="/path/to/Half-Life 2/hl2"
map="$game/maps/d1_trainstation_01.bsp"

# Preview the map interactively or render it to a file.
./build/libresource bsp-view "$game" "$map"
./build/libresource bsp-render-scene "$game" "$map" ./trainstation.ppm 1280 720

# Export the map with supported props and material textures.
./build/libresource bsp-scene-obj "$game" "$map" ./trainstation.obj

# Inspect a map, its static props, and the assets those props need.
./build/libresource bsp-info "$map"
./build/libresource bsp-static-props "$map" --details 20
./build/libresource bsp-models "$game" "$map"
```

Run `./build/libresource` without arguments for the full command syntax.

| Commands | Use |
| --- | --- |
| `scan`, `vpk-info`, `vpk-cat`, `asset-cat` | Find VPKs, inspect an archive, or write an asset to stdout |
| `bsp-info`, `bsp-entities`, `bsp-vis` | Inspect BSP lumps, entity text, or a cluster's PVS/PAS |
| `bsp-static-props`, `bsp-models` | Inspect static-prop records or check model and material resolution |
| `bsp-pak-list`, `bsp-pak-cat` | List an embedded BSP archive or write an entry to stdout |
| `bsp-materials`, `material-preview`, `vtf-convert` | Inspect material references or decode a texture to PPM |
| `bsp-obj`, `model-obj`, `bsp-scene-obj` | Export world geometry, a standalone studio model, or a textured scene with static props |
| `bsp-render`, `bsp-render-scene`, `bsp-view` | Render the world to PPM, include static props in the render, or open the interactive viewer |
| `vulkan-info` | Check that the Vulkan backend can initialize a device |

Add `--cluster id` to `bsp-scene-obj`, `bsp-render`, or `bsp-render-scene` to keep world geometry in the selected cluster's potentially visible set (PVS). Scene commands also filter props via their BSP leaf references. Brush entities are independent of this world-face filter. OBJ exports omit them. Add `--skin id` to `model-obj` to select a skin family. Standalone OBJ model exports preserve material names. Scene exports write resolved base textures as PPM files beside the MTL at their decoded resolution.

`bsp-static-props` reports the parse status, version, record stride, and dictionary, leaf, and instance counts. Add `--details` to list instances or `--details N` to limit the list. `bsp-models` exits with an error if a unique model request fails. Set `LIBRESOURCE_DEBUG_MODELS=1` to see per-resource details in the `[Models]`, `[ModelMaterials]`, and related diagnostics.

## Viewer settings and diagnostics

| Setting | Effect |
| --- | --- |
| `LIBRESOURCE_ANISOTROPY=1` | Disable anisotropy while keeping mipmaps. Choose `2`, `4`, `8`, or `16` to set the level, capped by the device. Applies to both renderers. |
| `LIBRESOURCE_FPS_TITLE=0` | Hide submitted-frame FPS in the window title |
| `LIBRESOURCE_MAX_FPS=75` | Cap the presentation rate without busy-waiting. Use a value from 1 to 1000, or 0 for no cap. |
| `LIBRESOURCE_VSYNC=0` | Prefer MAILBOX, then IMMEDIATE, where available. The default is FIFO. |
| `LIBRESOURCE_DEBUG_WINDOW=1` | Log SDL window and input state changes and swapchain resize diagnostics |

In the viewer, press **F3** to toggle rate-limited collision diagnostics and **F4** to print a snapshot of the current position and collision state. `[Lightmap]` reports atlas dimensions, packed faces, and overflow. `[PropLighting]` counts lit and fallback instances. `[Filtering]` reports active anisotropy, the number of mipmapped textures, and the extra upload payload, excluding driver allocation overhead.

## Brush entities

Press **F5** in the interactive viewer to hide or restore brush geometry and entity models while keeping the world and static props visible. The `[Entities]` log lists the entity count, bound models, drawable faces, and pending events.

The viewer and offscreen renderer place supported BSP submodels at their map origins and angles. They share the world's material and lighting paths. The viewer checks `func_lod` distance from the model center in first-person mode. Orbit views show all enabled levels of detail. Triggers, clipping volumes, and area portals are excluded. Visibility proxies targeted by `func_areaportalwindow` are omitted until distance fading is supported.

Scene previews also place unparented, unit-scale `prop_dynamic` models such as window frames when they have no default animation and at most one bone. Multi-bone models need skeletal posing and are omitted. The world-only `bsp-render` command and OBJ exports omit entity models.

The runtime tracks named groups, initial visibility and a subset of `logic_auto` outputs. Unconditional `OnMapSpawn` events can send `Enable`, `Disable`, `Toggle`, and `Kill` to an exact target name. Events with the same delay keep their file order. Disabled brushes such as `func_brush` disappear. Disabling a door or platform leaves its geometry visible. Offscreen renders show the initial state after zero-delay events. The viewer also advances delayed events. The `bsp-entities` command preserves repeated outputs.

Doors, buttons, platforms, and breakable surfaces are shown in their authored poses. Movement, parenting, damage, collision with brush entities, and general entity I/O remain unsupported. Distance cutoffs are abrupt and entity-specific tint and partial opacity are not simulated.

## Formats and rendering

- **Search paths.** Game files can come from loose directories, VPK v1/v2 archives, or the BSP pakfile. BSP pakfiles take priority, and loose files win over VPK assets within a mount. Lookup is case-insensitive, rejects path traversal, and supports common `gameinfo.txt` tokens including `|gameinfo_path|` and `|all_source_engine_paths|`. VPK payloads are read on demand. BSP pakfiles support stored ZIP entries and, with zlib, deflated entries. VPK CRC verification is pending.
- **BSP geometry.** VBSP versions 17–21 are supported. World geometry uses BSP faces, with `NODRAW` and `SKIP` faces omitted and sky surfaces handled separately. The viewer draws displacement grids of powers 2–4 using Source's alternating cell diagonals. Neighbor stitching and runtime displacement LOD are pending. Optional liblzma decodes compressed BSP lumps with bounded output sizes and dictionaries. Flagged or compressed Game Lump payloads remain unsupported.
- **Materials and textures.** VMT parsing supports bounded `Patch` includes. VTF v7.0–7.4 2D formats include RGBA8888, BGRA8888, BGRX8888, RGB888, BGR888, DXT1, DXT3, and DXT5. Animated VTFs use frame zero. Cubemaps and volume textures are unsupported. The renderers support basic `$basetexture2` displacement blending, `$alphatest` with `$alphatestreference`, and approximate face-depth sorting for `$translucent`. The scene preview uses white for materials with no diffuse texture reference and magenta for diffuse textures it can't load. OBJ exports leave those materials untextured.
- **Filtering.** Both renderers select a diffuse or transition base level up to 1024 pixels per dimension when available and retain the supplied smaller levels. Trilinear filtering falls back to nearest if the format lacks linear filtering. Sky, lightmap, and water normal images use a single level.
- **World and prop lighting.** Eligible planar faces use the first LDR RGBExp32 light style in a linear RGBA8 atlas up to 4096×4096. Patches have a replicated one-texel border. Conversion uses `channel * 2^exponent / 255`, clipped before filtering, with a 3.5% ambient floor. Displacements and atlas overflow use vertex lighting. Static props use LDR ambient cubes sampled at the lighting origin or transformed model center. `UnlitGeneric` bypasses lighting, and supported opaque `VertexLitGeneric` materials can use diffuse alpha for `$selfillum`. HDR, animated light styles, VHV lighting, direct model lights, and dynamic shadows are pending.
- **Static props.** Game Lump versions 4, 5, 6, and 10 are supported. Models use matching MDL v44 or v48, VVD v4, and VTX v7 files. The preview uses LOD 0 and the first model in each body part, with the selected skin family or family 0 as a fallback. Bone skinning, flexes, animation, and runtime bodygroup selection are pending.
- **Sky and water.** The viewer draws depth-tested 2D skies through SKY and SKY2D faces in first-person and noclip views, using six LDR sky materials, including half-height sides. Orbit and offscreen previews omit the sky shell. The interactive water pass approximates tint and scrolls two samples of the first normal-map frame. Offscreen water uses the diffuse fallback. HDR skies, 3D skyboxes, reflections, refraction, underwater fog, and swimming are pending.
- **Interactive movement.** The viewer advances player physics in bounded 120 Hz fixed steps and interpolates the first-person camera. It supports ground and air acceleration, jumping, gravity, brush collision, sliding, steps, and slopes. Collision with dynamic entities, models, water, and displacements is pending.

CTest runs synthetic fixtures for data formats, collision, scene preparation, and launcher behavior. Builds with SDL3 add a GUI lifecycle test using the dummy video driver. Builds with the Vulkan renderer add offscreen lighting and filtering tests that can skip when no Vulkan device is available. To run AddressSanitizer and UndefinedBehaviorSanitizer with a compatible compiler, configure a separate build with `-DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"` and `-DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"`.
