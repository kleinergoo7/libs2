libs2_add_module(s2_mesh
    model.cpp
)
target_link_libraries(s2_mesh
    PUBLIC s2_core s2_resource
    PRIVATE s2_meshopt ${S2_ZSTD_LIBRARY}
)
