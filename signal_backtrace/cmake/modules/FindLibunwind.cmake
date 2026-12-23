# Exports the following variables:
#
#  LIBUNWIND_FOUND
#  LIBUNWIND_INCLUDE_PATH
#  LIBUNWIND_LIBRARY
#
# Creates an imported target LIBUNWIND::libunwind

find_path(LIBUNWIND_INCLUDE_PATH libunwind.h
  HINTS ${LIBUNWIND_DIR} $ENV{LIBUNWIND_DIR}
  PATH_SUFFIXES include
  NO_DEFAULT_PATH
  )
find_path(LIBUNWIND_INCLUDE_PATH libunwind.h)

find_library(LIBUNWIND_LIBRARY unwind
  HINTS ${LIBUNWIND_DIR} $ENV{LIBUNWIND_DIR}
  PATH_SUFFIXES lib64 lib lib/unwind
  NO_DEFAULT_PATH
  )
find_library(LIBUNWIND_LIBRARY unwind)

set(_libunwind_required_vars LIBUNWIND_INCLUDE_PATH)
if (APPLE AND NOT LIBUNWIND_LIBRARY AND LIBUNWIND_INCLUDE_PATH)
  include(CheckSymbolExists)
  set(_libunwind_saved_req_includes "${CMAKE_REQUIRED_INCLUDES}")
  list(APPEND CMAKE_REQUIRED_INCLUDES "${LIBUNWIND_INCLUDE_PATH}")
  check_symbol_exists(unw_getcontext "libunwind.h" LIBUNWIND_IN_SYSTEM_LIBS)
  set(CMAKE_REQUIRED_INCLUDES "${_libunwind_saved_req_includes}")
  list(APPEND _libunwind_required_vars LIBUNWIND_IN_SYSTEM_LIBS)
else ()
  list(APPEND _libunwind_required_vars LIBUNWIND_LIBRARY)
endif ()

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(
  ${CMAKE_FIND_PACKAGE_NAME} DEFAULT_MSG
  ${_libunwind_required_vars})
set(LIBUNWIND_FOUND "${${CMAKE_FIND_PACKAGE_NAME}_FOUND}")

if (NOT TARGET LIBUNWIND::libunwind)
  add_library(LIBUNWIND::libunwind INTERFACE IMPORTED)
  set_property(TARGET LIBUNWIND::libunwind PROPERTY
    INTERFACE_INCLUDE_DIRECTORIES "${LIBUNWIND_INCLUDE_PATH}")
  if (LIBUNWIND_LIBRARY)
    set_property(TARGET LIBUNWIND::libunwind PROPERTY
      INTERFACE_LINK_LIBRARIES "${LIBUNWIND_LIBRARY}")
  endif ()
endif()
