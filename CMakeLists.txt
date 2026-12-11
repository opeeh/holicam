cmake_minimum_required(VERSION 3.26)
project(Holicam VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Version shown in the OBS log and in the installer.
set(HOLICCAM_VERSION "0.2.0-beta.3" CACHE STRING "Holicam version")

# libobs from an OBS Studio 33 source tree that already has libobs built
# (build_x64): pass -DOBS_SOURCE_DIR=<path to obs-studio>.
set(OBS_SOURCE_DIR "" CACHE PATH "OBS Studio 33 source tree with libobs built in build_x64")
if(NOT EXISTS "${OBS_SOURCE_DIR}/libobs/obs-module.h")
  message(FATAL_ERROR "Set OBS_SOURCE_DIR to an OBS Studio 33 source tree (see BUILDING in README.md)")
endif()
set(OBS_BUILD_DIR "${OBS_SOURCE_DIR}/build_x64" CACHE PATH "libobs build folder")

add_library(OBS::libobs SHARED IMPORTED)
set_target_properties(OBS::libobs PROPERTIES
  IMPORTED_IMPLIB "${OBS_BUILD_DIR}/libobs/RelWithDebInfo/obs.lib"
  IMPORTED_LOCATION "${OBS_BUILD_DIR}/libobs/RelWithDebInfo/obs.dll"
  INTERFACE_INCLUDE_DIRECTORIES "${OBS_SOURCE_DIR}/libobs;${OBS_BUILD_DIR}/config")

add_library(holiccam MODULE
  src/plugin.cpp
  src/camera.cpp
  src/filter.cpp
  src/worker.cpp src/advisor.cpp src/updates.cpp)
target_link_libraries(holiccam PRIVATE OBS::libobs strmiids ole32 oleaut32 cfgmgr32 winhttp)
target_compile_definitions(holiccam PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
  HOLICCAM_VERSION="${HOLICCAM_VERSION}")
target_compile_options(holiccam PRIVATE /W4 /utf-8 /MP)
target_link_options(holiccam PRIVATE /PDBALTPATH:holiccam.pdb)

# Layout OBS expects in %ProgramData%\obs-studio\plugins\holiccam
set(PKG "${CMAKE_BINARY_DIR}/package/holiccam")
add_custom_command(TARGET holiccam POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "${PKG}/bin/64bit"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:holiccam>" "${PKG}/bin/64bit/"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data" "${PKG}/data")
