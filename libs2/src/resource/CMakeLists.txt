libs2_add_module(s2_resource
    resource.cpp
    resource_capi.cpp
)
target_link_libraries(s2_resource PUBLIC s2_core s2_kv3)
