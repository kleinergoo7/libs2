# Supported formats and limitations

Everything below is verified against a real Counter-Strike 2 installation
(145,331 entries in `game/csgo/pak01_dir.vpk`). Unsupported inputs fail with
`S2_ERR_UNSUPPORTED` or `S2_ERR_PARSE`; nothing is silently guessed.

## Containers

| Format | Support | Notes |
|---|---|---|
| VPK v1 | read | directory tree, preload bytes |
| VPK v2 | read | split `_dir/_000…_NNN` archives, embedded data (`0x7fff`), lazy archive handles with `pread` |
| Loose files | via asset source paths | same logical-path resolution |

## Compiled resources (`*_c`)

- Header version 12 (current), `fileSize / headerVersion / version /
  blockOffset / blockCount`, 12-byte block entries with self-relative
  offsets, strict bounds validation.
- Blocks exposed by type: `RERL` (external references, parsed),
  `RED2`, `DATA`, `VBIB` (not yet), `MDAT`, `MVTX`, `MIDX`, `ANIM`
  (not yet), `ASEQ`, `AGRP`, `CTRL`, `INSG`, `PHYS`, …
- `DATA` autodetection: KV3 text, binary KV3, or opaque bytes.

## KV3

| Encoding | Support |
|---|---|
| Text (`<!-- kv3 … -->`) | full: header, comments, flags (`resource:` etc.), objects, arrays, typed arrays, binary blobs, multiline strings, int/uint/double keywords |
| Binary v1–v5 | header incl. three buffer layouts (v5), lanes, string tables, typed/byte-length/auxiliary arrays, legacy flag conversion (v<3) |
| Binary compression | none / LZ4 / Zstd (buffer level). **Binary blobs (`countBlocks > 0`) are not supported yet** and report `S2_ERR_UNSUPPORTED`. |

## Textures (VTex)

- Header v1: size, format, mips, extra-data table (`COMPRESSED_MIP_SIZE`).
- Streaming mip tail after the DATA block, smallest mip first.
- Mip compression: none / LZ4 / Zstd.
- Formats decoded to RGBA8: BC7, BC6H (as float→UNORM), DXT1 (BC1),
  DXT5 (BC3), ATI1N (BC4), ATI2N (BC5), RGBA8888, BGRA8888, IA88, I8, A8,
  R8_UNORM, R16, RG1616, RGBA16161616, R16F/RG1616F/RGBA16161616F,
  R32F/RG3232F/RGB323232F/RGBA32323232F, R32_UINT.
- Raw-image formats (JPEG/PNG/WebP carried, e.g. PNG_RGBA8888 used by
  ~26% of sampled CS2 textures) decode through stb_image to RGBA8; the
  image's own dimensions win over the header, and only mip 0 exists.
- Not yet: ETC2/EAC families, cube/array
  *rendering* (data layout is handled; viewer shows slice 0 only in
  practice).

## Models / meshes

- Embedded meshes via `CTRL.embedded_meshes` → `MDAT` scene objects →
  draw calls (`m_vertexBuffers`, `m_indexBuffer`, `m_nBaseVertex`,
  `m_nStartIndex`, `m_nIndexCount`, material path).
- Vertex/index buffers: raw, Zstd, meshopt (vertex/index codecs), and
  Zstd+meshopt, selected per descriptor (`m_bCompressedZSTD`,
  `m_bMeshoptCompressed`). `m_bCompressedZ3` is unsupported.
- Attributes decoded to plain arrays: `POSITION` (R32G32B32_FLOAT,
  R32G32B32A32_FLOAT, R16G16B16A16_FLOAT), `NORMAL` (float, packed
  R32_UINT v2, R8G8B8A8_UNORM v1), `TEXCOORD0` (R32G32_FLOAT, R16G16_FLOAT,
  R16G16_UNORM, R16G16_SNORM, R16G16_SINT, R16G16_UINT, R8G8B8A8_UNORM).
- Indexed (u16/u32) and non-indexed triangle draw calls.
- LOD tables (`m_refLODGroupMasks`, switch distances) with mask, per-level
  counts and metric-based selection (`s2_model_select_lod`); mesh-group
  masks plus the default group mask (`m_nDefaultMeshGroupMask`) are exposed
  per mesh, and the viewer selects LOD 0 in the default groups.
- Referenced external meshes (`m_refMeshes`) are listed with mesh index,
  LOD mask and resource name; decoding those separate `vmesh_c` resources
  is left to caller composition through an asset source.
- Skinning data: `BLENDINDICES`/`BLENDWEIGHT(S)` decoded for the common
  DXGI formats (R8G8B8A8_UINT/UNORM, R16G16_SINT/UNORM,
  R16G16B16A16_SINT/UINT/UNORM, R32G32B32A32_SINT) and remapped into model
  skeleton space via `m_remappingTable*`. The model skeleton
  (`s2_model_bone_at`) carries names, parents and inverse bind poses,
  composed from the DATA `m_modelSkeleton` bind pose (MDAT `m_skeleton`
  as fallback).
