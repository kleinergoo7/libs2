function(libs2_set_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
        if(LIBS2_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
            -Wnon-virtual-dtor
            -Wold-style-cast
        )
        if(LIBS2_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

# Declares a library module with a consistent name, include paths and warnings.
# The library type follows BUILD_SHARED_LIBS.
function(libs2_add_module name)
    add_library(${name} ${ARGN})
    target_include_directories(${name}
        PUBLIC
            "$<BUILD_INTERFACE:${LIBS2_INCLUDE_DIR}>"
            "$<INSTALL_INTERFACE:include>"
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/.."
    )
    if(BUILD_SHARED_LIBS)
        # The C ABI is the contract: C entry points carry S2_API and
        # everything else in C is hidden. C++ internals stay visible because
        # modules share them (error handling types) across DSOs.
        set_target_properties(${name} PROPERTIES
            C_VISIBILITY_PRESET hidden
        )
        target_compile_definitions(${name}
            PRIVATE LIBS2_EXPORTS
            INTERFACE LIBS2_SHARED
        )
    endif()
    libs2_set_warnings(${name})
    add_library(libs2::${name} ALIAS ${name})
endfunction()
