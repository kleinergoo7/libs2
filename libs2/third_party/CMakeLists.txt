add_library(s2_lz4 STATIC lz4.c)
set_target_properties(s2_lz4 PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(s2_meshopt STATIC
    meshoptimizer/vertexcodec.cpp
    meshoptimizer/indexcodec.cpp
)
set_target_properties(s2_meshopt PROPERTIES POSITION_INDEPENDENT_CODE ON)