- Meshlets (`MSLT` blocks with packed-IVB draw calls) are **not yet
  decoded**. Reconnaissance found no `MSLT` blocks in CS2 (0 of 570
  Dust2 world-node models and 0 of 3,000 sampled `pak01` models), and
  the MDAT meshlet descriptor layout could not be verified against a
  real asset, so implementing it now would be guessing. The block
  codec itself is documented in ValveResourceFormat's
  `MeshletBuffer.cs` (14-bit vertex fields, 6-bit references over a
  64-entry sliding window) for when an asset is available.
- **Not yet:** tools buffers. Rendering uses the bind pose;
  the viewer exercises GPU skinning with a `--pose-bone/--pose-angle`
  test rotation.

## Materials (VMAT)

- `m_shaderName`, and texture parameters (`m_textureParams`: name + path,
  typically `g_tColor`, `g_tNormal`, …).
- Not yet: int/float/vector/string params, dynamic attributes, shader
  feature evaluation.

## Dependencies, caching, async

- Asset sources resolve logical paths (`materials/….vmat`) to compiled
  paths (`….vmat_c`) inside a VPK **or a loose directory tree**
  (`s2_asset_source_open_directory`; `..` and absolute components are
  rejected). Symlinks inside the tree are followed, so treat the directory
  root as a trust boundary.
- Runtime byte cache (`s2_cache`): LRU eviction by total bytes, thread-safe.
  Install it on an asset source with `s2_asset_source_set_cache()`; resolved
  paths are the keys and oversized entries bypass the cache.
- Asynchronous reads (`s2_asset_source_read_async`) run on a shared worker
  pool; completion callbacks own the returned buffer and must not throw
  (a throwing callback is caught by the pool and its buffer released).
- Not yet: full transitive closure API with cycle reporting.

## Animation

- Embedded legacy animation (ANIM + AGRP decode key via CTRL
  `embedded_animation`) is decoded: all twelve `CCompressed*` segment
  codecs (static/full/delta/anim float, vector3, quaternion, bool),
  channel remapping against the model skeleton, frame blocks, and
  sampling with interpolation, looping wrap, clamp, and additive
  composition over the bind pose. `s2_animation_sample` returns bone
  world matrices. Sequence references that do not resolve to a clip in
  the same ANIM block are skipped (their weight is dropped and the
  remaining weights renormalize). Frames are seeded from the decomposed bind pose
  (including bind scale), where ValveResourceFormat seeds scale 1;
  identical for unit-scale skeletons.
- Binary KV3 blobs (LZ4 chained frames, Zstd, uncompressed) are
  supported, which ANIM segments require.
- ASEQ sequences are decoded: names, fetch references resolved to
  clips, pose parameters, bone masks, and blend weights (fixed, 1D
  linear, 2D bilinear, and triangle-grid per ValveResourceFormat's
  AnimationFetch). `s2_animation_sample_sequence` blends referenced
  clip locals and applies the sequence bone mask over the bind pose.
- AnimGraph2 clips (`vnmclip_c` CNmClip) decode via
  `s2_animation_from_ag2_clip`: per-track quantized translation/scale
  ranges, static-track constants, and smallest-three quaternion
  reconstruction (ValveResourceFormat layout). Tracks map to skeleton
  bones by order (as in VRF's ClipAnimation); the caller supplies the
  matching model. Additive AG2 clips compose with delta scales
  authored around zero. Agent models pose correctly with matching
  character clips.
- Morph channel values written by clips are sampled with
  `s2_animation_sample_morph_values` (element names from the AGRP
  decode key, interpolated between frames) and can be fed to the morph
  module's rule evaluation; they are not applied to poses automatically.
- Limitations: user/material channels are skipped;
  float curves are not applied; auto layers and IK
  locks are not evaluated; secondary animations are ignored.

## Morphs (flexes)

- Embedded MRPH morph sets decode through the new `s2_morph` module:
  flex controllers (name/type/min/max), flex rules evaluated with a
  full FlexOps stack interpreter (fetch1/fetch2, arithmetic, NWay,
  Combo, Dominate, TwoWay, RemapValClamped, DME eyelid ops), and
  atlas-decoded per-vertex deltas for both bundles (position-speed
  and normal-wrinkle) with range/offset dequantization and
  snap-to-zero. The atlas texture loads through an asset source.
- Limitations: the first MRPH block wins for multi-mesh morph sets;
  external `vmorf_c` sets are loaded only when no MRPH block is
  embedded and a source is given via `s2_morph_from_model`'s source
  argument for the atlas; viewer morphing is CPU-side via `--flex`.

## Maps

- Compiled worlds (`vwrld`) are opened through an asset source: world
  node bounds, scene-object instances (renderable model + 3x4 transform)
  from each `vwnod`, and entities from the `vents` lump (classname,
  targetname, origin, angles, connection count) resolved via the world
  resource's RERL list. Instance models are parsed with the model module
  and their draw calls are exposed flattened with per-mesh instance
  indices. Verified against de_dust2 (138 instances, 415 entities).
- Not yet: visibility/lightmap data (`vvis`, lightmap query KV3),
  entity connections' contents, instancing beyond scene objects, and
  per-instance LOD/group selection in the map API (the viewer uses LOD 0
  and mip-biased textures in map mode).

## Sound

Not implemented yet.
