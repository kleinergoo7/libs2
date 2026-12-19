add_executable(libs2_tests
    unit/test_main.cpp
    unit/test_animation.cpp
    unit/test_asset_source.cpp
    unit/test_cache.cpp
    unit/test_core.cpp
    unit/test_cpp_wrapper.cpp
    unit/test_kv3.cpp
    unit/test_morph.cpp
    unit/test_map.cpp
    unit/test_model.cpp
    unit/test_resource.cpp
    unit/test_texture.cpp
    unit/test_vpk.cpp
    integration/test_cs2_kv3.cpp
    integration/test_cs2_map.cpp
    integration/test_cs2_material.cpp
    integration/test_cs2_model.cpp
    integration/test_cs2_resource.cpp
    integration/test_cs2_texture.cpp
    integration/test_cs2_vpk.cpp
    test_support/synthetic_vpk.cpp
)

target_include_directories(libs2_tests
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test_support"
)
target_include_directories(libs2_tests SYSTEM PRIVATE "${LIBS2_THIRD_PARTY_DIR}")
target_link_libraries(libs2_tests PRIVATE libs2)
libs2_set_warnings(libs2_tests)

if(LIBS2_BUILD_O3DE_ADAPTER)
    target_sources(libs2_tests PRIVATE unit/test_o3de_adapter.cpp)
    target_link_libraries(libs2_tests PRIVATE libs2_o3de_adapter)
endif()

add_test(NAME libs2_tests COMMAND libs2_tests)

# The C ABI must be usable from plain C11.
add_executable(libs2_c_abi_test c_abi/test_c_abi.c)
target_link_libraries(libs2_c_abi_test PRIVATE libs2)
target_compile_options(libs2_c_abi_test PRIVATE -Wall -Wextra)
add_test(NAME libs2_c_abi_test COMMAND libs2_c_abi_test)

if(LIBS2_BUILD_FUZZERS)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "LIBS2_BUILD_FUZZERS requires Clang (libFuzzer)")
    endif()
    foreach(fuzz_target kv3 resource)
        add_executable(${fuzz_target}_fuzz fuzz/${fuzz_target}_fuzz.cpp)
        target_compile_options(${fuzz_target}_fuzz PRIVATE -fsanitize=fuzzer,address -fno-omit-frame-pointer)
        target_link_options(${fuzz_target}_fuzz PRIVATE -fsanitize=fuzzer,address)
        target_link_libraries(${fuzz_target}_fuzz PRIVATE libs2)
    endforeach()
endif()
