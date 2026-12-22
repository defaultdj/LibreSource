# LibreSource

LibreSource is an independent, open-source engine for exploring Source maps. Point it at your Half-Life 2 installation, pick a map, and walk through it or fly above the rooftops. The long-term goal is to run the full game.

![Station square in City 17, rendered by LibreSource](docs/station-square.jpg)

*Half-Life 2 · Station square (`d1_trainstation_02`) · Vulkan viewer*

## Open your first map

You need **CMake 3.20 or newer**, a **C++20 compiler**, and your own copy of Half-Life 2. For the interactive viewer, install the **SDL3 development package**, **Vulkan headers and loader**, and **`glslc`**. You also need a Vulkan-capable GPU and driver.

Run the launcher script from the repository directory.

```sh
./run.sh
```

On Windows, run `run.bat`. The script builds LibreSource and opens the graphical launcher. It tries your last valid game folder first, then looks for Half-Life 2 in standard Steam libraries. If it can't find the game, select the installation folder or the `hl2` folder that contains `gameinfo.txt`.

Type part of a map name to filter the list. Select a map and press Enter to load it. Try `d1_trainstation_02` for the square pictured above or `d1_town_02` for Ravenholm.

| To… | Use |
| --- | --- |
| Orbit and zoom | Drag the mouse and scroll the wheel |
| Enter first-person mode at a map spawn or return to orbit | **P** |
| Move, look around, and jump | **WASD**, mouse or arrow keys, **Space** |
| Toggle free flight (noclip), including on maps without a spawn | **V** |
| Rise, descend, or move faster in noclip | **Space**, **Left Ctrl**, **Shift** |
| Show or hide entity geometry for comparison | **F5** |
| Reset the camera or respawn | **R** |
| Close the map preview | **Esc** |

For the keyboard-driven terminal launcher, pass your game folder to the script, for example `./run.sh "/path/to/Half-Life 2/hl2"`. See the [usage reference](docs/usage.md) for terminal controls, viewer settings, and CLI commands.

## What works today

- **Map exploration.** The Vulkan viewer draws BSP world geometry, displacements, supported static props, and brush entities such as doors and water tanks. First-person and noclip views show 2D skies where supported. The viewer also renders basic translucent water.
- **Lighting and textures.** Both Vulkan renderers use baked LDR lightmaps for eligible world faces, ambient probes for static props, and the supplied mip levels of supported diffuse textures. Anisotropic filtering defaults to 8× on supported devices.
- **Asset inspection.** Read loose files, VPK v1/v2 archives, and BSP pakfiles. Inspect entities, visibility, materials, textures, and static-prop models from the command line.
- **Image and mesh exports.** Render a map to PPM without opening a viewer, or export it as a Wavefront OBJ/MTL scene with supported props and textures.

**Player mode is a movement prototype.** You can walk on solid world surfaces and climb stairs. Doors appear in their starting positions and you can still walk through them. Collision with props and displacement terrain, skeletal animation, full game logic, scripting, and networking are still ahead. See the [format and rendering notes](docs/usage.md#formats-and-rendering) for more detail on supported assets.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

CMake enables features as it finds their dependencies. SDL3 enables the graphical launcher. Vulkan enables `vulkan-info`, and Vulkan with `glslc` enables offscreen rendering. The interactive viewer needs all three. The terminal launcher and data tools build without SDL3 or Vulkan, and menu audio uses the bundled miniaudio library. Optional liblzma and zlib support compressed BSP lumps and deflated BSP pakfile entries, respectively.

## Project scope and license

LibreSource is independently developed and unaffiliated with Valve. Source and Half-Life describe the project's compatibility targets. The screenshot was rendered from a local copy of Half-Life 2. Game content belongs to its respective owners. LibreSource ships without Valve code or playable game data.

LibreSource is released under the [MIT License](LICENSE).
