# libs2 O3DE adapter

Thin translation layer from libs2 data views (`s2_mesh_view`,
`s2_bone_view`, map instance transforms) to O3DE `AZ::Math` types.
All parsing stays in the libs2 core; engine types appear only here.

## What's here

- `Code/Include/Libs2Adapter/MeshConverter.h` — `ConvertedMesh`
  (positions/normals/UVs as `AZ::Vector3`/`AZ::Vector2`, indices,
  blend indices/weights, bounds), transform and bone conversion.
- `Code/Source/MeshConverter.cpp` — the conversion implementation.
- `Code/Source/Libs2Module.{h,cpp}` — minimal `AZ::Module` for gem
  registration. This file is **not** built by the standalone CMake
  target below: `AZ::Module` pulls in engine CMake-managed
  dependencies (e.g. rapidjson) that only resolve inside a real
  engine build. It compiles as part of the gem in that context.
- `gem.json` — gem registration metadata.

## Standalone build (converter only)

Requires an O3DE engine tree (read-only; its headers are included,
nothing in the engine tree is modified):

```sh
cmake -S . -B build-o3de -G Ninja \
  -DLIBS2_BUILD_O3DE_ADAPTER=ON \
  -DO3DE_DIR=/path/to/o3de-engine \
  -DLIBS2_BUILD_VIEWER=OFF
cmake --build build-o3de
./build-o3de/libs2/tests/libs2_tests -tc="*O3DE adapter*"
```

Verified against O3DE 2.7.0 headers (engine at
`/mnt/shared/hdd/extended-project-space/o3de-2610.0` on the
development machine): the converter and its unit tests build and
pass. The adapter option is OFF by default and never required.

## Using it as a gem in an engine project

1. Copy or symlink this `adapters/o3de` directory into the project's
   `Gems/` folder (or register it as an external subdirectory).
2. Enable the `Libs2Adapter` gem (e.g. `o3de enable-gem -gp <project>
   -gn Libs2Adapter`).
3. In the gem's CMake, link the libs2 targets: when built from the
   libs2 tree with the option above, link `libs2_o3de_adapter`;
   inside a pure engine build, add libs2 as an external subdirectory
   first and link the same target.

## Remaining work for a functional adapter

- Compile `Libs2Module` inside the engine build and register asset
  handlers/components (mesh, map instance) that feed AzFramework
  render components.
- Texture streaming: upload decoded RGBA8 (or BCn) data into O3DE
  image assets; material parameter mapping (`g_tColor` etc.).
- Skinning: bone matrices from `s2_animation_sample` into skinning
  components.

This repository does not modify the engine or any project tree;
integration into a specific project is done by the project owner
following the steps above.
