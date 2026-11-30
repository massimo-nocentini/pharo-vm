# The libffi that the VM links (docs/CairoStack.md), the first of:
#   1. Emscripten: upstream libffi, which has a WebAssembly port, from its
#      pinned archive in the directory of the libraries
#      (cmake/emscripten/deps/libffi.cmake): no system libffi, nor binaries;
#   2. the cairo stack's (feature ffi, always on with a bundle on Linux, macOS
#      and MinGW: cmake/cairoStack.cmake sets PHARO_STACK_LIBFFI_LIBRARY):
#      Linux <prefix>/lib/libffi.so.8 and macOS <prefix>/lib/libffi.8.dylib
#      (install name @rpath/libffi.8.dylib), the one libffi of the process,
#      which the stack's libgobject links too; MinGW the import library of the
#      pinned MSYS2 libffi-8.dll.  The bundle step copies the shared library
#      next to the VM (macOS: Contents/MacOS/Plugins);
#   3. macOS without the stack (BUILD_BUNDLE=OFF): Apple's libffi
#      (/usr/lib/libffi.dylib), through the SDK's libffi.tbd and
#      usr/include/ffi;
#   4. the system's (find_package(FFI)), for builds without the stack
#      (BUILD_BUNDLE=OFF, FreeBSD, OpenBSD, MSVC, Cygwin);
#   5. the pharo-project fork (libffi 3.3 with a CMake build), pinned by commit
#      and SHA256, built here.
if(EMSCRIPTEN)
  target_link_libraries(${VM_LIBRARY_NAME} pharo_libffi)
  return()
endif()

set(PHARO_LIBFFI_FORK OFF)

function(find_system_ffi)
  message(STATUS "Looking for FFI in the system")
  find_package(FFI)
  if(FFI_FOUND)
	target_link_libraries(${VM_LIBRARY_NAME} FFI::lib)
  else()
    message(STATUS "FFI not found.")
  endif()
  set(FFI_FOUND ${FFI_FOUND} PARENT_SCOPE)
endfunction()

function(build_ffi)
	message(STATUS "Building FFI")
	include(cmake/DownloadProject.cmake)

	# The pharo-project fork (libffi 3.3 with a CMake build), pinned by commit
	# and SHA256: the head of its branch v3.3-cmake on 2026-11-19, which the
	# build used to clone by name, unchecked
	download_project(PROJ   libffi
		URL                 https://github.com/pharo-project/libffi/archive/2b832583491b9f468caf04cbfaf54d3d33c0e04a.tar.gz
		URL_HASH            SHA256=d0c60bc6e46a7c8fce689dbddd106b3c1d030ceaeefc16943eda425135234eaf
		DOWNLOAD_NAME       libffi-2b832583491b9f468caf04cbfaf54d3d33c0e04a.tar.gz
        ${UPDATE_DISCONNECTED_IF_AVAILABLE}
	)

	add_subdirectory(${libffi_SOURCE_DIR} ${libffi_BINARY_DIR} EXCLUDE_FROM_ALL)

	if(CYGWIN)
		set_target_properties(objlib PROPERTIES POSITION_INDEPENDENT_CODE OFF)
	endif()

	set_target_properties(ffi_shared PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${LIBRARY_OUTPUT_DIRECTORY}")

	# libffi cmakelists does not correctly export the library includes
	# so we have to make it ourselves...
	include_directories("${libffi_BINARY_DIR}/include")

	add_library(libFFI ALIAS ffi_shared)

  add_custom_target(libffi_copy
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:ffi_shared>" "${LIBRARY_OUTPUT_DIRECTORY}"
		COMMENT "Copying libffi binaries to '${LIBRARY_OUTPUT_DIRECTORY}'" VERBATIM
  )

  add_dependencies(libffi_copy libFFI)

	target_link_libraries(${VM_LIBRARY_NAME} ffi_shared)
  add_dependencies(${VM_LIBRARY_NAME} libffi_copy)
  # the install steps of the platforms (configure_installables) take the
  # fork's libraries only then
  set(PHARO_LIBFFI_FORK ON PARENT_SCOPE)
endfunction()

if(PHARO_STACK_LIBFFI_LIBRARY)
  # 2. the cairo stack's: the prefix exists only once the stack is built (by
  # the ExternalProject pharo_cairo_stack, or beforehand: PHARO_CAIRO_STACK_DIR)
  add_library(pharo_stack_ffi SHARED IMPORTED)
  set_target_properties(pharo_stack_ffi PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${PHARO_STACK_LIBFFI_INCLUDE_DIR}")
  if(WIN)
    # MinGW: the import library; the DLL comes with the stack's
    set_target_properties(pharo_stack_ffi PROPERTIES
      IMPORTED_IMPLIB "${PHARO_STACK_LIBFFI_LIBRARY}"
      IMPORTED_LOCATION "${PHARO_STACK_BIN_DIR}/libffi-8.dll")
  elseif(OSX)
    set_target_properties(pharo_stack_ffi PROPERTIES
      IMPORTED_LOCATION "${PHARO_STACK_LIBFFI_LIBRARY}"
      IMPORTED_SONAME "@rpath/libffi.8.dylib")
  else()
    set_target_properties(pharo_stack_ffi PROPERTIES
      IMPORTED_LOCATION "${PHARO_STACK_LIBFFI_LIBRARY}"
      IMPORTED_SONAME "libffi.so.8")
  endif()
  target_link_libraries(${VM_LIBRARY_NAME} pharo_stack_ffi)
  if(TARGET pharo_cairo_stack)
    add_dependencies(${VM_LIBRARY_NAME} pharo_cairo_stack)
  endif()
  message(STATUS "libffi: the cairo stack's (${PHARO_STACK_LIBFFI_LIBRARY})")
  return()
endif()

if(OSX)
  # 3. Apple's, without the stack (FindFFI does not look into the SDK by itself)
  if(CMAKE_OSX_SYSROOT AND IS_DIRECTORY "${CMAKE_OSX_SYSROOT}")
    set(_pharo_sdk "${CMAKE_OSX_SYSROOT}")
  else()
    execute_process(COMMAND xcrun --show-sdk-path
      OUTPUT_VARIABLE _pharo_sdk OUTPUT_STRIP_TRAILING_WHITESPACE
      RESULT_VARIABLE _pharo_sdk_rc ERROR_QUIET)
    if(NOT _pharo_sdk_rc EQUAL 0)
      set(_pharo_sdk "")
    endif()
  endif()
  if(_pharo_sdk AND EXISTS "${_pharo_sdk}/usr/lib/libffi.tbd" AND EXISTS "${_pharo_sdk}/usr/include/ffi/ffi.h")
    add_library(pharo_apple_ffi UNKNOWN IMPORTED)
    set_target_properties(pharo_apple_ffi PROPERTIES
      IMPORTED_LOCATION "${_pharo_sdk}/usr/lib/libffi.tbd"
      INTERFACE_INCLUDE_DIRECTORIES "${_pharo_sdk}/usr/include/ffi")
    target_link_libraries(${VM_LIBRARY_NAME} pharo_apple_ffi)
    message(STATUS "libffi: Apple's (${_pharo_sdk}/usr/lib/libffi.tbd)")
    return()
  endif()
  message(STATUS "libffi: no libffi.tbd and usr/include/ffi in the SDK (${_pharo_sdk})")
endif()

# 4. the system's, then 5. the pinned fork
find_system_FFI()
if(NOT FFI_FOUND)
  build_FFI()
endif()
