cmake_minimum_required(VERSION 3.16)
project(bytewheel_ereader C)
include(CTest)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(BYTEWHEEL_ENABLE_GUI "Build SDL2 GUI frontend" ON)
option(BYTEWHEEL_ENABLE_SIXEL "Enable SIXEL image rendering in terminal UIs" OFF)
option(BYTEWHEEL_ENABLE_MUPDF "Enable MuPDF-backed PDF support in bytewheel_convert (AGPL-3.0 applies to the resulting binaries)" OFF)

if(MSVC)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
endif()

add_library(bytewheel_core STATIC
  src/library.c
  src/epub.c
  src/image_layout.c
  src/reader_position.c
  src/pagination.c
  src/reader_runtime.c
  src/library_actions.c
  src/bytewheel_convert_lib.c
)

target_include_directories(bytewheel_core PUBLIC src)

if(WIN32)
  find_package(libzip CONFIG REQUIRED)
  find_package(ZLIB REQUIRED)
  if(TARGET libzip::zip)
    target_link_libraries(bytewheel_core PUBLIC libzip::zip)
  elseif(TARGET libzip::libzip)
    target_link_libraries(bytewheel_core PUBLIC libzip::libzip)
  else()
    message(FATAL_ERROR "libzip package found but no known target exported")
  endif()

  find_package(LibXml2 REQUIRED)
  if(TARGET LibXml2::LibXml2)
    target_link_libraries(bytewheel_core PUBLIC LibXml2::LibXml2)
  else()
    target_include_directories(bytewheel_core PUBLIC ${LIBXML2_INCLUDE_DIR})
    target_link_libraries(bytewheel_core PUBLIC ${LIBXML2_LIBRARIES})
  endif()

  if(TARGET ZLIB::ZLIB)
    target_link_libraries(bytewheel_core PUBLIC ZLIB::ZLIB)
  else()
    target_link_libraries(bytewheel_core PUBLIC ${ZLIB_LIBRARIES})
    target_include_directories(bytewheel_core PUBLIC ${ZLIB_INCLUDE_DIRS})
  endif()
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(LIBZIP REQUIRED IMPORTED_TARGET libzip)
  pkg_check_modules(LIBXML2 REQUIRED IMPORTED_TARGET libxml-2.0)
  target_link_libraries(bytewheel_core PUBLIC PkgConfig::LIBZIP PkgConfig::LIBXML2 z)
endif()

add_executable(bytewheel_ereader src/main.c)
target_link_libraries(bytewheel_ereader PRIVATE bytewheel_core)

add_executable(bytewheel_convert src/convert_main.c)
target_link_libraries(bytewheel_convert PRIVATE bytewheel_core)

if(BYTEWHEEL_ENABLE_MUPDF)
  find_path(MUPDF_INCLUDE_DIR NAMES mupdf/fitz.h)
  find_library(MUPDF_LIBRARY NAMES mupdf)
  if(NOT MUPDF_INCLUDE_DIR OR NOT MUPDF_LIBRARY)
    message(FATAL_ERROR "BYTEWHEEL_ENABLE_MUPDF is ON but MuPDF was not found (need mupdf/fitz.h and libmupdf)")
  endif()
  target_include_directories(bytewheel_core PRIVATE ${MUPDF_INCLUDE_DIR})
  target_link_libraries(bytewheel_core PUBLIC ${MUPDF_LIBRARY})
  target_compile_definitions(bytewheel_core PRIVATE BYTEWHEEL_HAVE_MUPDF=1)
endif()

if(BYTEWHEEL_ENABLE_SIXEL)
  if(WIN32)
    message(FATAL_ERROR "BYTEWHEEL_ENABLE_SIXEL is currently supported on non-Windows builds only")
  else()
    pkg_check_modules(SIXEL REQUIRED IMPORTED_TARGET libsixel)
    pkg_check_modules(TERMINAL_SDL2 REQUIRED IMPORTED_TARGET sdl2)
    pkg_check_modules(TERMINAL_SDL2_IMAGE REQUIRED IMPORTED_TARGET SDL2_image)
    target_link_libraries(bytewheel_ereader PRIVATE PkgConfig::SIXEL PkgConfig::TERMINAL_SDL2 PkgConfig::TERMINAL_SDL2_IMAGE)
    target_compile_definitions(bytewheel_ereader PRIVATE BYTEWHEEL_ENABLE_SIXEL=1)
  endif()
endif()

if(BYTEWHEEL_ENABLE_NCURSES)
  message(WARNING "BYTEWHEEL_ENABLE_NCURSES is ignored: ncurses frontend has been removed")
endif()

if(BYTEWHEEL_ENABLE_GUI)
  add_executable(bytewheel_ereader_gui
    src/main_gui.c
    src/ui_sdl.c
  )

  if(WIN32)
    find_package(SDL2 CONFIG REQUIRED)
    find_package(SDL2_ttf CONFIG REQUIRED)
    find_package(SDL2_image CONFIG REQUIRED)

    if(TARGET SDL2::SDL2main)
      target_link_libraries(bytewheel_ereader_gui PRIVATE SDL2::SDL2main)
    endif()

    if(TARGET SDL2::SDL2)
      target_link_libraries(bytewheel_ereader_gui PRIVATE SDL2::SDL2)
    else()
      message(FATAL_ERROR "SDL2 package found but SDL2::SDL2 target missing")
    endif()

    if(TARGET SDL2_ttf::SDL2_ttf)
      target_link_libraries(bytewheel_ereader_gui PRIVATE SDL2_ttf::SDL2_ttf)
    else()
      message(FATAL_ERROR "SDL2_ttf package found but SDL2_ttf::SDL2_ttf target missing")
    endif()

    if(TARGET SDL2_image::SDL2_image)
      target_link_libraries(bytewheel_ereader_gui PRIVATE SDL2_image::SDL2_image)
    else()
      message(FATAL_ERROR "SDL2_image package found but SDL2_image::SDL2_image target missing")
    endif()
  else()
    pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
    pkg_check_modules(SDL2_TTF REQUIRED IMPORTED_TARGET SDL2_ttf)
    pkg_check_modules(SDL2_IMAGE REQUIRED IMPORTED_TARGET SDL2_image)
    target_link_libraries(bytewheel_ereader_gui PRIVATE PkgConfig::SDL2 PkgConfig::SDL2_TTF PkgConfig::SDL2_IMAGE)
  endif()

  target_link_libraries(bytewheel_ereader_gui PRIVATE bytewheel_core)
endif()

include(GNUInstallDirs)
install(TARGETS bytewheel_ereader bytewheel_convert
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(BYTEWHEEL_ENABLE_GUI)
  install(TARGETS bytewheel_ereader_gui
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

if(BUILD_TESTING)
  add_executable(bytewheel_smoke_test tests/smoke_test.c)
  target_include_directories(bytewheel_smoke_test PRIVATE src)
  target_link_libraries(bytewheel_smoke_test PRIVATE bytewheel_core)
  add_test(NAME smoke.core COMMAND bytewheel_smoke_test)
endif()
