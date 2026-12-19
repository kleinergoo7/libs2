add_library(s2_lz4 STATIC lz4.c)
target_include_directories(s2_lz4 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(s2_meshopt STATIC
    meshoptimizer/vertexcodec.cpp
    meshoptimizer/indexcodec.cpp
)
target_include_directories(s2_meshopt PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/meshoptimizer")
