cmake_minimum_required(VERSION 3.21)
project(visk LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Multimedia is loaded by Main.qml's player; only the tests link it, to watch its frames.
find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 DBus Widgets Test Multimedia)
find_package(LayerShellQt REQUIRED)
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
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus Qt6::Widgets
  PRIVATE PkgConfig::LIBYAML PkgConfig::SOUP)
target_compile_options(visk_core PUBLIC -Wall -Wextra)

add_executable(visk src/main.cpp src/resources.qrc)
target_link_libraries(visk PRIVATE visk_core LayerShellQt::Interface)

option(VISK_ENABLE_TELEGRAM "Build the Telegram helper" ON)
if(VISK_ENABLE_TELEGRAM)
  find_program(GO_EXECUTABLE go REQUIRED)
  file(GLOB visk_telegram_sources CONFIGURE_DEPENDS telegram/*.go)
  set(visk_telegram_helper "${CMAKE_CURRENT_BINARY_DIR}/visk-telegram")
  add_custom_command(
    OUTPUT "${visk_telegram_helper}"
    COMMAND "${CMAKE_COMMAND}" -E env CGO_ENABLED=0
      "${GO_EXECUTABLE}" build -mod=readonly -trimpath "-ldflags=-s -w" -o "${visk_telegram_helper}" .
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/telegram"
    DEPENDS ${visk_telegram_sources} telegram/go.mod telegram/go.sum
    VERBATIM)
  add_custom_target(visk_telegram ALL DEPENDS "${visk_telegram_helper}")
  add_dependencies(visk visk_telegram)
endif()

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(visk_tests tests/visk_tests.cpp src/resources.qrc)
target_link_libraries(visk_tests PRIVATE visk_core Qt6::Test Qt6::Multimedia)
add_test(NAME visk_tests COMMAND visk_tests)
set_tests_properties(visk_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
add_executable(connectionsettings_tests tests/connectionsettings_tests.cpp)
target_link_libraries(connectionsettings_tests PRIVATE visk_core Qt6::Test)
add_test(NAME connectionsettings_tests COMMAND connectionsettings_tests)
if(VISK_ENABLE_TELEGRAM)
  add_test(NAME telegram_bridge_tests COMMAND "${CMAKE_COMMAND}" -E env CGO_ENABLED=0
    "${GO_EXECUTABLE}" test -mod=readonly -trimpath ./...)
  set_tests_properties(telegram_bridge_tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/telegram")
endif()

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS visk RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(VISK_ENABLE_TELEGRAM)
  install(PROGRAMS "${visk_telegram_helper}" DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
install(FILES share/visk.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/visk.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/visk)
