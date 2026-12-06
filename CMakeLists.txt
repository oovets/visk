cmake_minimum_required(VERSION 3.21)
project(visk VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Multimedia is loaded by Main.qml's player; only the tests link it, to watch its frames.
find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 Widgets Test Multimedia)
if(APPLE)
  find_library(VISK_SECURITY_FRAMEWORK Security REQUIRED)
else()
  find_package(Qt6 REQUIRED COMPONENTS DBus)
  find_package(LayerShellQt REQUIRED)
endif()
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBYAML REQUIRED IMPORTED_TARGET yaml-0.1)
pkg_check_modules(SOUP REQUIRED IMPORTED_TARGET libsoup-3.0>=3.8)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB visk_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM visk_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(visk_core STATIC ${visk_sources})
target_include_directories(visk_core PUBLIC src)
target_link_libraries(visk_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Widgets
  PRIVATE PkgConfig::LIBYAML PkgConfig::SOUP)
if(APPLE)
  target_link_libraries(visk_core PRIVATE "${VISK_SECURITY_FRAMEWORK}")
else()
  target_link_libraries(visk_core PRIVATE Qt6::DBus)
endif()
target_compile_options(visk_core PUBLIC -Wall -Wextra)

add_executable(visk src/main.cpp src/resources.qrc)
target_link_libraries(visk PRIVATE visk_core)
if(APPLE)
  set_target_properties(visk PROPERTIES
    OUTPUT_NAME Visk
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_GUI_IDENTIFIER org.oovets.Visk
    MACOSX_BUNDLE_BUNDLE_NAME Visk
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_ICON_FILE visk.icns)
  set_source_files_properties(share/visk.icns LICENSE PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  target_sources(visk PRIVATE share/visk.icns LICENSE)
else()
  target_link_libraries(visk PRIVATE LayerShellQt::Interface)
endif()

option(VISK_ENABLE_TELEGRAM "Build the Telegram helper" ON)
if(VISK_ENABLE_TELEGRAM)
  find_program(GO_EXECUTABLE go REQUIRED)
  if(APPLE)
    # The macOS helper calls Security.framework directly to store sessions.
    set(visk_telegram_go_env CGO_ENABLED=1)
  else()
    set(visk_telegram_go_env CGO_ENABLED=0)
  endif()
  file(GLOB visk_telegram_sources CONFIGURE_DEPENDS telegram/*.go)
  set(visk_telegram_helper "${CMAKE_CURRENT_BINARY_DIR}/visk-telegram")
  add_custom_command(
    OUTPUT "${visk_telegram_helper}"
    COMMAND "${CMAKE_COMMAND}" -E env "${visk_telegram_go_env}"
      "${GO_EXECUTABLE}" build -mod=readonly -trimpath "-ldflags=-s -w" -o "${visk_telegram_helper}" .
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/telegram"
    DEPENDS ${visk_telegram_sources} telegram/go.mod telegram/go.sum
    VERBATIM)
  add_custom_target(visk_telegram ALL DEPENDS "${visk_telegram_helper}")
  add_dependencies(visk visk_telegram)
  if(APPLE)
    set_source_files_properties("${visk_telegram_helper}" PROPERTIES MACOSX_PACKAGE_LOCATION MacOS)
    target_sources(visk PRIVATE "${visk_telegram_helper}")
  endif()
elseif(APPLE)
  # CMake keeps copied bundle contents when reconfiguring an existing build.
  add_custom_target(visk_remove_telegram
    COMMAND "${CMAKE_COMMAND}" -E rm -f "$<TARGET_BUNDLE_CONTENT_DIR:visk>/MacOS/visk-telegram"
    VERBATIM)
  add_dependencies(visk visk_remove_telegram)
endif()

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(visk_tests tests/visk_tests.cpp src/resources.qrc)
target_link_libraries(visk_tests PRIVATE visk_core Qt6::Test Qt6::Multimedia)
add_test(NAME visk_tests COMMAND visk_tests)
if(APPLE)
  # AVFoundation dispatches playback callbacks through the native run loop.
  set_tests_properties(visk_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=cocoa)
else()
  set_tests_properties(visk_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
endif()
add_executable(connectionsettings_tests tests/connectionsettings_tests.cpp)
target_link_libraries(connectionsettings_tests PRIVATE visk_core Qt6::Test)
add_test(NAME connectionsettings_tests COMMAND connectionsettings_tests)
if(VISK_ENABLE_TELEGRAM)
  add_test(NAME telegram_bridge_tests COMMAND "${CMAKE_COMMAND}" -E env "${visk_telegram_go_env}"
    "${GO_EXECUTABLE}" test -mod=readonly -trimpath ./...)
  set_tests_properties(telegram_bridge_tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/telegram")
endif()

if(APPLE)
  install(TARGETS visk BUNDLE DESTINATION .)
  if(NOT VISK_ENABLE_TELEGRAM)
    install(CODE [[file(REMOVE "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/Visk.app/Contents/MacOS/visk-telegram")]])
  endif()
else()
  include(GNUInstallDirs)
  install(TARGETS visk RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  if(VISK_ENABLE_TELEGRAM)
    install(PROGRAMS "${visk_telegram_helper}" DESTINATION ${CMAKE_INSTALL_BINDIR})
  endif()
  install(FILES share/visk.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES share/visk.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
  install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/visk)
endif()
