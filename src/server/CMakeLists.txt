add_compile_definitions(
  MIR_LOG_COMPONENT_FALLBACK="mirserver"
  MIR_VERSION="${PROJECT_VERSION}"
)

add_compile_definitions(MIR_SERVER_INPUT_PLATFORM_VERSION="${MIR_SERVER_INPUT_PLATFORM_VERSION}")

add_compile_definitions(MIR_SERVER_PLATFORM_PATH="${MIR_SERVER_PLATFORM_PATH}")
add_compile_definitions(MIR_SERVER_GRAPHICS_PLATFORM_VERSION="${MIR_SERVER_GRAPHICS_PLATFORM_VERSION}")

add_subdirectory(compositor/)
add_subdirectory(graphics/)
add_subdirectory(input/)
add_subdirectory(report/)
add_subdirectory(scene/)
add_subdirectory(frontend_wayland/)
add_subdirectory(frontend_xwayland/)
add_subdirectory(shell/)
add_subdirectory(console/)
add_subdirectory(time/)

configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/mirserver.pc.in
  ${CMAKE_CURRENT_BINARY_DIR}/mirserver.pc
  @ONLY
)

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/mirserver-internal.pc.in
    ${CMAKE_CURRENT_BINARY_DIR}/mirserver-internal.pc
    @ONLY
)

configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/version.h.in
  ${PROJECT_SOURCE_DIR}/include/server/mir/version.h
)

add_library(mirserverobjects OBJECT
  run_mir.cpp
  terminate_with_current_exception.cpp
  display_server.cpp
  default_server_configuration.cpp
  glib_main_loop.cpp
  glib_main_loop_sources.cpp
  default_emergency_cleanup.cpp
  server.cpp
  lockable_callback_wrapper.cpp
  basic_callback.cpp
  shm_backing.cpp
  shm_backing.h
  ${PROJECT_SOURCE_DIR}/src/include/server/mir/time/alarm_factory.h
  ${PROJECT_SOURCE_DIR}/src/include/server/mir/time/alarm.h
  ${PROJECT_SOURCE_DIR}/src/include/server/mir/observer_registrar.h
  ${PROJECT_SOURCE_DIR}/src/include/server/mir/observer_multiplexer.h
  ${PROJECT_SOURCE_DIR}/src/include/server/mir/glib_main_loop.h
  ${PROJECT_SOURCE_DIR}/src/include/server/mir/glib_main_loop_sources.h
)

target_include_directories(mirserverobjects
  PUBLIC
    ${PROJECT_SOURCE_DIR}/include/server
  PRIVATE
    ${PROJECT_SOURCE_DIR}/src/include/server
)

target_link_libraries(mirserverobjects
  PUBLIC
    mirplatform
    mircommon
    mircore
    PkgConfig::GLIB
  PRIVATE
    PkgConfig::GIO
)

set(MIR_SERVER_REFERENCES
  mirserverobjects
  mirinput
  mirscene
  mircompositor
  mirgraphics
  mirfrontend-wayland
  mirfrontend-xwayland
  mirshell
  mirshelldecoration
  mirlttng
  mirreport
  mirlogging
  mirnullreport
  mirconsole
  mirservertime
)

add_library(mirserver SHARED)
add_library(mirserver-static STATIC) # Internal-only use: For linking into test binaries

target_link_libraries(mirserver PUBLIC ${MIR_SERVER_REFERENCES})
target_link_libraries(mirserver-static PUBLIC ${MIR_SERVER_REFERENCES})

# The Rust static archives (via mirwayland_rs) are not GCC LTO objects.
target_link_options(mirserver PRIVATE $<$<CXX_COMPILER_ID:GNU>:-fno-lto>)
target_link_options(mirserver-static PRIVATE $<$<CXX_COMPILER_ID:GNU>:-fno-lto>)

if (MIR_USE_APPARMOR)
  target_link_libraries(mirserver PUBLIC PkgConfig::APPARMOR)
  target_link_libraries(mirserver-static PUBLIC PkgConfig::APPARMOR)
