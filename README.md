# LibreSource

LibreSource is an **independent, open-source compatibility engine project** targeting games built on Valve's Source engine, with Half-Life 2 as a long-term compatibility target. The renderer direction is Vulkan. The project is inspired by the scope of projects such as OpenXRay: implement original engine code and load data from the user's own game installation.

This is early-stage software, **not a complete playable game engine yet**, and it cannot launch Half-Life 2. Implemented so far: a launchable keyboard-driven terminal menu with UI sounds, an SDL3 graphical launcher with game-folder selection and a searchable map browser, VPK v1/v2 archive reading, a loose-file/VPK game search path, Source VBSP metadata/entities/geometry parsing, an optional Vulkan GPU bootstrap, an offscreen CLI BSP renderer, and an SDL3 Vulkan swapchain renderer for interactive BSP scenes.

## Current capabilities

- Launch a keyboard-driven terminal menu with `libresource launch <game-path>` (or `./run.sh <game-path>` / `run.bat <game-path>` to configure, build and launch). Launch `./run.sh` or `libresource gui` without a path to open the SDL graphical launcher. It first reuses the last valid game folder, then searches standard Steam libraries for Half-Life 2, and only opens the folder picker if neither is found; `libresource gui <game-path>` overrides auto-detection. The GUI reuses a saved install or auto-detects Half-Life 2 in Steam libraries, lets you change game folders from the browser, filters discovered `.bsp` maps as you type, displays map-preparation progress with Esc/Cancel support, and opens the orbit preview. In a preview, press `P` to enter player mode at a recognized BSP spawn; `V` toggles diagnostic noclip and can start a free-flight view without a recognized spawn. Use `WASD`, mouse/arrow keys, `Space` to jump, `Left Ctrl` to descend in noclip, and `Shift` to accelerate noclip. `R` respawns/resets, `F3` toggles throttled collision diagnostics, `F4` prints a diagnostic snapshot, and `P` returns to orbit. If the native folder picker is unavailable or the selected folder is invalid, enter or paste a folder path in the fallback screen; use Enter to continue. The graphical map browser requires SDL3 at build time; its interactive Vulkan preview additionally requires the Vulkan SDK and `glslc`. The terminal launcher accepts either a game folder containing `gameinfo.txt` or a parent install folder with a game folder directly below it. Menu navigation plays short synthesized UI tones; when recognized UI WAVs are present in mounted game files, the menu uses those instead. The terminal map browser enumerates `.bsp` files from loose game folders and VPK indexes; use Up/Down or PgUp/PgDn (Home/End jump to the start/end) to select a map, `V` to open its interactive preview directly (when built with Vulkan, `glslc`, and SDL3), or Enter to inspect map metadata. Press `E` on a map to export its BSP world geometry and supported static props as OBJ/MTL under `libresource-previews/` in the current working directory. Press `R` to render a 960×540 static map preview to PPM (requires Vulkan and `glslc` at build time); it writes the primary vertex-lit image, an `_albedo.ppm` diagnostic with vertex lighting disabled, and a `_views.ppm` 2×2 contact sheet from four azimuth angles (45°, 135°, 225°, 315°). The render includes available static props and supported VMT/VTF textures. With SDL3, Vulkan headers/loader, and `glslc` available at configure time, `libresource bsp-view <game-dir> <map.bsp>` opens a resizable SDL3 Vulkan window and presents directly through a Vulkan swapchain. The prepared world-space vertex/index buffers and material textures are uploaded once; camera movement updates a vertex-shader push constant and does not read the image back to the CPU. Opaque face ranges are batched by material; translucent faces are sorted by camera depth. Drag to orbit, use the wheel to zoom, press `P` for player mode, move with WASD, jump with Space, reset with `R`, and close with Escape. The viewer runs player physics with a bounded 120 Hz fixed-step accumulator and interpolates the first-person camera between simulation ticks. It reports submitted-frame FPS in the title by default; set `LIBRESOURCE_FPS_TITLE=0` to disable title updates or `LIBRESOURCE_MAX_FPS=75` (or another positive limit) to cap presentation without busy-waiting. `LIBRESOURCE_VSYNC=0` prefers MAILBOX then IMMEDIATE; the default is FIFO. `LIBRESOURCE_DEBUG_WINDOW=1` enables SDL size/focus/mouse and swapchain-resize diagnostics. `F3` enables rate-limited collision/step logs and `F4` prints a position/collision snapshot. The GUI launcher retains its own SDL renderer window and hands prepared scenes to a separate Vulkan viewer window. Preview material textures use the largest available VTF mip up to 1024 pixels per dimension for faster loading; OBJ texture exports keep full resolution. Water reflection/refraction materials are currently reported as unsupported and use the preview fallback. UVs are preserved in OBJ exports, and supported VMT `$basetexture` links are decoded from VTF into PPM files referenced by the MTL; missing or unsupported textures remain untextured. Static-prop Game Lump parsing is exposed for inspection: `bsp-static-props <map.bsp> [--details [N]]` prints structured `[BSP]`/`[GameLump]`/`[StaticProps]` diagnostics (parse status such as `parsed`, `no_game_lump`, `no_static_props_entry`, `empty_static_props`, `unsupported_version`, `invalid_records`, plus sprp version, record stride, dictionary/leaf/instance counts and optional per-instance details), and `bsp-models <game-dir> <map.bsp>` runs the headless model pipeline with `[Models]`/`[ModelMaterials]` statistics and VMT/VTF existence checks. Runtime diagnostics use the `[BSP] [GameLump] [StaticProps] [Models] [ModelMaterials] [ModelScene]` tags; `LIBRESOURCE_DEBUG_MODELS=1` enables per-resource model load diagnostics. This is an early launch shell, not the game's original VGUI menu; the experimental player mode is only a movement prototype, not a complete playable game runtime.
- Mount a game directory and read loose files or VPK assets. VPK lookups use an entry index and seek directly to requested payload bytes rather than reopening and loading an entire data archive for every asset. `GameFileSystem` resolves common `gameinfo.txt` search-path tokens such as `|gameinfo_path|` and `|all_source_engine_paths|`, so CLI tools and the launcher can access shared base-game content for episodic installs. Loose files win over archives within a mount, game paths are case-insensitive, and path traversal is rejected.
- Parse Source VBSP maps (versions 17–21): validate the header and lump bounds, report lump sizes/record counts, parse entity key/value text, inspect worldspawn metadata, extract common player spawn points and yaw, sweep axis-aligned player hulls against solid/player-clip BSP brushes, and resolve face-to-material names from the BSP texture lumps. The player controller spawns from those points and uses fixed-step ground/air acceleration, friction, jump and gravity, swept multi-plane sliding, step-up/down, walkable-slope detection, and static solid/player-clip brush collision; the SDL/Vulkan viewer connects it to WASD, mouse look, and the first-person camera. Dynamic entities, water, and displacement collision remain unsupported. With liblzma available at build time, Source LZMA-compressed lumps are decoded transparently with output-size and dictionary safety limits.
- Decode Source visibility-lump PVS/PAS RLE rows and map visible clusters back to faces through BSP leaves. `bsp-render --cluster` can exclude faces outside a selected cluster's PVS.
- Parse VMT/KeyValues material scripts, including comments, nested objects, escaped strings and UTF-8 BOMs; texture loading follows bounded VMT `Patch` include chains to locate diffuse basetextures. `bsp-materials` resolves the referenced VMT files through the mounted game search path and reports shader/base-texture metadata.
- Decode common VTF v7.0–7.4 2D images: RGBA/BGRA/BGRX8888, RGB/BGR888 and DXT1/DXT3/DXT5. Animated textures use frame zero; cubemaps, volumes and unsupported pixel formats are rejected. `material-preview` follows a VMT `$basetexture` through the game search path and writes a PPM preview.
- Reconstruct drawable face polygons and per-face UVs from BSP vertices, edges, surfedges, texinfo and texdata; include only world-model faces (brush-entity submodels are omitted), omit `SURF_SKY`, `SURF_SKY2D`, `SURF_NODRAW` and `SURF_SKIP` faces, validate surfedge loops, fan-triangulate ordinary faces, and export as Wavefront OBJ. Displacement faces use their power 2–4 displacement-vertex grids, including displacement alpha and Source's alternating cell diagonals; basic `$basetexture2` vertex-alpha blending is applied for transition materials, and VMT `$alphatest` materials discard transparent texels using `$alphatestreference`, with basic shader-specific defaults for `UnlitGeneric` versus lightmapped/vertex-lit materials; `$translucent` materials use approximate face-centroid back-to-front alpha blending in the preview; intersecting translucent surfaces are not fully sorted. Neighbor stitching and runtime LOD are not implemented. The renderer also bilinearly samples the first RGBExp32 light style at face vertices, providing a vertex-lit approximation.
- Bootstrap Vulkan when the Vulkan SDK is found: create an instance, select a GPU with a graphics queue, and create a logical device.
- When both Vulkan and `glslc` are available, render triangulated BSP geometry offscreen through a Vulkan graphics pipeline and write a PPM image (`bsp-render`). BSP texinfo generates per-face UVs; VMT `$basetexture` references resolve through the mounted game filesystem and decoded VTF base textures are sampled in Vulkan. The first RGBExp32 light style is sampled bilinearly at vertices (not uploaded as a full-resolution lightmap); a small ambient floor keeps under-lit surfaces visible in this inspection preview. Missing/unsupported textures use a magenta fallback. A selected cluster can apply PVS face culling. The view remains a fixed isometric inspection render, not the interactive game renderer.
- Load static studio geometry from matching MDL v44 or v48, VVD v4 and VTX v7 files. Out-of-range skin families default to family 0. LOD 0 strip groups are remapped through VVD fixups and MDL mesh offsets, and MDL skin-family tables assign material names/VMT paths to meshes (`model-obj --skin id` selects a skin family). OBJ output retains `usemtl` assignments. Standalone `model-obj` preserves material names but does not resolve their textures. `bsp-scene-obj` resolves simple VMT `$basetexture` references through loose files, VPKs and the BSP pakfile, decodes supported VTFs to PPM, and writes a matching MTL; unsupported/missing materials remain untextured. Neither path applies bone skinning, flexes, animation, or runtime bodygroup selection; each model uses the first model in each body part.
- Parse BSP static-prop game lumps (versions 4, 5, 6 and 10) and export BSP world geometry plus available prop models as an OBJ/MTL scene (`bsp-scene-obj`). Prop assets are read directly through BSP pakfile and mounted loose-file/VPK search paths, cached by model path and skin, and positioned using BSP origin and Source pitch/yaw/roll. Base textures found through VMT/VTF are written as PPMs beside the MTL. Optional `--cluster id` applies the selected cluster's PVS to both world faces and static props through each prop's BSP leaf list. `bsp-render-scene` uses the same assets and transforms to append supported static-prop geometry to the BSP mesh before rendering the textured scene with the offscreen Vulkan renderer; unavailable or unsupported prop models are skipped with a warning, and this remains a static LOD 0 bind-pose preview.
- Parse the ZIP archive embedded in a BSP pakfile, list entries (`bsp-pak-list`) and write one requested asset to stdout (`bsp-pak-cat`). BSP pakfile assets take priority in `GameFileSystem`, so static-prop model companions can resolve from the map archive. Stored ZIP entries work without optional dependencies; deflate requires zlib. The tools never execute or extract game content automatically.

