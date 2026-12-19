libs2_add_module(s2_deps
    asset_source.cpp
)
target_link_libraries(s2_deps PUBLIC s2_core s2_vpk s2_cache)
