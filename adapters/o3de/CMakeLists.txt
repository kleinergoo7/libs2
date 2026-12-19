# libs2 O3DE adapter (standalone build against engine headers).
#
# When this directory is used as an O3DE gem inside an engine project,
# the engine build system provides the AzCore targets instead; see
# README.md. In a plain libs2 build this target compiles the converter
# against the engine headers found under O3DE_DIR.

if(NOT O3DE_DIR)
    message(FATAL_ERROR
        "LIBS2_BUILD_O3DE_ADAPTER is ON but O3DE_DIR is not set. "
        "Point it at an O3DE engine tree (the directory containing engine.json).")
endif()
if(NOT EXISTS "${O3DE_DIR}/engine.json")
    message(FATAL_ERROR "O3DE_DIR='${O3DE_DIR}' does not look like an O3DE engine tree (no engine.json)")
endif()

# The converter only is built standalone; Libs2Module.cpp requires the
# full engine CMake environment (rapidjson etc.) and is compiled when
# this gem is enabled inside an engine project. See README.md.
add_library(libs2_o3de_adapter STATIC
    Code/Source/MeshConverter.cpp
)
target_include_directories(libs2_o3de_adapter
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/Code/Include"
        "${LIBS2_INCLUDE_DIR}"
        "${O3DE_DIR}/Code/Framework/AzCore"
        "${O3DE_DIR}/Code/Framework/AzCore/Platform/Linux"
        "${O3DE_DIR}/Code/Framework/AzCore/Platform/Linux/64bit"
        "${O3DE_DIR}/Code/Framework/AzMath"
)
target_link_libraries(libs2_o3de_adapter PUBLIC libs2)
libs2_set_warnings(libs2_o3de_adapter)
add_library(libs2::o3de_adapter ALIAS libs2_o3de_adapter)
