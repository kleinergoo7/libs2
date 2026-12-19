libs2_add_module(s2_map
    map.cpp
)
target_link_libraries(s2_map PUBLIC s2_core s2_kv3 s2_resource s2_mesh s2_deps)
