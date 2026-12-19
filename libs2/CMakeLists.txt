add_subdirectory(third_party)

add_subdirectory(src/core)
add_subdirectory(src/kv3)
add_subdirectory(src/vpk)
add_subdirectory(src/resource)
add_subdirectory(src/texture)
add_subdirectory(src/mesh)
add_subdirectory(src/material)
add_subdirectory(src/deps)
add_subdirectory(src/cache)
add_subdirectory(src/anim)
add_subdirectory(src/map)
add_subdirectory(src/morph)

add_library(libs2 INTERFACE)
target_link_libraries(libs2 INTERFACE
    s2_core
    s2_kv3
    s2_vpk
    s2_resource
    s2_texture
    s2_mesh
    s2_material
    s2_deps
    s2_cache
    s2_anim
    s2_map
    s2_morph
)
add_library(libs2::libs2 ALIAS libs2)

if(LIBS2_BUILD_TESTS)
    add_subdirectory(tests)
endif()
