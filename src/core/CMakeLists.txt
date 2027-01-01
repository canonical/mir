set(MIRCORE_ABI 3)

pkg_check_modules(LIBDISPLAY_INFO REQUIRED IMPORTED_TARGET libdisplay-info)

add_library(mircore SHARED
    fatal.cpp
    fd.cpp
    depth_layer.cpp
    geometry/rectangles.cpp
    graphics/display_configuration.cpp
    graphics/gamma_curves.cpp
    input/mousekeys_keymap.cpp
    log.cpp
    logging/dumb_console_logger.cpp
    logging/logger.cpp
    logging/tag.cpp
    output_type_names.cpp
    report_exception.cpp ${PROJECT_SOURCE_DIR}/include/core/mir/report_exception.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/int_wrapper.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/fatal.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/fd.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/geometry/rectangle.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/geometry/point.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/geometry/rectangles.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/geometry/displacement.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/geometry/size.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/geometry/forward.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/geometry/dimensions.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/graphics/display_configuration.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/graphics/gamma_curves.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/graphics/transformation.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/log.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/logging/dumb_console_logger.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/logging/logger.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/logging/tag.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/output_type_names.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/depth_layer.h
    ${PROJECT_SOURCE_DIR}/include/core/mir_toolkit/common.h
    ${PROJECT_SOURCE_DIR}/include/core/mir_toolkit/mir_version_number.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/synchronised.h
    ${PROJECT_SOURCE_DIR}/include/core/mir/input/mousekeys_keymap.h
    ${PROJECT_SOURCE_DIR}/src/include/core/mir/detail/format_va.h
)

target_include_directories(mircore
  PUBLIC
    ${PROJECT_SOURCE_DIR}/include/core
  PRIVATE
    ${PROJECT_SOURCE_DIR}/src/include/core
)

target_link_libraries(mircore
    PRIVATE
        PkgConfig::LIBDISPLAY_INFO
)

set(symbol_map ${CMAKE_CURRENT_SOURCE_DIR}/symbols.map)

set_target_properties(mircore
    PROPERTIES
    SOVERSION ${MIRCORE_ABI}
    LINK_FLAGS "-Wl,--exclude-libs=ALL -Wl,--version-script,${symbol_map}"
    LINK_DEPENDS ${symbol_map}
)

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/mircore.pc.in
    ${CMAKE_CURRENT_BINARY_DIR}/mircore.pc
    @ONLY
)

install(TARGETS mircore LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})

install(
    DIRECTORY ${CMAKE_SOURCE_DIR}/include/core/mir ${CMAKE_SOURCE_DIR}/include/core/mir_toolkit
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/mircore"
)

install(
    FILES ${CMAKE_CURRENT_BINARY_DIR}/mircore.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)
