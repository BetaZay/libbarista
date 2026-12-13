cmake_minimum_required(VERSION 3.20)
project(BaristaExamples LANGUAGES C CXX)

if(NOT TARGET Barista::barista)
    find_package(Barista CONFIG REQUIRED)
endif()
add_executable(barista-input input.c)
target_compile_features(barista-input PRIVATE c_std_99)
target_link_libraries(barista-input PRIVATE Barista::barista)
add_executable(barista-video video.cpp)
target_compile_features(barista-video PRIVATE cxx_std_17)
target_link_libraries(barista-video PRIVATE Barista::barista)
add_executable(barista-nfc nfc.cpp)
target_compile_features(barista-nfc PRIVATE cxx_std_17)
target_link_libraries(barista-nfc PRIVATE Barista::barista)
if(TARGET Barista::engine)
    add_executable(barista-loopback engine.cpp)
    target_link_libraries(barista-loopback PRIVATE Barista::engine Barista::barista)
endif()
get_target_property(barista_type Barista::barista TYPE)
if(WIN32 AND barista_type STREQUAL "SHARED_LIBRARY")
    # All examples share one output directory. Copy the DLL once even when
    # several projects finish linking simultaneously under MSBuild.
    add_custom_target(barista-example-runtime
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:barista-input>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:Barista::barista>" "$<TARGET_FILE_DIR:barista-input>"
        VERBATIM)
    foreach(example barista-input barista-video barista-nfc)
        add_dependencies(${example} barista-example-runtime)
    endforeach()
endif()
