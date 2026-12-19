# Research notes

Own-words notes on the Source 2 structures libs2 reads, as verified against a
real CS2 installation and cross-checked with ValveResourceFormat (MIT).
No game data or third-party source is reproduced here.

## VPK (version 2)

All integers little endian.

```
header:
  u32 magic = 0x55AA1234
  u32 version (1 or 2)
  u32 tree_size
  [v2] u32 file_data_section_size
       u32 archive_md5_section_size
       u32 other_md5_section_size
       u32 signature_section_size
tree (tree_size bytes):
  repeated:
    cstring extension      (empty ends)
    repeated:
      cstring directory    (empty ends; root is " " or "")
      repeated:
        cstring filename   (empty ends; no extension is " ")
        u32 crc32
        u16 preload_bytes
        u16 archive_index  (0x7FFF = data in the directory file)
        u32 entry_offset
        u32 entry_length
        u16 terminator = 0xFFFF
        preload_bytes of data
```

- Chunk archives are named `<base>_%03u.vpk` beside `<base>_dir.vpk`.
- Embedded data starts after the tree at `header_size + tree_size`;
  entry offsets are relative to that.
- CS2's `pak01_dir.vpk` has 145,331 entries across ~548 chunk archives,
  8 MB of tree. Archives are opened lazily.

## Compiled resource

```
u32 file_size            (may be smaller than the actual data: streaming tails)
u16 header_version = 12
u16 file_version
u32 block_offset
u32 block_count
block directory at 8 + block_offset:
  u32 type (4CC, little endian)
  u32 relative_offset    (relative to this field's own position)
  u32 size
```

- Block data may extend past `file_size` (textures: mip tail; sounds:
  streaming audio).
- Known types: `DATA`, `RERL`, `RED2`, `CTRL`, `MDAT`, `MVTX`, `MIDX`,
  `ANIM`, `ASEQ`, `AGRP`, `MRPH`, `PHYS`, `INSG`.
- `RERL` (external refs): `u32 offset, u32 count` then 16-byte entries
  `u64 id, i32 string_offset (relative to that field), i32 padding`, strings
  inline after each entry.

## KV3

- Text starts with `<!-- kv3 encoding:text:version{GUID} format:generic:version{GUID} -->`,
  then one root value. Grammar: `{ key = value }`, `[v, v,]`, quoted
  strings, flags (`resource:`, `subclass|`, …), `true/false/null/nan/inf`,
  `#[de ad be ef]` blobs, `"""multiline"""`, `//` and `/* */` comments.
- Binary: `u32 magic` = `"KV3\x05"` (0x4B563305) for v5, `"KV3\x04"` for v4…
  then 16-byte format GUID, compression method (0 none, 1 LZ4, 2 Zstd,
  4 z3), then header counts. v5 splits the payload into two buffers
  (strings/lane data, then value lanes/types). Array lz4 blob frames use
  16K windows with dictionary history.

## VTex (texture DATA block)

```
u16 version = 1
u16 flags (bit4 cube, bit5 volume, bit6 array)
4 x f32 reflectivity
u16 width, u16 height, u16 depth
u8 format, u8 mip_count
u32 picmip
u32 extra_data_offset, u32 extra_data_count
```

- Mip data starts at the end of the DATA block, stored smallest mip first.
- Extra data type 4 (`COMPRESSED_MIP_SIZE`): `u32 method, u32 mips_offset,
  u32 mip_count` then per-mip compressed sizes.
- Formats seen in CS2 (4,000 sampled): BC7 (20), PNG_RGBA8888 (16),
  BGRA8888 (28), DXT1 (1), ATI1N (27), DXT5 (2), ATI2N (21), PNG_DXT5
  (18), RGBA8888 (4), RGBA16161616F (10), BC6H (19).

## Model

- `CTRL.embedded_meshes[]`: `m_Name`, `m_nMeshIndex`, `m_nDataBlock`
  (MDAT), `m_vertexBuffers[]`, `m_indexBuffers[]`.
- Buffer descriptors: `m_nBlockIndex` (MVTX/MIDX), `m_nElementCount`,
  `m_nElementSizeInBytes`, `m_bMeshoptCompressed`, `m_bCompressedZSTD`,
  `m_inputLayoutFields[]` (`m_pSemanticName`, `m_nSemanticIndex`,
  `m_Format` (DXGI), `m_nOffset`).
- `MDAT.m_sceneObjects[].m_drawCalls[]`: `m_nVertexCount`, `m_nIndexCount`,
  `m_nBaseVertex`, `m_nStartIndex`, `m_indexBuffer.m_hBuffer`,
  `m_vertexBuffers[].m_hBuffer`, `m_material`, `m_nPrimitiveType`
  (`RENDER_PRIM_TRIANGLES` = 5).
- Model DATA tables: `m_refLODGroupMasks`, `m_lodGroupSwitchDistances`,
  `m_refMeshGroupMasks`, `m_nDefaultMeshGroupMask`, `m_meshGroups`,
  `m_refMeshes`, `m_remappingTable(Starts)`, `m_modelSkeleton`
  (`m_boneName`, `m_nParent`, `m_bonePosParent`, `m_boneRotParent`,
  `m_boneScaleParent`).

## Maps (CS2 single-file VPK)

- `world.vwrld` DATA: `m_worldNodes[]` with `m_worldNodePrefix`
  (backslash path) and bounds.
- Each `nN.vwnod` DATA: `m_sceneObjects[]` with `m_renderableModel`
  (merged world model) and `m_vTransform` (3x4).
- `world.vwrld` RERL lists `entities/default_ents.vents` and lightmap
  textures.
- `default_ents.vents` DATA: `m_entityKeyValues[]`, each with
  `keyValues3Data.values` (classname, targetname, origin, angles, …) and
  `m_connections[]` (`m_outputName`, `m_targetName`, `m_inputName`,
  `m_overrideParam`, `m_flDelay`, `m_nTimesToFire`, `m_targetType`).

## Animation

- Embedded legacy data via `CTRL.embedded_animation`:
  `{ anim_data_block, group_data_block, seqgroup_data_block }`.
- ANIM: `m_animArray` (clips: name, fps, flags, `m_pData.m_nFrames`,
  `m_frameblockArray[].m_segmentIndexArray`, `m_eventArray`,
  `m_activityArray`), `m_decoderArray` (by name), `m_segmentArray`
  (`m_nLocalChannel`, `m_container` blob: u16 decoder, u16 cardinality,
  u16 elements, u16 total, i16 element ids, payload).
- AGRP: `m_decodeKey.m_dataChannelArray[]` (channel class/variable,
  element name/index arrays).
- ASEQ: sequence names, `m_localS1SeqDescArray[]` (fetch references,
  pose params, blend keys), bone masks and pose parameter tables.
- AnimGraph2 `vnmclip_c`: per-track quantized translation/scale ranges,
  static flags, constant rotations, smallest-three quaternions, pose
  offsets in ushort units, optional root motion, float curves and sync
  events.
