set(CMAKE_INSTALL_RPATH "@executable_path/Plugins")
set(CMAKE_BUILD_WITH_INSTALL_RPATH TRUE)

function(add_platform_headers)
  target_include_directories(${VM_LIBRARY_NAME}
    PUBLIC
      ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm/osx
      ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm/unix
      ${CMAKE_CURRENT_SOURCE_DIR}/include/pharovm/common
    )
endfunction() #add_platform_headers



set(EXTRACTED_SOURCES
    #Platform sources
    ${CMAKE_CURRENT_SOURCE_DIR}/src/osx/aioOSX.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/osx/utilsMac.mm
    ${CMAKE_CURRENT_SOURCE_DIR}/src/unix/debugUnix.c

    # Support sources
    ${CMAKE_CURRENT_SOURCE_DIR}/src/osx/fileDialogMac.m
    ${CMAKE_CURRENT_SOURCE_DIR}/src/parameters/parameters.m
    
    #Virtual Memory functions
    ${CMAKE_CURRENT_SOURCE_DIR}/src/unix/memoryUnix.c
)

set_source_files_properties(
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/mac/${APPNAME}.icns"
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/mac/${APPNAME}Changes.icns"
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/mac/${APPNAME}Image.icns"
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/mac/${APPNAME}Sources.icns"
  PROPERTIES
  MACOSX_PACKAGE_LOCATION Resources
)

set(VM_FRONTEND_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/unix/unixMain.c
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/mac/${APPNAME}.icns"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/mac/${APPNAME}Changes.icns"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/mac/${APPNAME}Image.icns"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/mac/${APPNAME}Sources.icns"
)

configure_file(resources/mac/Info.plist.in build/includes/Info.plist)

# cairo and FreeType: the cairo stack (cmake/cairoStack.cmake), set up here,
# before cmake/plugins.cmake, whose CairoPlugin compiles with its headers
include(cmake/cairoStack.cmake)

macro(add_third_party_dependencies_per_platform)
  if(${FEATURE_LIB_GIT2})
    include(cmake/importLibGit2.cmake)
  endif()

  # cairo and FreeType: the pinned stack, when it is on (cmake/cairoStack.cmake)
  pharo_cairo_stack_attach()

  if(${FEATURE_LIB_SDL2})
    include(cmake/importSDL2.cmake)
  endif()

  if(${FEATURE_LIB_ARCHIVE})
    include(cmake/importLibArchive.cmake)
  endif()

  # The prebuilt libgit2, libssh2 and libarchive load
  # @executable_path/Plugins/libz.1.dylib (and libarchive libbz2.1.dylib),
  # which only the cairo stack builds (docs/CairoStack.md)
  if(BUILD_BUNDLE AND (FEATURE_LIB_GIT2 OR FEATURE_LIB_ARCHIVE) AND NOT PHARO_CAIRO_STACK_ACTIVE)
    message(WARNING "The cairo stack is off (FEATURE_LIB_CAIRO and FEATURE_LIB_FREETYPE2 off): "
      "the bundle has no libz.1.dylib or libbz2.1.dylib, so dyld cannot load the prebuilt libgit2, libssh2 "
      "and libarchive (FEATURE_LIB_GIT2, FEATURE_LIB_ARCHIVE), and Pharo's Iceberg fails at startup")
  endif()
endmacro()

macro(configure_installables INSTALL_COMPONENT)
  set(CMAKE_INSTALL_PREFIX "${CMAKE_CURRENT_BINARY_DIR}/build/dist")
  
	install(
		DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/build/libffi/install/lib/"
		DESTINATION "${VM_EXECUTABLE_NAME}.app/Contents/MacOS/Plugins"
		COMPONENT ${INSTALL_COMPONENT}
		FILES_MATCHING PATTERN ${DYLIB_EXT})
  
  
  install(
    DIRECTORY "${CMAKE_BINARY_DIR}/build/vm/Debug/"
    DESTINATION "./"
    USE_SOURCE_PERMISSIONS
    COMPONENT ${INSTALL_COMPONENT})

	install(
	    DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/osx/"
	    DESTINATION include/pharovm
	    COMPONENT include
	    FILES_MATCHING PATTERN *.h)
endmacro()

macro(add_required_libs_per_platform)
   #In Apple Silicon machines the code zone is read-only, and requires special operations
   if("${CMAKE_HOST_SYSTEM_PROCESSOR}" STREQUAL "arm64" )
       target_compile_definitions(${VM_LIBRARY_NAME} PRIVATE READ_ONLY_CODE_ZONE=1)
   endif()

   target_link_libraries(${VM_LIBRARY_NAME} "-framework AppKit")
   target_link_libraries(${VM_LIBRARY_NAME} "-framework CoreGraphics")
endmacro()

execute_process(
    COMMAND xcrun --show-sdk-path
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE OSX_SDK_PATH
    OUTPUT_STRIP_TRAILING_WHITESPACE)
