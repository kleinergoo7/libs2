libs2_add_module(s2_core
    core.cpp
)
target_compile_definitions(s2_core PRIVATE LIBS2_VERSION="${PROJECT_VERSION}")
