libs2_add_module(s2_morph
    morph.cpp
)
target_link_libraries(s2_morph PUBLIC s2_core s2_resource s2_kv3 s2_texture s2_mesh s2_deps)