Flagged/compressed game-lump payloads are not decoded; static-prop records are currently supported for game-lump versions 4, 5, 6 and 10. The interactive Vulkan preview displays world geometry and supported static props. Model collision, skeletal animation, advanced material shaders, full-resolution lightmap atlases, HDR, animated light styles, VPK CRC verification, scripting, networking and game-specific runtime behavior remain future work.

## Build and tests

Requirements: CMake 3.20+ and a C++20 compiler. The launch menu audio backend (miniaudio 0.11.26) is included in the repository, so no separate audio SDK is required. Vulkan is optional for the data tools; install the Vulkan SDK to build the GPU bootstrap. `bsp-render` additionally requires `glslc`, normally included with the Vulkan SDK. liblzma and zlib are optional; when found at configure time, they enable Source BSP lump decompression and deflated BSP pakfile assets, respectively. Stored BSP pakfile assets need no zlib.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
./build/libresource vulkan-info
```

The test suite covers VPK/BSP/pakfile/material/VTF/visibility/model decoding plus static-prop Game Lump parsing, static-prop model resolution, realtime scene batching, and map-preview preparation. With SDL3 enabled, a dummy video driver also checks browser reuse and recovery from a preview error. For sanitizer runs, configure a separate build directory with `-DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"`.

## Developer commands