endif()

install(TARGETS mirserver
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY
  ${CMAKE_SOURCE_DIR}/include/platform/mir DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/mirplatform"
)
install(DIRECTORY
  ${CMAKE_SOURCE_DIR}/include/server/mir DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/mirserver"
)
install(DIRECTORY
    ${CMAKE_SOURCE_DIR}/src/include/server/mir DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/mirserver-internal"
)

set(MIRSERVER_ABI 71) # Be sure to increment PROJECT_VERSION_MINOR at the same time
set(symbol_map ${CMAKE_CURRENT_SOURCE_DIR}/symbols.map)

set_target_properties(
  mirserver

  PROPERTIES
  SOVERSION ${MIRSERVER_ABI}
  LINK_FLAGS "-Wl,--exclude-libs=ALL -Wl,--version-script,${symbol_map}"
  LINK_DEPENDS ${symbol_map}
)

install(FILES ${CMAKE_CURRENT_BINARY_DIR}/mirserver.pc
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

install(FILES ${CMAKE_CURRENT_BINARY_DIR}/mirserver-internal.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

add_custom_target(
    generate-mirserver-symbols-map
    COMMAND ${PROJECT_SOURCE_DIR}/tools/symbols_map_generator/main.py
        --library-name mir_server
        --version ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
        --symbols-map-path="${CMAKE_CURRENT_SOURCE_DIR}/symbols.map"
        --external-headers-directory="${PROJECT_SOURCE_DIR}/include/server"
        --internal-headers-directory="${PROJECT_SOURCE_DIR}/src/include/server"
        --include-dirs="$<JOIN:$<TARGET_PROPERTY:mirserverobjects,INCLUDE_DIRECTORIES>,:>:$<JOIN:$<TARGET_PROPERTY:PkgConfig::UUID,INTERFACE_INCLUDE_DIRECTORIES>,:>:$<JOIN:$<TARGET_PROPERTY:PkgConfig::GLIB,INTERFACE_INCLUDE_DIRECTORIES>,:>:${PROJECT_SOURCE_DIR}/include/core:${PROJECT_SOURCE_DIR}/include/platform:${PROJECT_SOURCE_DIR}/include/common:${PROJECT_SOURCE_DIR}/include/miral:${PROJECT_SOURCE_DIR}/include/wayland:${PROJECT_SOURCE_DIR}/include/client:${PROJECT_SOURCE_DIR}/src/include/common:${PROJECT_SOURCE_DIR}/src/include/platforms"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")

add_custom_target(
  check-mirserver-symbols-map
  COMMAND ${PROJECT_SOURCE_DIR}/tools/symbols_map_generator/main.py
      --library-name mir_server
      --version ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
      --symbols-map-path="${CMAKE_CURRENT_SOURCE_DIR}/symbols.map"
      --external-headers-directory="${PROJECT_SOURCE_DIR}/include/server"
      --internal-headers-directory="${PROJECT_SOURCE_DIR}/src/include/server"
      --include-dirs "$<JOIN:$<TARGET_PROPERTY:mirserverobjects,INCLUDE_DIRECTORIES>,:>:$<JOIN:$<TARGET_PROPERTY:PkgConfig::UUID,INTERFACE_INCLUDE_DIRECTORIES>,:>:$<JOIN:$<TARGET_PROPERTY:PkgConfig::GLIB,INTERFACE_INCLUDE_DIRECTORIES>,:>:${PROJECT_SOURCE_DIR}/include/core:${PROJECT_SOURCE_DIR}/include/platform:${PROJECT_SOURCE_DIR}/include/common:${PROJECT_SOURCE_DIR}/include/miral:${PROJECT_SOURCE_DIR}/include/wayland:${PROJECT_SOURCE_DIR}/include/client:${PROJECT_SOURCE_DIR}/src/include/common:${PROJECT_SOURCE_DIR}/src/include/platforms"
      --diff
  WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
