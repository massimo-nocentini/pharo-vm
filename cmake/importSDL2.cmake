# SDL2 (OSWindow loads it by name) and SDL3 (shipped for external packages):
# the VM links neither.  A bundle on Linux, macOS or MinGW gets them from the
# cairo stack (features sdl2 and sdl3, FEATURE_LIB_SDL2 and FEATURE_LIB_SDL3:
# cmake/cairoStack.cmake, docs/CairoStack.md); on Windows, MSYS2's pinned
# sdl2-compat and SDL3.  Without the stack nothing is bundled (there are no
# prebuilt downloads or source builds of SDL any more), and the image loads
# the system's.
foreach(_pharo_sdl SDL2 SDL3)
  if(NOT FEATURE_LIB_${_pharo_sdl} OR PHARO_STACK_PROVIDES_${_pharo_sdl})
    # off, or bundled by cmake/cairoStack.cmake
    continue()
  endif()
  if(NOT BUILD_BUNDLE)
    # the CMake configuration files of SDL (SDL2::SDL2, SDL3::SDL3)
    find_package(${_pharo_sdl} QUIET NO_MODULE)
    if(${_pharo_sdl}_FOUND)
      message(STATUS "${_pharo_sdl}: not bundled (BUILD_BUNDLE=OFF): the image loads the system's (${${_pharo_sdl}_DIR})")
      continue()
    endif()
  endif()
  pharo_not_bundled(${_pharo_sdl})
endforeach()
