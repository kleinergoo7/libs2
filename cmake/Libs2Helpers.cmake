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

# Declares a static library module with a consistent name, include paths and warnings.
function(libs2_add_module name)
    add_library(${name} STATIC ${ARGN})
    target_include_directories(${name}
        PUBLIC "${LIBS2_INCLUDE_DIR}"
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/.."
    )
    libs2_set_warnings(${name})
    add_library(libs2::${name} ALIAS ${name})
endfunction()
