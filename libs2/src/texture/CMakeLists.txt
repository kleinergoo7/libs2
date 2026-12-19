libs2_add_module(s2_texture
    texture.cpp
)
target_include_directories(s2_texture SYSTEM PRIVATE "${LIBS2_THIRD_PARTY_DIR}")
target_link_libraries(s2_texture
    PUBLIC s2_core s2_resource
    PRIVATE s2_lz4 ${S2_ZSTD_LIBRARY}
)
