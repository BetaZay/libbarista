cmake_minimum_required(VERSION 3.20)
project(libbarista VERSION 0.1.0 DESCRIPTION "Barista GamePad client SDK" LANGUAGES C CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
find_package(Threads REQUIRED)
option(BUILD_SHARED_LIBS "Build a shared library" ON)
option(BARISTA_BUILD_EXAMPLES "Build consumer examples" ON)
set(BARISTA_SOURCE_DIR "" CACHE PATH "Optional Barista checkout for Linux server compatibility test")

set(core src/client.cpp src/pixels.cpp)
if(WIN32)
    set(platform src/windows.cpp src/windows_discovery.cpp)
    set(platform_libs ws2_32 bcrypt advapi32 windowsapp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(platform src/linux.cpp)
else()
    message(FATAL_ERROR "libbarista supports Linux and Windows")
endif()

function(barista_target target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_include_directories(${target} PRIVATE src include)
    target_link_libraries(${target} PRIVATE Threads::Threads)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

add_library(barista ${core} ${platform})
add_library(Barista::barista ALIAS barista)
barista_target(barista)
target_include_directories(barista PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_link_libraries(barista PRIVATE ${platform_libs})
set_target_properties(barista PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION 1
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if(BUILD_SHARED_LIBS)
    target_compile_definitions(barista PRIVATE BARISTA_BUILD)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(exports "${CMAKE_CURRENT_SOURCE_DIR}/cmake/exports.map")
        target_link_options(barista PRIVATE "LINKER:--version-script=${exports}")
        set_property(TARGET barista APPEND PROPERTY LINK_DEPENDS "${exports}")
    endif()
else()
    target_compile_definitions(barista PUBLIC BARISTA_STATIC)
endif()

if(BARISTA_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

include(CTest)
if(BUILD_TESTING)
    function(barista_test name)
        add_executable(${name} tests/${name}.cpp ${ARGN})
        barista_target(${name})
        target_compile_definitions(${name} PRIVATE BARISTA_STATIC)
        add_test(NAME ${name} COMMAND ${name})
        set_tests_properties(${name} PROPERTIES TIMEOUT 20)
    endfunction()

    barista_test(pixels src/pixels.cpp)
    barista_test(duplex ${core})
    add_executable(c_api tests/c_api.c)
    target_compile_features(c_api PRIVATE c_std_99)
    target_link_libraries(c_api PRIVATE Barista::barista)
    add_test(NAME c_api COMMAND c_api)
    set_tests_properties(c_api PROPERTIES TIMEOUT 10)

    if(WIN32)
        barista_test(windows_transport src/windows.cpp ${core})
        target_link_libraries(windows_transport PRIVATE ws2_32 bcrypt)
    else()
        barista_test(linux_session)
        target_link_libraries(linux_session PRIVATE Barista::barista)
        if(BARISTA_SOURCE_DIR)
            barista_test(barista_server
                "${BARISTA_SOURCE_DIR}/core/api/app_hook.cpp"
                "${BARISTA_SOURCE_DIR}/core/api/app_hook_pixels.cpp")
            target_include_directories(barista_server PRIVATE "${BARISTA_SOURCE_DIR}/core")
            target_link_libraries(barista_server PRIVATE Barista::barista)
        endif()
    endif()
endif()

set(config_dir "${CMAKE_INSTALL_LIBDIR}/cmake/Barista")
install(TARGETS barista EXPORT BaristaTargets
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT BaristaTargets NAMESPACE Barista:: DESTINATION ${config_dir})
configure_package_config_file(cmake/BaristaConfig.cmake.in "${PROJECT_BINARY_DIR}/BaristaConfig.cmake"
    INSTALL_DESTINATION ${config_dir})
write_basic_package_version_file("${PROJECT_BINARY_DIR}/BaristaConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMinorVersion)
install(FILES "${PROJECT_BINARY_DIR}/BaristaConfig.cmake" "${PROJECT_BINARY_DIR}/BaristaConfigVersion.cmake"
    DESTINATION ${config_dir})
install(FILES LICENSE README.md NOTICE.md DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(DIRECTORY examples DESTINATION ${CMAKE_INSTALL_DOCDIR} FILES_MATCHING
    PATTERN "*.c" PATTERN "*.cpp" PATTERN "CMakeLists.txt")

if(WIN32)
    set(CPACK_GENERATOR ZIP)
else()
    set(CPACK_GENERATOR TGZ)
endif()
set(CPACK_PACKAGE_FILE_NAME "libbarista-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
include(CPack)
