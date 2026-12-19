libs2_add_module(s2_mesh
    model.cpp
)
target_include_directories(s2_mesh SYSTEM PRIVATE "${LIBS2_THIRD_PARTY_DIR}/meshoptimizer")
target_link_libraries(s2_mesh
    PUBLIC s2_core s2_resource
    PRIVATE s2_meshopt zstd
)
