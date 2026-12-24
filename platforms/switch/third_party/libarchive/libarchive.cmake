# aleks2 (gamebanana-mods): libarchive's rar, rar5 and 7z readers (README.md). liblzma comes from devkitPro's portlibs.
file(GLOB _la_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/src/*.c")
add_library(dusk_libarchive STATIC ${_la_sources} "${CMAKE_CURRENT_LIST_DIR}/la_guard.cpp")
set(_la_portlibs "$ENV{DEVKITPRO}/portlibs/switch")
if(NOT EXISTS "${_la_portlibs}/lib/liblzma.a")
  set(_la_portlibs /opt/devkitpro/portlibs/switch)
endif()
target_compile_definitions(dusk_libarchive PRIVATE HAVE_CONFIG_H)
target_include_directories(dusk_libarchive
  INTERFACE "${CMAKE_CURRENT_LIST_DIR}/src"
  PRIVATE "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/src" "${_la_portlibs}/include")
target_compile_options(dusk_libarchive PRIVATE -O2 -w -ffunction-sections -fdata-sections -fvisibility=hidden
  "$<$<COMPILE_LANGUAGE:C>:-std=gnu11;-include;${CMAKE_CURRENT_LIST_DIR}/la_guard.h>")
target_link_libraries(dusk_libarchive PRIVATE "${_la_portlibs}/lib/liblzma.a")
unset(_la_portlibs)
unset(_la_sources)
