add_library(barista_engine STATIC engine.cpp ../src/pixels.cpp)
add_library(Barista::engine ALIAS barista_engine)
set_target_properties(barista_engine PROPERTIES EXPORT_NAME engine POSITION_INDEPENDENT_CODE ON)
target_compile_features(barista_engine PUBLIC cxx_std_20)
target_link_libraries(barista_engine PUBLIC Threads::Threads)
target_include_directories(barista_engine
    PRIVATE "${PROJECT_SOURCE_DIR}/src"
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>"
           "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
           "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_compile_options(barista_engine PRIVATE -Wall -Wextra -Wpedantic)

if(BARISTA_STANDALONE)
    install(TARGETS barista_engine EXPORT BaristaTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
    install(FILES barista/engine.hpp DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/barista")
endif()
