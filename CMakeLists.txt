# Ludport C client. Builds the library with CMake, for the PSP or the host:
#   PSP:   psp-cmake -B build-psp && cmake --build build-psp && cmake --install build-psp   (installs into $PSPDEV/psp)
#   Host:  cmake -B build-host && cmake --build build-host
# Or from your own CMake project: add_subdirectory(ludport-psp) and target_link_libraries(your_game PRIVATE ludport).
cmake_minimum_required(VERSION 3.13)
project(ludport VERSION 0.13.0 LANGUAGES C)
if(NOT CMAKE_BUILD_TYPE AND CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_library(ludport STATIC ludport_client.c ludport_json.c ludport_values.c ludport_session.c
  ludport_helpers.c ludport_sender.c ludport_pack.c ludport_smooth.c ludport_clock.c ludport_ahead.c ludport_room.c ludport_lobby.c ludport_turns.c ludport_map.c ludport_nettest.c)
set(LUDPORT_HEADERS ludport_client.h ludport_json.h ludport_values.h ludport_session.h
  ludport_helpers.h ludport_sender.h ludport_pack.h ludport_smooth.h ludport_clock.h ludport_ahead.h ludport_room.h ludport_lobby.h ludport_turns.h ludport_map.h ludport_nettest.h)
target_include_directories(ludport PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
  $<INSTALL_INTERFACE:include>)
set_target_properties(ludport PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_compile_options(ludport PRIVATE -Wall -Wextra)

if(PSP)
  target_sources(ludport PRIVATE ludport_psp.c)
  list(APPEND LUDPORT_HEADERS ludport_psp.h)
  # The same network libraries, in the same order, that the pspsdk Makefile build (build.mak) adds; psp-gcc links
  # pspnet_inet, pspnet_resolver and psputility itself. Don't link any of them a second time in your game, or their
  # import stubs go out of order and every network call fails on the device (see ludport_psp.h).
  target_link_libraries(ludport PUBLIC pspwlan pspnet pspnet_apctl)
else()
  target_compile_definitions(ludport PRIVATE _POSIX_C_SOURCE=200112L)
  set(THREADS_PREFER_PTHREAD_FLAG ON)
  find_package(Threads REQUIRED) # ludport_session.c
  target_link_libraries(ludport PUBLIC Threads::Threads)
endif()

install(TARGETS ludport ARCHIVE DESTINATION lib)
install(FILES ${LUDPORT_HEADERS} DESTINATION include)

# The Dot Tag sample, only when this is the top-level project.
if(PSP AND CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  add_executable(dottag psp/main.c)
  target_link_libraries(dottag PRIVATE ludport pspdebug pspdisplay pspge pspctrl)
  # CreatePBP passes the title through a shell: no parentheses.
  create_pbp_file(TARGET dottag TITLE "Dot Tag - Ludport")
endif()
