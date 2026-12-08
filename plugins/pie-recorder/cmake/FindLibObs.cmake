# FindLibObs.cmake
# Locates a prebuilt or source-built libobs SDK directory pointed to by LIBOBS_ROOT.
#
# Expected layout under ${LIBOBS_ROOT}:
#   include/obs.h
#   lib/obs.lib (Windows) or Frameworks/libobs.framework / lib/libobs.dylib (macOS)
#   bin/obs.dll (Windows runtime DLLs + obs-plugins/64bit)

set(LIBOBS_ROOT "" CACHE PATH "Root directory of extracted/built libobs SDK")

find_path(LIBOBS_INCLUDE_DIR
  NAMES obs.h
  HINTS
    "${LIBOBS_ROOT}/include"
    "${LIBOBS_ROOT}/include/obs"
    "${LIBOBS_ROOT}/Frameworks/libobs.framework/Headers"
    "$ENV{LIBOBS_ROOT}/include"
  NO_DEFAULT_PATH
)

if(NOT LIBOBS_INCLUDE_DIR)
  find_path(LIBOBS_INCLUDE_DIR NAMES obs.h)
endif()

if(WIN32)
  find_library(LIBOBS_LIBRARY
    NAMES obs libobs
    HINTS
      "${LIBOBS_ROOT}/lib"
      "${LIBOBS_ROOT}/bin/64bit"
      "$ENV{LIBOBS_ROOT}/lib"
    NO_DEFAULT_PATH
  )
elseif(APPLE)
  find_library(LIBOBS_LIBRARY
    NAMES libobs obs
    HINTS
      "${LIBOBS_ROOT}/Frameworks"
      "${LIBOBS_ROOT}/lib"
      "$ENV{LIBOBS_ROOT}/Frameworks"
    NO_DEFAULT_PATH
  )
else()
  find_library(LIBOBS_LIBRARY
    NAMES obs
    HINTS
      "${LIBOBS_ROOT}/lib"
      "/usr/lib"
      "/usr/local/lib"
  )
endif()

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(LibObs
  REQUIRED_VARS LIBOBS_INCLUDE_DIR LIBOBS_LIBRARY
)

if(LibObs_FOUND AND NOT TARGET LibObs::libobs)
  add_library(LibObs::libobs UNKNOWN IMPORTED)
  set_target_properties(LibObs::libobs PROPERTIES
    IMPORTED_LOCATION "${LIBOBS_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${LIBOBS_INCLUDE_DIR}"
  )
endif()
