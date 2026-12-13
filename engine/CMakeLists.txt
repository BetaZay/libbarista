# The parent enables this component only on Linux with BARISTA_SOURCE_DIR set.
get_filename_component(upstream "${BARISTA_SOURCE_DIR}" ABSOLUTE BASE_DIR "${PROJECT_SOURCE_DIR}")
set(api_dir "${upstream}/core/api")
set(public_headers app_hook.h gamepad_motion.h nfc_reader.h nfc.h)
set(private_headers app_hook_wire.h app_hook_nfc.h keyboard_text.h)
set(implementation app_hook.cpp app_hook_pixels.cpp)
foreach(file IN LISTS public_headers private_headers implementation)
    if(NOT EXISTS "${api_dir}/${file}")
        message(FATAL_ERROR "Barista engine requires ${api_dir}/${file}. Check BARISTA_SOURCE_DIR.")
    endif()
endforeach()
if(NOT EXISTS "${upstream}/LICENSE")
    message(FATAL_ERROR "Barista engine requires ${upstream}/LICENSE.")
endif()

# Keep upstream's generic api/ include paths private. The four public headers
# live together, so their sibling includes can be relative in both SDK trees.
set(header_root "${CMAKE_CURRENT_BINARY_DIR}/include")
set(header_dir "${header_root}/barista/engine/api")
file(MAKE_DIRECTORY "${header_dir}")
foreach(header IN LISTS public_headers)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${api_dir}/${header}")
    file(READ "${api_dir}/${header}" contents)
    string(REPLACE "#include \"api/" "#include \"" contents "${contents}")
    file(CONFIGURE OUTPUT "${header_dir}/${header}" CONTENT "${contents}" @ONLY)
    install(FILES "${header_dir}/${header}" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/barista/engine/api")
endforeach()

add_library(barista_engine STATIC engine.cpp "${api_dir}/app_hook.cpp" "${api_dir}/app_hook_pixels.cpp")
add_library(Barista::engine ALIAS barista_engine)
set_target_properties(barista_engine PROPERTIES EXPORT_NAME engine POSITION_INDEPENDENT_CODE ON)
target_compile_features(barista_engine PUBLIC cxx_std_20)
target_link_libraries(barista_engine PUBLIC Threads::Threads)
target_include_directories(barista_engine
    PRIVATE "${upstream}/core"
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>"
           "$<BUILD_INTERFACE:${header_root}>"
           "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")

install(TARGETS barista_engine EXPORT BaristaTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(FILES barista/engine.hpp DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/barista")

# Retain the exact upstream sources separately for rebuilding the archive.
set(source_dest "${CMAKE_INSTALL_DOCDIR}/engine-source")
install(FILES "${upstream}/LICENSE" DESTINATION "${source_dest}")
foreach(file IN LISTS public_headers private_headers implementation)
    install(FILES "${api_dir}/${file}" DESTINATION "${source_dest}/core/api")
endforeach()
