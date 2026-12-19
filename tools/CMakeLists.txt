add_executable(s2dump s2dump/main.cpp)
target_link_libraries(s2dump PRIVATE libs2)
libs2_set_warnings(s2dump)

if(LIBS2_BUILD_VIEWER)
    find_package(X11 REQUIRED)
    find_library(OPENGL_LIBRARY NAMES GL REQUIRED)

    # Camera/ math, split out so it can be unit tested.
    add_library(s2viewer_core STATIC
        s2viewer/camera.cpp
    )
    target_include_directories(s2viewer_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/s2viewer")
    target_link_libraries(s2viewer_core PUBLIC ${X11_LIBRARIES} ${OPENGL_LIBRARY})
    libs2_set_warnings(s2viewer_core)

    add_executable(s2viewer
        s2viewer/main.cpp
        s2viewer/gl_loader.cpp
        s2viewer/ui.cpp
    )
    target_include_directories(s2viewer SYSTEM PRIVATE "${LIBS2_THIRD_PARTY_DIR}")
    target_link_libraries(s2viewer PRIVATE libs2 s2viewer_core ${X11_LIBRARIES} ${OPENGL_LIBRARY})
    libs2_set_warnings(s2viewer)

    if(LIBS2_BUILD_TESTS)
        add_executable(s2viewer_camera_tests s2viewer/tests/test_camera.cpp)
        target_include_directories(s2viewer_camera_tests SYSTEM PRIVATE "${LIBS2_THIRD_PARTY_DIR}")
        target_link_libraries(s2viewer_camera_tests PRIVATE s2viewer_core)
        libs2_set_warnings(s2viewer_camera_tests)
        add_test(NAME s2viewer_camera_tests COMMAND s2viewer_camera_tests)
    endif()
endif()
