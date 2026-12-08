cmake_minimum_required(VERSION 3.24)
project(pie-recorder VERSION 0.1.0 LANGUAGES C CXX)

if(APPLE)
  enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

option(PIE_RECORDER_WITH_LIBOBS "Link against libobs runtime (disable only for dry-run protocol compilation)" ON)

include(FetchContent)

# nlohmann/json (MIT)
set(JSON_BuildTests OFF CACHE INTERNAL "")
set(JSON_Install OFF CACHE INTERNAL "")
FetchContent_Declare(
  nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

# yhirose/cpp-httplib header-only (MIT)
set(HTTPLIB_COMPILE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_INSTALL OFF CACHE BOOL "" FORCE)
set(HTTPLIB_TEST OFF CACHE BOOL "" FORCE)
set(HTTPLIB_REQUIRE_OPENSSL OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZLIB_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_BROTLI_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  httplib
  URL https://github.com/yhirose/cpp-httplib/archive/refs/tags/v0.18.3.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_MakeAvailable(nlohmann_json httplib)

set(PIE_RECORDER_SOURCES
  src/main.cpp
  src/obs_engine.cpp
  src/ipc_server.cpp
)

if(WIN32)
  list(APPEND PIE_RECORDER_SOURCES src/input_hook_win.cpp)
elseif(APPLE)
  list(APPEND PIE_RECORDER_SOURCES src/input_hook_mac.mm)
endif()

add_executable(pie-recorder ${PIE_RECORDER_SOURCES})

target_include_directories(pie-recorder PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(pie-recorder PRIVATE
  nlohmann_json::nlohmann_json
  httplib::httplib
)

target_compile_definitions(pie-recorder PRIVATE
  PIE_RECORDER_VERSION="${PROJECT_VERSION}"
)

if(PIE_RECORDER_WITH_LIBOBS)
  find_package(LibObs REQUIRED)
  target_link_libraries(pie-recorder PRIVATE LibObs::libobs)
  target_compile_definitions(pie-recorder PRIVATE PIE_HAVE_LIBOBS=1)
else()
  target_compile_definitions(pie-recorder PRIVATE PIE_HAVE_LIBOBS=0)
endif()

if(WIN32)
  target_compile_definitions(pie-recorder PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
    UNICODE
    _UNICODE
    _CRT_SECURE_NO_WARNINGS
  )
  if(MSVC)
    target_compile_options(pie-recorder PRIVATE /utf-8 /W4 /wd4100 /wd4244 /wd4267)
  endif()
  target_link_libraries(pie-recorder PRIVATE
    user32
    dwmapi
    shcore
    ws2_32
    psapi
    winmm
    crypt32
  )

  if(PIE_RECORDER_WITH_LIBOBS AND DEFINED LIBOBS_INCLUDE_DIR)
    get_filename_component(LIBOBS_SDK_DIR "${LIBOBS_INCLUDE_DIR}" DIRECTORY)
    if(EXISTS "${LIBOBS_SDK_DIR}/bin")
      add_custom_command(TARGET pie-recorder POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${LIBOBS_SDK_DIR}/bin" "$<TARGET_FILE_DIR:pie-recorder>"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${LIBOBS_SDK_DIR}/data" "$<TARGET_FILE_DIR:pie-recorder>/data"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${LIBOBS_SDK_DIR}/obs-plugins" "$<TARGET_FILE_DIR:pie-recorder>/obs-plugins"
        COMMENT "Staging minimal headless libobs runtime beside pie-recorder.exe"
      )
    endif()
  endif()
elseif(APPLE)
  find_library(COCOA_FRAMEWORK Cocoa REQUIRED)
  find_library(COREFOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
  find_library(COREGRAPHICS_FRAMEWORK CoreGraphics REQUIRED)
  find_library(APPLICATION_SERVICES_FRAMEWORK ApplicationServices REQUIRED)
  target_link_libraries(pie-recorder PRIVATE
    "${COCOA_FRAMEWORK}"
    "${COREFOUNDATION_FRAMEWORK}"
    "${COREGRAPHICS_FRAMEWORK}"
    "${APPLICATION_SERVICES_FRAMEWORK}"
  )
  set_target_properties(pie-recorder PROPERTIES
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Info.plist.in"
    MACOSX_BUNDLE_GUI_IDENTIFIER "dev.pie-aicut.recorder"
    MACOSX_BUNDLE_BUNDLE_NAME "PieRecorder"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    BUILD_WITH_INSTALL_RPATH TRUE
    INSTALL_RPATH "@executable_path/../Frameworks"
  )
endif()

install(TARGETS pie-recorder
  RUNTIME DESTINATION bin
  BUNDLE DESTINATION .
)
