# libarchive, which the image loads by name: the VM does not link it.  A
# bundle on Linux or macOS gets it from the cairo stack (feature archive,
# FEATURE_LIB_ARCHIVE: cmake/cairoStack.cmake, docs/CairoStack.md), with
# bzip2, xz, zstd and zlib inside.  The stack has no libarchive for MinGW
# (cmake/cairoStack.cmake says so).  Without the stack nothing is bundled
# (there are no prebuilt downloads any more), and the image loads the
# system's.
if(PHARO_STACK_PROVIDES_ARCHIVE OR PHARO_CAIRO_STACK_ACTIVE)
  # bundled by cmake/cairoStack.cmake, or (MinGW) its STATUS line says why not
elseif(NOT BUILD_BUNDLE)
  find_package(LibArchive QUIET)
  if(LibArchive_FOUND)
    message(STATUS "libarchive: not bundled (BUILD_BUNDLE=OFF): the image loads the system's (${LibArchive_LIBRARIES})")
  else()
    pharo_not_bundled(libarchive)
  endif()
else()
  pharo_not_bundled(libarchive)
endif()