Use files from your own installation; no game assets are included.

```sh
# Easiest launch: configure/build if needed, then open the LibreSource menu
./run.sh "/path/to/steamapps/common/Half-Life 2"
# On Windows, use run.bat instead
# Or, after building once, launch the menu directly
./build/libresource launch "/path/to/steamapps/common/Half-Life 2"

# Find Source VPK directory archives below a game folder
./build/libresource scan "/path/to/steamapps/common/Half-Life 2"

# Read an asset through the mounted loose-file + VPK search path
./build/libresource asset-cat "/path/to/steamapps/common/Half-Life 2" "materials/console/console01.vmt"

# Inspect a VPK directly or print an individual VPK asset to stdout
./build/libresource vpk-info "/path/to/hl2/pak01_dir.vpk"
./build/libresource vpk-cat "/path/to/hl2/pak01_dir.vpk" "materials/console/console01.vmt"

# Inspect Source BSP lumps and entity text
./build/libresource bsp-info "/path/to/hl2/maps/d1_trainstation_01.bsp"
# Structured static-prop (sprp) Game Lump inspection: parse status, sprp version,
# record stride, dictionary/leaf/instance counts; --details [N] lists instances
./build/libresource bsp-static-props "/path/to/hl2/maps/d1_trainstation_01.bsp"
./build/libresource bsp-static-props "/path/to/hl2/maps/d1_trainstation_01.bsp" --details 20
# Headless static-prop model pipeline diagnostic (models + material VMT/VTF decode);
# exits non-zero when a unique model request fails. Set LIBRESOURCE_DEBUG_MODELS=1
# for per-resource load/skip details instead of the first five failures.
./build/libresource bsp-models "/path/to/steamapps/common/Half-Life 2/hl2" "/path/to/hl2/maps/d1_trainstation_01.bsp"
./build/libresource bsp-pak-list "/path/to/hl2/maps/d1_trainstation_01.bsp"
./build/libresource bsp-pak-cat "/path/to/hl2/maps/d1_trainstation_01.bsp" "materials/custom/example.vmt"
./build/libresource bsp-vis "/path/to/hl2/maps/d1_trainstation_01.bsp" 12
./build/libresource bsp-entities "/path/to/hl2/maps/d1_trainstation_01.bsp"
./build/libresource bsp-materials "/path/to/steamapps/common/Half-Life 2" "/path/to/hl2/maps/d1_trainstation_01.bsp"
./build/libresource material-preview "/path/to/steamapps/common/Half-Life 2" "materials/brick/brickwall001a.vmt" ./brick.ppm
./build/libresource vtf-convert "/path/to/hl2/materials/brick/brickwall001a.vtf" ./brick.ppm
./build/libresource bsp-obj "/path/to/hl2/maps/d1_trainstation_01.bsp" ./d1_trainstation_01.obj
# Static geometry preview from matching model files; writes OBJ with positions, normals and UVs
./build/libresource model-obj "/path/to/hl2/models/props_c17/oildrum001.mdl" "/path/to/hl2/models/props_c17/oildrum001.vvd" "/path/to/hl2/models/props_c17/oildrum001.dx90.vtx" ./oildrum001.obj
# Choose another MDL skin family (if the model defines one)
./build/libresource model-obj "/path/to/hl2/models/props_c17/oildrum001.mdl" "/path/to/hl2/models/props_c17/oildrum001.vvd" "/path/to/hl2/models/props_c17/oildrum001.dx90.vtx" ./oildrum001_skin1.obj --skin 1
# Compose BSP geometry with static-prop model assets found in loose files/VPK archives
./build/libresource bsp-scene-obj "/path/to/steamapps/common/Half-Life 2/hl2" "/path/to/hl2/maps/d1_trainstation_01.bsp" ./d1_trainstation_01_scene.obj
# Optionally export only the selected PVS cluster's world faces and static props
./build/libresource bsp-scene-obj "/path/to/steamapps/common/Half-Life 2/hl2" "/path/to/hl2/maps/d1_trainstation_01.bsp" ./cluster-12.obj --cluster 12
# Requires Vulkan SDK plus glslc; writes an offscreen PPM image
./build/libresource bsp-render "/path/to/steamapps/common/Half-Life 2" "/path/to/hl2/maps/d1_trainstation_01.bsp" ./d1_trainstation_01.ppm 1280 720
./build/libresource bsp-render "/path/to/steamapps/common/Half-Life 2" "/path/to/hl2/maps/d1_trainstation_01.bsp" ./cluster-12.ppm --cluster 12
# Render world geometry and supported static props together (optionally with PVS culling)
./build/libresource bsp-render-scene "/path/to/steamapps/common/Half-Life 2/hl2" "/path/to/hl2/maps/d1_trainstation_01.bsp" ./d1_trainstation_01_scene.ppm 1280 720
```

