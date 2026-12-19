libs2_add_module(s2_anim
    animation.cpp
)
target_link_libraries(s2_anim PUBLIC s2_core s2_resource s2_kv3 s2_mesh)
