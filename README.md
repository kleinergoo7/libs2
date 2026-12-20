# libs2

An independent, reusable **Source 2 asset-loading library**. It reads original
Source 2 files directly — VPK archives and loose resources — parses compiled
resources and KV3, resolves dependencies, and decodes meshes, textures and
materials **in memory**, with no offline extraction or converted intermediates.

The core is engine-independent (no O3DE/Unreal/Godot/renderer dependencies),
written in C++20 with a stable C ABI and optional C++ wrappers
(`libs2/include/libs2/libs2.hpp`: move-only RAII handles, `s2::Exception`
errors, `Kv3Value` navigation, async reads through `std::function`).

> Status: the first vertical slice is complete — a real CS2 model and texture
> are loaded from `pak01_dir.vpk` and displayed in the standalone viewer
> without exporting any intermediate assets. See `docs/formats.md` for exactly
> what is and is not supported yet.

## Layout

```
libs2/include/libs2/   public C ABI headers (s2_core, s2_vpk, s2_kv3,
                       s2_resource, s2_texture, s2_model, s2_material,
                       s2_asset_source, s2_cache, s2_map, s2_anim,
                       s2_morph) plus the optional libs2.hpp wrappers
libs2/src/             modules: core, vpk, kv3, resource, texture, mesh,
                       material, deps, cache
libs2/tests/           unit tests, real-CS2 integration tests, fuzz targets
libs2/third_party/     LZ4, bcdec, meshoptimizer decoders, doctest,
                       stb_image_write (see NOTICE)
tools/s2viewer/        standalone X11/OpenGL viewer
tools/s2dump/          command-line resource inspector
adapters/o3de/         engine adapters (planned, milestone 7)
docs/                  formats and limitations
research/              format notes
```

## Building

Requirements: CMake ≥ 3.20, a C++20 compiler, the system **zstd** library,
and (viewer only) X11 and OpenGL.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build
```

Options: `LIBS2_BUILD_TESTS`, `LIBS2_BUILD_TOOLS`, `LIBS2_BUILD_VIEWER`,
`LIBS2_ENABLE_SANITIZERS` (ASan+UBSan), `LIBS2_BUILD_FUZZERS` (Clang
libFuzzer targets), `LIBS2_WARNINGS_AS_ERRORS`.

Integration tests use a real CS2 install when present. They are skipped
otherwise. Override the location with `LIBS2_CS2_DIR` (defaults to the
SteamLibrary install on this machine). **No proprietary game assets are ever
committed to this repository.**

## Viewer

```sh
./build/tools/s2viewer            # AK-47 from the default CS2 install
./build/tools/s2viewer --screenshot /tmp/ak47.png
./build/tools/s2viewer --vpk path/to/pak01_dir.vpk models/example.vmdl
./build/tools/s2viewer --map de_dust2 --width 1600 --height 900
./build/tools/s2viewer --wireframe
```

Drag to orbit, mouse wheel to zoom, `Esc`/`q` to quit. `--width`/`--height`
size the window (and the screenshot), and `--hud` forces the HUD into
screenshots. Screenshot mode renders one frame and exits (it still needs an X
display) — used for validation.

Runtime keys: `h` toggles the help overlay, `f` switches between orbit and fly
cameras, `space` plays/pauses animation, `n`/`p` cycle clips, `[`/`]` change
speed, `,`/`.` step one frame, `w` wireframe, `t` textures, `m` normal maps,
`d` grid, `b` skeleton, `e` entity markers, `l`/`L` step LODs and `g` cycles
mesh groups. Left-clicking picks the nearest mesh and highlights its bounds.

Map views draw solid geometry only: effect materials (smoke, lightshafts) are
skipped, and CS2's layered world materials are shown from their base color
texture because the vertex blend values the blend needs are not exposed by the
mesh API yet. Baked lightmaps are not applied either.

## Inspector

```sh
./build/tools/s2dump path/to/pak01_dir.vpk weapons/models/ak47/weapon_rif_ak47.vmdl_c --block MDAT
```

## Design rules

- The C ABI is the contract: opaque handles, explicit enums, versioned
  structs, error codes plus thread-local detail, allocator hooks for
  caller-owned buffers. Exceptions never cross the ABI.
- All parsers are bounds-checked and reject malformed input with a parse
  error instead of crashing; fuzz targets cover KV3 and resources.
- Format knowledge is ported from ValveResourceFormat (MIT, see `NOTICE`)
  rather than reinvented; anything not understood is reported as
  `S2_ERR_UNSUPPORTED`, never guessed.
- Loaded resources are immutable and shared; reads are thread-safe
  (`pread`-based archive access, refcounted resources).

## License

MIT. See `LICENSE` and `NOTICE`.
