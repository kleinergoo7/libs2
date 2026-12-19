libs2_add_module(s2_material
    material.cpp
)
target_link_libraries(s2_material PUBLIC s2_core s2_resource s2_kv3)