## Development roadmap

1. **Game-data foundation — implemented, expanding.** VPK v1/v2, mounted search paths, BSP metadata/geometry, visibility, pakfiles, common VTF/VMT decoding, static studio models, and synthetic regression fixtures are in place. Remaining work is broader format coverage and compatibility testing against user-owned maps.
2. **Map-preview vertical slice — first pass implemented.** Start the terminal launcher or SDL graphical launcher with a game install, browse discovered BSPs, select a map, load its geometry, props, and materials, and orbit it in the SDL preview. The GUI supports installation-folder selection, live map filtering, preparation progress, and return-to-browser navigation. Scene preparation is exposed separately with progress events so other front ends can reuse it.
3. **Interactive renderer — first direct-presentation path implemented.** The SDL3 viewer creates a Vulkan surface and swapchain, keeps scene buffers and textures resident, transforms vertices in a vertex shader, batches opaque ranges by material, and presents with two frames in flight. Resize/minimize handling and FIFO-by-default presentation are implemented. The offscreen renderer remains available for CLI image output. Visual and runtime validation on a real GPU is still required.
4. **Playable map — experimental player mode wired to the realtime viewer.** Press `P` at a recognized BSP spawn; WASD, mouse look, jump, brush collision, fixed-step timing, ground acceleration/friction, multi-plane sliding, step-up/down, slopes, and respawn are connected. `V` provides diagnostic noclip. This is not a complete game runtime. Spawn selection, displacement and dynamic collision, runtime entities, streaming, and richer lighting/material behavior remain open.
5. **Assets and runtime — in progress at the data layer.** Static MDL/VVD/VTX geometry and skins load, and static-prop instances are transformed, batched, and rendered through the production map-preview pipeline into the realtime Vulkan scene; skeletal rendering, animation, complete materials, and game-specific audio/input/physics/scripts/networking remain future work.
6. **Compatibility testing — foundational tests implemented.** Debug and Release builds run synthetic unit fixtures; broader tests against legally obtained user game content and reproducible map captures remain needed.

The goal is incremental, testable compatibility rather than a claim of immediate or complete Source compatibility.

## Compatibility and legal scope

LibreSource is unaffiliated with Valve. "Source" and "Half-Life" are used only to describe intended compatibility. This repository contains no Valve source code, proprietary SDK code, game assets, or copyrighted game data. Users must supply game files they are entitled to use. The project will use original code and independently researched/documented formats; compatibility does not imply endorsement or authorization by Valve.

See `LICENSE` for the project license.
