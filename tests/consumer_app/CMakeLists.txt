# A firmware project that uses vaios the way a nav app does: its own top-level
# project, its own app Kconfig (VAIOS_APP_KCONFIG), its own executable, and the
# board's linker script. Built by tests/consumer_app_test.sh, which feeds it
# the cases below; it is not part of the normal build.
#
#   -DVAIOS_ROOT=<vaios checkout>   (required)
#   -DVAIOS_APP_KCONFIG=<path>      (default: this directory's Kconfig)
#   -DAPP_LD=<auto|none|own>       how the image gets __vaios_vector_base
#       auto      nothing: linking the vaios target adds the fragment
#       none      -DVAIOS_LINK_VECTOR_BASE=OFF and no definition at all: the
#                 symbol is undefined (weak), so vaios skips the NULL guard
#       own       the app's own app_vector_base.ld defines it (fragment off)
cmake_minimum_required(VERSION 3.20)

set(VAIOS_ROOT "" CACHE PATH "vaios checkout")
if(NOT VAIOS_ROOT)
  message(FATAL_ERROR "pass -DVAIOS_ROOT=<vaios checkout>")
endif()
set(APP_LD "auto" CACHE STRING "auto | none | own")
if(NOT APP_LD STREQUAL "auto")
  set(VAIOS_LINK_VECTOR_BASE OFF CACHE BOOL "" FORCE)
endif()

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR cortex-m4)
set(CMAKE_C_COMPILER arm-none-eabi-gcc)
set(CMAKE_ASM_COMPILER arm-none-eabi-gcc)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
project(consumer_app C ASM)

# NavHAL: nav adds it before vaios and hands over its config. Here vaios embeds
# the submodule itself (no `hal` target yet), which exercises the same Kconfig
# path: the app's Kconfig merged after NavHAL's, in vaios's one .config.
set(NAVHAL ON CACHE BOOL "" FORCE)
set(VAIOS_MODULE_SHELL OFF CACHE BOOL "")
set(VAIOS_MODULE_SEMIHOSTING OFF CACHE BOOL "")
set(NAVHAL_CONFIG_FILE "${CMAKE_CURRENT_SOURCE_DIR}/app.config" CACHE FILEPATH "")
if(NOT DEFINED VAIOS_APP_KCONFIG)
  set(VAIOS_APP_KCONFIG "${CMAKE_CURRENT_SOURCE_DIR}/Kconfig" CACHE FILEPATH "")
endif()
add_subdirectory("${VAIOS_ROOT}" vaios)

set(_arch "-mcpu=cortex-m4 -mthumb")
separate_arguments(_arch_list UNIX_COMMAND "${_arch}")
add_executable(app main.c)
target_compile_options(app PRIVATE ${_arch_list} -Wall -Wextra -O2)
# The link line nav's template writes: hal as a whole archive (it carries the
# startup file and vector table), then vaios, in one group.
target_link_libraries(app PRIVATE
  -Wl,--start-group
    -Wl,--whole-archive hal -Wl,--no-whole-archive
    vaios
  -Wl,--end-group)

# The board's script comes from NavHAL by name; its INCLUDE of the shared section
# layout needs the -L that the hal target carries.
if(NOT NAVHAL_LINKER_SCRIPT)
  message(FATAL_ERROR "NavHAL exports no NAVHAL_LINKER_SCRIPT")
endif()
set(_link ${_arch_list} -nostdlib --specs=nosys.specs "SHELL:-T \"${NAVHAL_LINKER_SCRIPT}\""
          -Wl,--gc-sections)
if(APP_LD STREQUAL "own")
  list(APPEND _link "SHELL:-T \"${CMAKE_CURRENT_SOURCE_DIR}/app_vector_base.ld\"")
endif()
target_link_options(app PRIVATE ${_link})
set_property(TARGET app APPEND PROPERTY LINK_DEPENDS "${NAVHAL_LINKER_SCRIPT}")
