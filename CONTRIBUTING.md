# Contributing to libs2

## Build and test

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build
```

Useful configurations:

```sh
# Sanitizers (ASan + UBSan)
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DLIBS2_ENABLE_SANITIZERS=ON

# Warnings as errors
cmake -S . -B build-werror -G Ninja -DLIBS2_WARNINGS_AS_ERRORS=ON

# Shared libraries
cmake -S . -B build-shared -G Ninja -DBUILD_SHARED_LIBS=ON

# Fuzzers (Clang only)
cmake -S . -B build-fuzz -G Ninja -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_C_COMPILER=clang -DLIBS2_BUILD_FUZZERS=ON -DLIBS2_BUILD_VIEWER=OFF
cmake --build build-fuzz --target kv3_fuzz resource_fuzz
./build-fuzz/libs2/tests/kv3_fuzz libs2/tests/fuzz/corpus/kv3 \
  -dict=libs2/tests/fuzz/kv3.dict -max_total_time=30
```

ThreadSanitizer is also supported by configuring with
`-DCMAKE_CXX_FLAGS=-fsanitize=thread -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread`.

## Tests against real game assets

Integration tests read from a local Counter-Strike 2 install and skip when
it is absent. Point them at one with `LIBS2_CS2_DIR` (environment) or rely on
the default Steam path.

**Never commit game assets** (`.vpk`, `*_c` files, extracted textures, maps,
models). Only synthetic fixtures built in test code belong in the repo.

## Code layout

- Public C ABI headers: `libs2/include/libs2/*.h` (plus the optional
  `libs2.hpp` C++ wrappers).
- Modules: `libs2/src/<module>` (core, vpk, kv3, resource, texture, mesh,
  material, deps, cache, map, anim, morph).
- Each module is a CMake target; the umbrella target is `libs2`.
- Tests: `libs2/tests/{unit,integration,fuzz,c_abi}`.

## Rules for format code

- Never guess an undocumented format. Study ValveResourceFormat or existing
  format documentation, and mark anything unverified as `S2_ERR_UNSUPPORTED`.
- Every parser must be bounds-checked and must reject malformed input with an
  error, not crash. Add a unit test for each new parser and keep fuzz targets
  building.
- Do not claim support that is not verified against real data; update
  `docs/formats.md` when support or limitations change.
- Keep engine dependencies out of the core; adapters live under `adapters/`.
- Internal C++ exceptions (`s2::Error`) must never cross the C ABI.

## Style

Follow the existing style: 4-space indentation, braces on their own line,
`snake_case` for functions and variables, `PascalCase` for types,
`kConstant` for constants. `.clang-format` is provided.

## Commit messages

Short imperative subject, then a body explaining what and why, including the
tests run. Keep changes scoped; one logical change per commit.
