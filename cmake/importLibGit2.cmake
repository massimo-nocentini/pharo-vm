# libgit2, which the image loads by name (Iceberg's LGitLibrary): the VM does
# not link it.  A bundle on Linux, macOS or MinGW gets libgit2 1.9 and libssh2
# from the cairo stack (feature git, FEATURE_LIB_GIT2: cmake/cairoStack.cmake,
# docs/CairoStack.md), which builds them from pinned, checked sources.
# Without the stack nothing is bundled (there are no prebuilt downloads any
# more), and the image loads the system's libgit2.
if(PHARO_STACK_PROVIDES_GIT2)
  # bundled by cmake/cairoStack.cmake
elseif(NOT BUILD_BUNDLE)
  find_package(LibGit2 QUIET)
  if(LIBGIT2_FOUND)
    message(STATUS "libgit2: not bundled (BUILD_BUNDLE=OFF): the image loads the system's (${LIBGIT2_LIBRARY})")
  else()
    pharo_not_bundled(libgit2)
  endif()
else()
  pharo_not_bundled(libgit2)
endif()
