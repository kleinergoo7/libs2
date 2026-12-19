libs2_add_module(s2_vpk
    vpk.cpp
    vpk_capi.cpp
)
target_link_libraries(s2_vpk PUBLIC s2_core)
