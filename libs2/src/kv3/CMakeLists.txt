libs2_add_module(s2_kv3
    kv3_text.cpp
    kv3_binary.cpp
    kv3_capi.cpp
)
target_include_directories(s2_kv3 SYSTEM PRIVATE "${LIBS2_THIRD_PARTY_DIR}")
target_link_libraries(s2_kv3
    PUBLIC s2_core
    PRIVATE s2_lz4 zstd
)
