cmake_minimum_required(VERSION 3.20)

# Prevent macOS-specific flags
set(CMAKE_OSX_ARCHITECTURES "" CACHE STRING "" FORCE)
set(CMAKE_C_FLAGS_INIT "" CACHE STRING "" FORCE)
set(CMAKE_CXX_FLAGS_INIT "" CACHE STRING "" FORCE)

# Port selection. VAIOS_PORT picks portable/<port>/, and that port's arch.cmake
# is the source of truth for the toolchain and arch flags — included here, before
# the toolchain block below and project(), so it can set the cross compiler.
# (Not derived from Kconfig: the toolchain must be known before project(), but
# Kconfig generation runs after it, so the arch is chosen by this cache var —
# override with -DVAIOS_PORT=<port>.)
# The port is named for the ISA, not for a core: Cortex-M4 and Cortex-M7 are
# both ARMv7E-M and share every line of portable/armv7e-m/ — same context-switch
# asm, same MPU, same SysTick/PendSV/SVC. Only -mcpu and the FPU unit differ,
# and those come from NavHAL's resolved config further down. This is also how
# NavHAL names its own arch tree (src/arch/armv7e-m, cmake/arch/armv7e-m.cmake),
# so an M7 board needs no new port here.
set(VAIOS_PORT "armv7e-m" CACHE STRING "Target port (selects portable/<port>/)")
set(_vaios_port_arch "${CMAKE_CURRENT_SOURCE_DIR}/portable/${VAIOS_PORT}/arch.cmake")
if(NOT EXISTS "${_vaios_port_arch}")
  message(FATAL_ERROR
    "Unknown vaios port '${VAIOS_PORT}': ${_vaios_port_arch} not found. "
    "Add portable/${VAIOS_PORT}/arch.cmake, or -DVAIOS_PORT=armv7e-m.")
endif()
include("${_vaios_port_arch}")

# A bare-metal port cross-compiles (CMAKE_SYSTEM_NAME triggers cross mode); the
# host port builds native, so it leaves the system name at CMake's default. Set
# before project(), after arch.cmake has told us which kind of port this is.
if(NOT PORT_IS_HOSTED)
  set(CMAKE_SYSTEM_NAME Generic)
endif()

# Toolchain settings (prefix from the selected port's arch.cmake)
set(TOOLCHAIN_PREFIX ${PORT_TOOLCHAIN_PREFIX})
set(CMAKE_C_COMPILER ${TOOLCHAIN_PREFIX}gcc)
set(CMAKE_ASM_COMPILER ${TOOLCHAIN_PREFIX}gcc)
set(CMAKE_OBJCOPY ${TOOLCHAIN_PREFIX}objcopy)
set(CMAKE_BINARY_SIZE ${TOOLCHAIN_PREFIX}size)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_TRY_COMPILE_TARGET_TYPE "STATIC_LIBRARY")

# Enable $<LINK_GROUP:RESCAN,...> for C (GNU ld --start-group/--end-group). Used
# to resolve the static-lib cycle between the kernel (vaios) and portable libs
# introduced by the SVC syscall dispatch. Not predefined for the bare 'C'
# language, so define it here.
set(CMAKE_C_LINK_GROUP_USING_RESCAN_SUPPORTED TRUE)
set(CMAKE_C_LINK_GROUP_USING_RESCAN "LINKER:--start-group" "LINKER:--end-group")
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(vaios C ASM)
else()
    add_compile_definitions(SUBMODULE)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Mirror the generated compile_commands.json to the repo root on every build, so
# clangd / editors (which look at the source root) always see the current DB.
# ALL runs it each `cmake --build`; copy_if_different is a no-op when unchanged.
# (copy_compile_commands is NavHAL's own target — use a distinct name.)
add_custom_target(vaios_copy_compile_commands ALL
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_BINARY_DIR}/compile_commands.json"
          "${CMAKE_CURRENT_SOURCE_DIR}/compile_commands.json"
  BYPRODUCTS "${CMAKE_CURRENT_SOURCE_DIR}/compile_commands.json"
  COMMENT "Mirroring compile_commands.json to repo root")

# Standalone defaults, for a build with no NavHAL to ask. On a NAVHAL build all
# three are replaced further down by the values NavHAL's Kconfig resolved, before
# any compiler or linker flag is built from them — see "Which target is this?".
# Nothing here should be read as the answer for a NAVHAL build; it is only what
# a QEMU/Renode build (NAVHAL=OFF) falls back to.
set(CMAKE_SYSTEM_PROCESSOR
    "cortex-m4"
    CACHE STRING "Target processor (NAVHAL builds: from NavHAL's config)" FORCE)
set(BOARD
    nucleo_f401re
    CACHE STRING "Target board (NAVHAL builds: from NavHAL's config)")
set(VENDOR
    stm32
    CACHE STRING "Vendor (NAVHAL builds: from NavHAL's config)")

# Flasher configuration
if(NOT DEFINED FLASHER)
  set(FLASHER st-flash CACHE STRING "Tool used for flashing")
endif()

if(NOT DEFINED FLASH_ADDRESS)
  set(FLASH_ADDRESS 0x8000000 CACHE STRING "Address to flash the binary to")
endif()

message(STATUS "Selected flasher: ${FLASHER}")
message(STATUS "Selected flash address: ${FLASH_ADDRESS}")

option(VAIOS_FPU "Enable FPU support" ON)
set(VAIOS_EXAMPLE "" CACHE STRING "The example to build (e.g., FPU_USAGE, DMA_DUMP)")

# ---------------------------------------------------------------------------
# Optional kernel modules. Each maps to one kernel/*.c file. OFF excludes that
# file from the build entirely (smaller flash) and defines the matching macro
# to 0 so C code can #if out init calls and APIs. Defaults mirror
# vaios_config_default.h. Override with -DVAIOS_MODULE_X=OFF.
# ---------------------------------------------------------------------------
option(VAIOS_MODULE_SHELL    "Build the interactive command terminal"   ON)
option(VAIOS_MODULE_VFS         "Build the virtual file system (FatFs)"    OFF)
option(VAIOS_MODULE_SEMIHOSTING "Build the semihosting debug I/O module"   ON)
option(VAIOS_MODULE_FIFO        "Build the SPSC/MPMC FIFO data structures" ON)
option(VAIOS_MODULE_PERF        "Build the kernel performance counters"    ON)
option(VAIOS_MODULE_BUS         "Build the Bus IPC subsystem (in progress)" OFF)

# Dependency resolution (Kconfig-style 'select').
if(VAIOS_MODULE_SHELL AND NOT VAIOS_MODULE_SEMIHOSTING)
  message(WARNING "VAIOS_MODULE_SHELL needs semihosting (sh_readc) -- forcing VAIOS_MODULE_SEMIHOSTING ON.")
  set(VAIOS_MODULE_SEMIHOSTING ON CACHE BOOL "Build the semihosting debug I/O module" FORCE)
endif()
if(NOT NAVHAL AND NOT VAIOS_MODULE_SEMIHOSTING)
  message(WARNING "Non-NAVHAL build needs semihosting for systick/pendsv setup -- forcing VAIOS_MODULE_SEMIHOSTING ON.")
  set(VAIOS_MODULE_SEMIHOSTING ON CACHE BOOL "Build the semihosting debug I/O module" FORCE)
endif()

# The VFS examples call vfs_* directly, so they only link when the VFS module
# (kernel/vfs.c) is compiled into libvaios. Gate it on the selected example:
# auto-enable VAIOS_MODULE_VFS for those examples so a plain
# -DVAIOS_EXAMPLE=VFS_PERF build links without a manual -DVAIOS_MODULE_VFS=ON,
# while every other example keeps VFS out of flash.
if(VAIOS_EXAMPLE STREQUAL "VFS_PERF" OR
   VAIOS_EXAMPLE STREQUAL "VFS_CONCURRENT" OR
   VAIOS_EXAMPLE STREQUAL "SD_USER" OR
   VAIOS_EXAMPLE STREQUAL "SD_WRITE_TEST")
  if(NOT VAIOS_MODULE_VFS)
    message(STATUS "VAIOS_EXAMPLE=${VAIOS_EXAMPLE} uses the VFS API -- forcing VAIOS_MODULE_VFS ON.")
    set(VAIOS_MODULE_VFS ON CACHE BOOL "Build the virtual file system (FatFs)" FORCE)
  endif()
endif()

# Same for the Bus IPC example: kernel/bus.c is off by default while the
# subsystem is in progress.
if((VAIOS_EXAMPLE STREQUAL "BUS_IPC" OR VAIOS_EXAMPLE STREQUAL "BUS_USER" OR
    VAIOS_EXAMPLE STREQUAL "FLIGHT_USER") AND NOT VAIOS_MODULE_BUS)
  message(STATUS "VAIOS_EXAMPLE=${VAIOS_EXAMPLE} uses the Bus IPC API -- forcing VAIOS_MODULE_BUS ON.")
  set(VAIOS_MODULE_BUS ON CACHE BOOL "Build the Bus IPC subsystem (in progress)" FORCE)
endif()

# NOTE: the module -D definitions and the summary line are emitted AFTER the
# Kconfig step below, not here, because a defconfig is allowed to turn a module on
# and these capture their values at the point they run. See "Module selection" past
# include(vaios_config.cmake).

# Heap allocator selection. The facade kernel/memory/memory.c always compiles;
# the free-block index backends kernel/memory/seglist.c (segregated fit) and
# kernel/memory/tlsf.c (TLSF) are both in the build, and VAIOS_HEAP_ALGO decides
# which one compiles a live body. The primary selector is the Kconfig `Heap
# allocator` choice (surfaced as VAIOS_HEAP_ALGO by vaios_config_derived.h), so
# by default this CMake var is empty and defers to it. Set -DVAIOS_HEAP_ALGO=TLSF
# (or =SEGLIST) to FORCE it from the command line instead — emitted via
# add_compile_definitions, which (unlike CMAKE_C_FLAGS, overwritten below)
# survives, and overrides the header.
set(VAIOS_HEAP_ALGO "" CACHE STRING "Heap allocator: SEGLIST, TLSF, or empty (use vaios_config)")
set_property(CACHE VAIOS_HEAP_ALGO PROPERTY STRINGS "" SEGLIST TLSF)
if(VAIOS_HEAP_ALGO STREQUAL "TLSF")
  add_compile_definitions(VAIOS_HEAP_ALGO=1)
  message(STATUS "VAIOS heap allocator: TLSF (forced by CMake)")
elseif(VAIOS_HEAP_ALGO STREQUAL "SEGLIST")
  add_compile_definitions(VAIOS_HEAP_ALGO=0)
  message(STATUS "VAIOS heap allocator: segregated-fit (forced by CMake)")
elseif(VAIOS_HEAP_ALGO STREQUAL "")
  message(STATUS "VAIOS heap allocator: from Kconfig (default segregated-fit)")
else()
  message(FATAL_ERROR "VAIOS_HEAP_ALGO must be SEGLIST, TLSF, or empty (got '${VAIOS_HEAP_ALGO}')")
endif()

# ---------------------------------------------------------------------------
# Kconfig-driven configuration. At configure time, generate vaios_autoconf.h
# (the kernel's config macros) + config.cmake from Kconfig, then force-include
# the header into vaios's own TUs below (Linux `-include autoconf.h` style,
# mirroring NavHAL's navhal_target.h). Precedence is -D > Kconfig > derived.
#
# When NAVHAL is on, Kconfig.top `osource`s NavHAL's, so ONE .config /
# menuconfig covers both. That single unified .config is also what drives
# navhal_target.h (staged as extern/NavHAL/.config in the NAVHAL block below) —
# a single source of truth, no NavHAL change (kconfiglib load_config ignores the
# vaios symbols in NavHAL's run and vice-versa via the source filter in
# tools/kconfig.py). See docs/plan/KCONFIG_CONFIG_SYSTEM_PLAN.md.
# ---------------------------------------------------------------------------
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(VAIOS_AUTOCONF "${CMAKE_BINARY_DIR}/vaios_autoconf.h")
# vaios_version.h, from nav.toml: the one place the version is written down.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/VaiosVersion.cmake")
vaios_version_generate("${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")
# Which Kconfig .config the build reads. Default is a build-local artifact
# (gitignored), seeded once from defconfig; -DVAIOS_CONFIG=<path> overrides it to
# a shared/checked-in config. The config is NOT bound to the build dir.
#
# Per-example feature needs (fd IPC, the per-task heap, devfs, the MPU faults)
# are NOT separate .config files: each such example is a `config EXAMPLE_<TOKEN>`
# entry in examples/Kconfig whose `select`s pull in the feature closure it needs.
# The generator is told which example is being built (--example-override below),
# activates that choice, and the selects cascade — layered transiently on top of
# the base .config, never written back. So a plain -DVAIOS_EXAMPLE=<X> builds
# with the right features and examples with no special needs are a no-op. This
# mirrors NavHAL's samples/Kconfig SAMPLE_* / --sample-override mechanism.
set(VAIOS_CONFIG "${CMAKE_BINARY_DIR}/.config" CACHE FILEPATH
    "Kconfig .config the build reads (build-local artifact by default)")
# The host port seeds from its own defconfig (host arch, ucontext-sized stacks,
# watermark off, ...); bare-metal ports use the top-level defconfig.
if(PORT_IS_HOSTED)
  set(_vaios_default_defconfig "${CMAKE_CURRENT_SOURCE_DIR}/portable/${VAIOS_PORT}/defconfig")
else()
  set(_vaios_default_defconfig "${CMAKE_CURRENT_SOURCE_DIR}/defconfig")
endif()
set(VAIOS_DEFCONFIG "${_vaios_default_defconfig}" CACHE FILEPATH
    "Kconfig defconfig used to seed VAIOS_CONFIG on first configure")
set(_vaios_dotconfig "${VAIOS_CONFIG}")
# The NavHAL source tree vaios builds against. Standalone, that is the submodule.
# A superproject that provides its own NavHAL (a nav firmware project, which adds
# NavHAL before vaios) passes its tree here, so vaios compiles against the same
# headers it links against: reading the submodule's headers while linking the
# superproject's hal let any struct, enum or signature drift between the two
# become memory corruption at runtime. When TARGET hal already exists, vaios
# writes nothing into this tree: its .config belongs to the superproject.
set(NAVHAL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/extern/NavHAL" CACHE PATH
    "NavHAL source tree vaios builds against")

# Env the generator needs to pull NavHAL's tree in: NAVHAL_KCONFIG names the file
# to osource (unset -> standalone, sources nothing); srctree roots NavHAL's own
# `source "src/..."` lines. Standalone builds set neither.
set(_vaios_gen_env "")
# The consumer app's Kconfig (a nav firmware project sets this), merged into the
# same .config after NavHAL's; independent of NAVHAL. Its symbols are not emitted
# into vaios's outputs. The file must rsource its own includes.
set(VAIOS_APP_KCONFIG "" CACHE FILEPATH
    "Consumer app Kconfig to merge into the single .config (empty: none)")
set(_vaios_gen_vars "")
if(NAVHAL)
  list(APPEND _vaios_gen_vars
      "NAVHAL_KCONFIG=${NAVHAL_DIR}/Kconfig"
      "srctree=${NAVHAL_DIR}")
endif()
# Empty (or unset) means no app Kconfig. A relative path is taken against the
# top-level project's source dir, the way a consumer writes it. A directory or a
# file that is not there is an error naming this variable, before any generator
# runs: the generator's own failure would name a path vaios built, not yours.
if(VAIOS_APP_KCONFIG)
  get_filename_component(_vaios_app_kconfig "${VAIOS_APP_KCONFIG}" ABSOLUTE
                         BASE_DIR "${CMAKE_SOURCE_DIR}")
  if(IS_DIRECTORY "${_vaios_app_kconfig}")
    message(FATAL_ERROR "VAIOS_APP_KCONFIG '${VAIOS_APP_KCONFIG}' is a directory; "
                        "it must name the app's Kconfig file")
  endif()
  if(NOT EXISTS "${_vaios_app_kconfig}")
    message(FATAL_ERROR "VAIOS_APP_KCONFIG '${VAIOS_APP_KCONFIG}' does not exist "
                        "(looked for ${_vaios_app_kconfig})")
  endif()
  list(APPEND _vaios_gen_vars "APP_KCONFIG=${_vaios_app_kconfig}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_vaios_app_kconfig}")
endif()
if(_vaios_gen_vars)
  set(_vaios_gen_env ${CMAKE_COMMAND} -E env ${_vaios_gen_vars})
endif()
# The NavHAL config this build uses: -DNAVHAL_CONFIG_FILE (e.g. the soft-float
# config tools/test_qemu_smoke.sh passes), else the repo's navhal.config. Resolved
# once and used for the seed, the FPU mirror and the NavHAL staging below — if any
# of them read navhal.config instead, NavHAL and vaios could disagree on the
# float ABI and fail to link.
if(DEFINED NAVHAL_CONFIG_FILE)
  set(_nav_cfg "${NAVHAL_CONFIG_FILE}")
else()
  set(_nav_cfg "${CMAKE_CURRENT_SOURCE_DIR}/navhal.config")
endif()

# Seed the build .config once: vaios defaults, plus (NAVHAL) the NavHAL driver
# set so the single file carries both symbol worlds. menuconfig edits persist.
if(NOT EXISTS "${_vaios_dotconfig}")
  set(_seed "")
  if(EXISTS "${VAIOS_DEFCONFIG}")
    file(READ "${VAIOS_DEFCONFIG}" _d)
    string(APPEND _seed "${_d}\n")
  endif()
  if(NAVHAL AND EXISTS "${_nav_cfg}")
    file(READ "${_nav_cfg}" _n)
    string(APPEND _seed "${_n}\n")
  endif()
  file(WRITE "${_vaios_dotconfig}" "${_seed}")
endif()
execute_process(
  COMMAND ${_vaios_gen_env} ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/kconfig.py"
          --kconfig "${CMAKE_CURRENT_SOURCE_DIR}/Kconfig.top"
          --config "${_vaios_dotconfig}"
          --header-out "${VAIOS_AUTOCONF}"
          --cmake-out "${CMAKE_BINARY_DIR}/vaios_config.cmake"
          --example-override "${VAIOS_EXAMPLE}"
  RESULT_VARIABLE _vaios_kconfig_rc)
if(NOT _vaios_kconfig_rc EQUAL 0)
  message(FATAL_ERROR "vaios Kconfig generation failed (rc=${_vaios_kconfig_rc})")
endif()
include("${CMAKE_BINARY_DIR}/vaios_config.cmake")

# ---------------------------------------------------------------------------
# Module selection: one source of truth.
#
# Each VAIOS_MODULE_* exists TWICE -- as the option() above, which decides whether
# the module's sources are COMPILED, and as a Kconfig symbol of the same name, which
# decides the macro the code gates on. Nothing connected them, so setting
# CONFIG_VAIOS_MODULE_BUS=y in a defconfig got you the Kconfig symbol, the header,
# and a link error on v_bus_init: the symbol said yes and the code was absent. The
# only way to find that was to read this file.
#
# Kconfig now drives the option, keeping the documented precedence (-D > Kconfig):
# an explicit -DVAIOS_MODULE_x=ON still wins, and is reported when the two disagree
# rather than quietly ignored.
# ---------------------------------------------------------------------------
foreach(_vaios_mod SHELL VFS SEMIHOSTING FIFO PERF BUS)
  if(CONFIG_VAIOS_MODULE_${_vaios_mod} AND NOT VAIOS_MODULE_${_vaios_mod})
    message(STATUS "VAIOS: Kconfig selects MODULE_${_vaios_mod}; compiling its "
                   "sources to match.")
    set(VAIOS_MODULE_${_vaios_mod} ON CACHE BOOL "Selected by Kconfig" FORCE)
  elseif(VAIOS_MODULE_${_vaios_mod} AND NOT CONFIG_VAIOS_MODULE_${_vaios_mod})
    # -D wins, but say so: the sources compile while the Kconfig symbol reads 0,
    # which is exactly the mismatch that used to be silent -- in the other
    # direction.
    message(STATUS "VAIOS: MODULE_${_vaios_mod} is ON by -D while Kconfig has it "
                   "off; the -D wins (precedence is -D > Kconfig).")
  endif()
endforeach()

# The Bus IPC and VFS syscalls live in the port's dispatch (portable/), not in the
# kernel target, so both must agree on whether the module exists: the kernel
# target's own -D would otherwise leave portable/ reading the Kconfig default.
add_compile_definitions(VAIOS_MODULE_BUS=$<BOOL:${VAIOS_MODULE_BUS}>)
add_compile_definitions(VAIOS_MODULE_VFS=$<BOOL:${VAIOS_MODULE_VFS}>)

message(STATUS "VAIOS modules: shell=${VAIOS_MODULE_SHELL} vfs=${VAIOS_MODULE_VFS} "
               "semihosting=${VAIOS_MODULE_SEMIHOSTING} fifo=${VAIOS_MODULE_FIFO} "
               "perf=${VAIOS_MODULE_PERF} bus=${VAIOS_MODULE_BUS}")

# Re-run configure (hence regenerate the headers) when the .config changes, so
# editing it or running the menuconfig target takes effect on the next cmake
# without deleting the build dir.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_vaios_dotconfig}")

# Interactive configuration: `cmake --build <dir> --target menuconfig` edits the
# unified build .config (vaios symbols + NavHAL's when NAVHAL=ON). Re-run cmake
# afterwards to regenerate the headers. Needs the `menuconfig` python module.
add_custom_target(menuconfig
  COMMAND ${_vaios_gen_env} ${Python3_EXECUTABLE}
          "${CMAKE_CURRENT_SOURCE_DIR}/tools/kconfig.py" --menuconfig
          --kconfig "${CMAKE_CURRENT_SOURCE_DIR}/Kconfig.top" --config "${_vaios_dotconfig}"
  USES_TERMINAL
  COMMENT "vaios menuconfig — re-run cmake afterwards to regenerate config headers")
message(STATUS "VAIOS: Kconfig config generated -> ${VAIOS_AUTOCONF}")

# Mirror NavHAL's FPU setting so vaios's float ABI can never diverge from the HAL
# it links against. NavHAL carries the FPU decision in two places that must agree:
# the CMake `USE_FPU` var (sets -mfloat-abi in cmake/arch/armv7e-m.cmake) and the
# Kconfig `CONFIG_USE_FPU` (-> navhal_target.h NAVHAL_HAS_FPU -> defines
# _FPU_ENABLED, which port.c's context-switch asm keys off). If vaios builds
# soft-float while NavHAL's .config still has CONFIG_USE_FPU=y, _FPU_ENABLED stays
# defined and the `vstmdb/vldmia {s16-s31}` asm fails to assemble. So take the
# canonical NavHAL flag (CONFIG_USE_FPU in the .config NavHAL is configured from)
# as the single source of truth and force VAIOS_FPU to match it. Non-NAVHAL builds
# keep VAIOS_FPU as an independent knob.
#
# Which file holds that decision depends on who configures NavHAL:
#  * a superproject added NavHAL itself (TARGET hal: a nav app). NavHAL was
#    configured from the app's .config, which nav hands vaios as VAIOS_CONFIG, so
#    that file speaks first. It is the app's choice -- vaios's navhal.config does
#    not make it (it used to, and a soft-float app could not use vaios).
#  * vaios embeds NavHAL (standalone). It stages the build .config and THEN
#    _nav_cfg on top (below), so _nav_cfg's statement wins, and the build .config
#    (seeded from defconfig) is what applies when _nav_cfg says nothing. Same
#    outcome as before the FPU lines moved from navhal.config to defconfig.
# A file "states" a choice with CONFIG_USE_FPU=y|n or `# CONFIG_USE_FPU is not
# set`; the last such line counts. When neither file states one the symbol is
# unset, and NavHAL's Kconfig default for an unset USE_FPU is n: soft-float.
function(_vaios_cfg_fpu file out)
  set(${out} "" PARENT_SCOPE)
  if(EXISTS "${file}")
    file(STRINGS "${file}" _m REGEX "^(CONFIG_USE_FPU=[yn]|# CONFIG_USE_FPU is not set)$")
    if(_m)
      list(GET _m -1 _last)
      if(_last STREQUAL "CONFIG_USE_FPU=y")
        set(${out} ON PARENT_SCOPE)
      else()
        set(${out} OFF PARENT_SCOPE)
      endif()
    endif()
  endif()
endfunction()

if(NAVHAL)
    if(TARGET hal)
        set(_fpu_files "${_vaios_dotconfig}" "${_nav_cfg}")
    else()
        set(_fpu_files "${_nav_cfg}" "${_vaios_dotconfig}")
    endif()
    set(_fpu_from "")
    foreach(_f IN LISTS _fpu_files)
        _vaios_cfg_fpu("${_f}" _fpu_v)
        if(NOT _fpu_v STREQUAL "")
            set(_fpu_from "${_f}")
            break()
        endif()
    endforeach()
    if(_fpu_from OR EXISTS "${_nav_cfg}")
        if(_fpu_v STREQUAL "")
            set(_fpu_v OFF)
            set(_fpu_from "${_nav_cfg} (no CONFIG_USE_FPU in it or in ${_vaios_dotconfig})")
        endif()
        set(VAIOS_FPU ${_fpu_v} CACHE BOOL "Enable FPU support" FORCE)
        message(STATUS "VAIOS: FPU mirrored from NavHAL (${_fpu_from}) -> VAIOS_FPU=${VAIOS_FPU}")
    endif()
    # A superproject's NavHAL has already resolved its own USE_FPU (config.cmake,
    # from the app's .config) and chosen -mfloat-abi with it. If vaios read a
    # different answer out of VAIOS_CONFIG the two halves would not link; say so
    # here instead.
    if(TARGET hal AND DEFINED USE_FPU AND DEFINED VAIOS_FPU)
        if((USE_FPU AND NOT VAIOS_FPU) OR (NOT USE_FPU AND VAIOS_FPU))
            message(FATAL_ERROR "vaios and NavHAL disagree on the float ABI: "
                    "NavHAL has USE_FPU=${USE_FPU}, but VAIOS_CONFIG "
                    "(${_vaios_dotconfig}) gives CONFIG_USE_FPU=${VAIOS_FPU}. "
                    "Pass the same merged .config to both.")
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# Which target is this? Ask NavHAL rather than restating it.
#
# NavHAL's Kconfig already resolves board -> family -> processor -> ISA, and its
# generator writes that answer to config.cmake as CMAKE_SYSTEM_PROCESSOR,
# ARCH_ISA, BOARD and TOOLCHAIN_PREFIX. vaios used to guess instead: BOARD
# defaulted to nucleo_f401re and CMAKE_SYSTEM_PROCESSOR mirrored VAIOS_PORT,
# both fixed before add_subdirectory(extern/NavHAL) had run. Two things fell out
# of that. The linker script is built from BOARD at that point, so every
# firmware linked against the NUCLEO's script whatever board the config named —
# harmless only because the two F401RE boards happen to share a memory map. And
# a config selecting an M7 still compiled vaios -mcpu=cortex-m4 while NavHAL
# compiled itself -mcpu=cortex-m7, in one image, with nothing to say so.
#
# So stage NavHAL's .config and run NavHAL's own generator here, before any flag
# is built, and take its answers. The run inside add_subdirectory below repeats
# it into the same paths — idempotent, and one extra python call is cheaper than
# a second description of the hardware living in this file.
#
# Skipped when a superproject already added NavHAL (TARGET hal): it staged its
# own .config and its config.cmake is already in the cache. Overwriting it here
# would retarget somebody else's build.
# ---------------------------------------------------------------------------
if(NAVHAL AND NOT TARGET hal)
  set(_nav_staged "")
  if(EXISTS "${_vaios_dotconfig}")
    file(READ "${_vaios_dotconfig}" _vc)
    string(APPEND _nav_staged "${_vc}\n")
  endif()
  if(EXISTS "${_nav_cfg}")
    file(READ "${_nav_cfg}" _nc)
    string(APPEND _nav_staged "${_nc}\n")
  endif()
  # What the modules this build compiled need from NavHAL, which navhal.config
  # (the part every consumer must provide) leaves out. A consumer states the same
  # two lines in its own .config; port_hw.c and vfs.h say so if it does not.
  if(VAIOS_MODULE_VFS)
    # v_open/v_read/... come from NavHAL's FatFs layer, built only with SDIO.
    string(APPEND _nav_staged "CONFIG_DRV_SDIO=y\n")
  endif()
  if(CONFIG_VAIOS_MPU_ENABLE)
    string(APPEND _nav_staged "CONFIG_DRV_MPU=y\n")
  endif()
  file(WRITE "${NAVHAL_DIR}/.config" "${_nav_staged}")

  # Through `cmake -E env`, not bare: NavHAL's Kconfig globs its arch tree with
  # `source "src/arch/*/Kconfig.choice"`, which kconfiglib resolves against
  # $srctree. Calling python directly made this step depend on the CALLER having
  # exported srctree -- true of every build I ran by hand, and false of
  # tools/run_hw_tests.sh, which configured fine before this block existed. A
  # configure step should not need the shell to have been prepared for it.
  execute_process(
    COMMAND ${CMAKE_COMMAND} -E env
            "srctree=${NAVHAL_DIR}"
            ${Python3_EXECUTABLE}
            "${NAVHAL_DIR}/tools/kconfig.py"
            --kconfig "${NAVHAL_DIR}/Kconfig"
            --config "${NAVHAL_DIR}/.config"
            --cmake-out "${CMAKE_BINARY_DIR}/config.cmake"
    RESULT_VARIABLE _nav_target_rc
    OUTPUT_QUIET)
  if(NOT _nav_target_rc EQUAL 0)
    message(FATAL_ERROR
      "NavHAL target resolution failed (rc=${_nav_target_rc}). "
      "The staged ${NAVHAL_DIR}/.config does not describe a buildable target.")
  endif()
  include("${CMAKE_BINARY_DIR}/config.cmake")
  message(STATUS "VAIOS: target from NavHAL -> board ${BOARD}, "
                 "processor ${CMAKE_SYSTEM_PROCESSOR}, ISA ${ARCH_ISA}")

  # The port directory was chosen before project(), from VAIOS_PORT; NavHAL has
  # only now said which ISA the config means. If they differ, vaios would build
  # one instruction set and link it against another — say so here rather than
  # let it surface as a strange link error or, worse, not surface at all.
  if(NOT PORT_IS_HOSTED AND NOT ARCH_ISA STREQUAL VAIOS_PORT)
    message(FATAL_ERROR
      "Port/ISA mismatch: VAIOS_PORT='${VAIOS_PORT}' but NavHAL's config "
      "resolves to ISA '${ARCH_ISA}' (board ${BOARD}, ${CMAKE_SYSTEM_PROCESSOR}). "
      "Pass -DVAIOS_PORT=${ARCH_ISA}, or point -DNAVHAL_CONFIG_FILE at a config "
      "for this port.")
  endif()
endif()

# The FPU unit name is a CPU fact: -mfpu=fpv4-sp-d16 on an M4, fpv5-d16 on an
# M7. NavHAL's cmake/arch/<ISA>.cmake already branches on exactly that, keyed on
# the processor its Kconfig resolved, so call that fragment instead of writing
# the same branch again here — it is the reason an M7 build needs no new flag
# table in vaios. Included inside a function because the fragment also sets
# ARCH_LINK_FLAGS and the NAVHAL_TEST_* group against variables that only exist
# in NavHAL's own scope (SRC_BOARD); the function body keeps those from leaking
# out, and only FPU_FLAGS comes back.
function(_vaios_fpu_flags_from_navhal out)
    set(USE_FPU ${VAIOS_FPU})
    include("${NAVHAL_DIR}/cmake/arch/${ARCH_ISA}.cmake")
    set(${out} "${FPU_FLAGS}" PARENT_SCOPE)
endfunction()

# The float ABI is an ARM concept. On the host there is no -mfloat-abi; the
# native gcc uses the host's FPU directly.
if(PORT_IS_HOSTED)
    set(FPU_FLAGS "")
else()
    if(NAVHAL AND ARCH_ISA)
        _vaios_fpu_flags_from_navhal(FPU_FLAGS)
    elseif(VAIOS_FPU)
        # Standalone (QEMU/Renode, no NavHAL): this port's own core, since there
        # is no NavHAL config to ask. Cortex-M4 is the only one that path builds.
        set(FPU_FLAGS "-mfloat-abi=hard -mfpu=fpv4-sp-d16")
    else()
        set(FPU_FLAGS "-mfloat-abi=soft")
    endif()
    if(VAIOS_FPU)
        add_compile_definitions(_FPU_ENABLED __FPU_PRESENT=1)
        message(STATUS "VAIOS: FPU Support Enabled (${FPU_FLAGS})")
    else()
        message(STATUS "VAIOS: FPU Support Disabled (${FPU_FLAGS})")
    endif()
endif()

# -mcpu/-mthumb come from the port's arch.cmake, which is included before
# project() and so cannot know which core the config picked. On a NAVHAL build
# the processor NavHAL resolved is the answer, and it is known by now — take it,
# so an F767 config produces -mcpu=cortex-m7 for vaios's own translation units
# too. Without this vaios compiled M4 code into an image whose HAL was M7.
if(NAVHAL AND NOT PORT_IS_HOSTED AND CMAKE_SYSTEM_PROCESSOR)
    set(PORT_ARCH_FLAGS "-mcpu=${CMAKE_SYSTEM_PROCESSOR} -mthumb")
endif()

# The buffered console's DMA path. ON everywhere real; the SITL runners turn it
# off because Renode's generic STM32F4 platform wires a DMA request line for
# spi2 only, so a UART TX DMA transfer is never triggered there and the console
# goes silent. Off, the logger falls back to the blocking write -- the same path
# it used before the DMA gate was fixed, so SITL still tests the kernel, just
# not that transport.
option(VAIOS_CONSOLE_DMA "Use UART DMA for the buffered console" ON)
if(NOT VAIOS_CONSOLE_DMA)
  add_compile_definitions(VAIOS_PORT_CONSOLE_DMA=0)
  message(STATUS "VAIOS: buffered console on the blocking write (DMA off)")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_ASM_FLAGS "${PORT_ARCH_FLAGS} ${FPU_FLAGS}")
set(CMAKE_C_FLAGS "${PORT_ARCH_FLAGS} ${FPU_FLAGS} -Wall -O2 -g -std=c11")

# The linker fragment that defines __vaios_vector_base (where this image's vector
# table landed). Published for a consumer that links its own executable with its
# own script: docs/consumer-interface.md, "Vector table address".
if(NOT PORT_IS_HOSTED AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/portable/${VAIOS_PORT}/vector_base.ld")
  set(VAIOS_VECTOR_BASE_LD "${CMAKE_CURRENT_SOURCE_DIR}/portable/${VAIOS_PORT}/vector_base.ld"
      CACHE INTERNAL "vaios linker fragment defining __vaios_vector_base")
endif()
option(VAIOS_LINK_VECTOR_BASE
       "Add the vector-base fragment to the link of whoever links the vaios target" ON)

# A bare-metal port links against a board linker script with newlib specs; the
# host port links a normal native executable against the system libc.
if(PORT_IS_HOSTED)
  set(CMAKE_EXE_LINKER_FLAGS "")
else()
  # -L as well as -T. Since NavHAL 0.3.3 a board's linker script carries only
  # its MEMORY block and pulls the section layout in by name
  # (`INCLUDE cortex-m4.ld`), which lives once under
  # extern/NavHAL/src/arch/<ISA>/link/ instead of being copied into every board.
  # ld resolves an INCLUDE against its -L path, so without this the link fails
  # with "cannot open linker script file cortex-m4.ld".
  #
  # A NAVHAL=ON build gets this path anyway, from the hal target's interface
  # flags. A NAVHAL=OFF one (QEMU/Renode, tools/test_qemu_smoke.sh) has no hal
  # target to inherit from, so it needs it stated here. That path went unnoticed
  # through the 0.3.2 -> 0.3.9 bump because it only bites when an EXECUTABLE is
  # linked, and the NAVHAL=OFF checks build the `vaios` library target.
  set(CMAKE_EXE_LINKER_FLAGS "-T ${NAVHAL_DIR}/src/board/${BOARD}/linker.ld -L ${NAVHAL_DIR}/src/arch/${VAIOS_PORT}/link -nostdlib ${FPU_FLAGS} --specs=nosys.specs --specs=nano.specs")
  # Names where this image's vector table landed (__vaios_vector_base), so VTOR
  # follows the link address: flat at 0x08000000 or a bootloader slot image.
  string(APPEND CMAKE_EXE_LINKER_FLAGS " -T ${VAIOS_VECTOR_BASE_LD}")
endif()

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include  ${CMAKE_CURRENT_SOURCE_DIR}/portable/${VAIOS_PORT})

# Arch is now a Kconfig choice (VAIOS_ARCH_CORTEX_M4, emitted into
# vaios_autoconf.h); the kernel reads capability symbols, not a CORTEX_M4
# compile macro, so no add_compile_definitions is needed here. Phase 4 of
# docs/plan/PORTABILITY_CLEANUP_PLAN.md moves the remaining arch flags into a
# per-port arch.cmake.

if(NAVHAL)
  add_compile_definitions(NAVHAL)
  # NavHAL is always embedded inside vaios. Define SUBMODULE so NavHAL cedes
  # the SysTick / PendSV / SVCall / HardFault vectors to vaios (which owns
  # them in port.c / utils.c). Without it NavHAL's timebase.c emits a strong
  # SysTick_Handler that collides with vaios's at link time.
  add_compile_definitions(SUBMODULE)
  # NavHAL's headers reach vaios's targets through the hal target they link
  # (portable, vaios, and through them the examples), never through a path.

  # Who provides NavHAL? When a superproject has already added it (e.g. a nav
  # firmware project that does add_subdirectory(extern/NavHAL) before pulling
  # vaios in as a [dependencies] library), the `hal` target already exists —
  # share it instead of adding NavHAL a second time, which would collide on the
  # `hal`/`common` targets. Only embed our own NavHAL when nobody else has.
  # See nav/docs/vaios-as-library.md.
  if(NOT TARGET hal)
    set(USE_FPU ${VAIOS_FPU} CACHE BOOL "Pass FPU setting to NavHAL" FORCE)
    # Stage the config NavHAL reads (extern/NavHAL/.config): the unified vaios
    # .config (its CONFIG_VAIOS_* are ignored by NavHAL's load_config) with
    # the selected NavHAL config (_nav_cfg: navhal.config or
    # -DNAVHAL_CONFIG_FILE) appended so NavHAL's driver set is ALWAYS present
    # and authoritative — appended last, its values win (incl. CONFIG_USE_FPU,
    # which NavHAL's kconfig.py turns into USE_FPU, overriding the cache var). This is the robustness
    # fix: a build .config first seeded WITHOUT -DNAVHAL=ON has no CONFIG_DRV_*,
    # and copying it verbatim silently compiled every NavHAL driver out (SDIO,
    # MPU, ...). navhal.config is only what vaios asks of ANY consumer; this build's
    # board and extras are in defconfig (already in the .config above), and the
    # module-conditional drivers are appended below. The unified menuconfig still
    # shows both trees. The file is gitignored,
    # so NavHAL stays an unmodified submodule; rewriting it re-triggers configure.
    # extern/NavHAL/.config was staged above, before the toolchain flags were
    # built, because the processor and board it resolves to decide them.
    # An explicit binary dir: NAVHAL_DIR may lie outside this source tree.
    #
    # NAVHAL_CONFIG_FILE means two things: here, the config to stage from
    # (above); to NavHAL >= 0.4.2, where the .config lives, read, seeded and
    # written back. Left visible, NavHAL would skip the .config staged above and
    # rewrite the file given here (tests/configs/navhal_softfp.config, the
    # temporary configs of the renode scripts) with its resolved selections.
    # Shadow it with an empty normal variable for this one call so NavHAL keeps
    # reading ${NAVHAL_DIR}/.config.
    set(_vaios_saved_nav_cfg_file "${NAVHAL_CONFIG_FILE}")
    set(NAVHAL_CONFIG_FILE "")
    add_subdirectory("${NAVHAL_DIR}" "${CMAKE_BINARY_DIR}/navhal")
    if(DEFINED CACHE{NAVHAL_CONFIG_FILE})
      unset(NAVHAL_CONFIG_FILE)
    else()
      set(NAVHAL_CONFIG_FILE "${_vaios_saved_nav_cfg_file}")
    endif()
    # NavHAL hardcodes -O0 in its own CMAKE_C_FLAGS. Rather than editing the
    # submodule, override per target from here — gcc honours the last -O flag,
    # so a trailing -O2 wins. Keeps NavHAL (incl. the DWT cycle counter)
    # optimized without dirtying the submodule.
    target_compile_options(hal    PRIVATE -O2)
    target_compile_options(common PRIVATE -O2)
    set(LINKER_FILE ${NAVHAL_DIR}/src/board/${BOARD}/linker.ld)
  endif()

  # Force-include the Kconfig-generated navhal_target.h into vaios's OWN
  # translation units, mirroring NavHAL's own `-include` (which is scoped to the
  # submodule). NavHAL's capability flags (NAVHAL_CONFIG_DRV_*) live only in this
  # generated header — the hal_config.h/navhal_port_config.h chain is an inert
  # stub. Capability-gated NavHAL headers wrap their whole body in
  # `#if NAVHAL_CONFIG_DRV_*` (common/hal_sdio.h today, hal_eth.h next), so
  # without the flag ambient in vaios sources those APIs compile out and their
  # symbols vanish from consumers like portable/armv7e-m/port_hw.c. The header
  # is generated at configure time (before any TU compiles) and its dir is
  # already on the include path. Applies to portable/kernel/examples added below.
  # SHELL: keeps the two-token option intact — CMake otherwise de-duplicates the
  # bare `-include` against vaios's own force-include below, silently turning the
  # second header into an input file ("cannot specify -o with -c ... multiple
  # files"). See the vaios_autoconf force-include near add_subdirectory(portable).
  add_compile_options("SHELL:-include ${CMAKE_BINARY_DIR}/navhal_target.h")
endif()


get_directory_property(has_parent PARENT_DIRECTORY)
if(has_parent)
  set(LINKER_FILE ${LINKER_FILE} PARENT_SCOPE)
  set(STARTUP_FILE ${STARTUP_FILE} PARENT_SCOPE)
endif()

message("LINKER_FILE for VAIOS: ${LINKER_FILE}")
message("STARTUP_FILE for VAIOS: ${STARTUP_FILE}")

# The on-target unit-test runner (VAIOS_EXAMPLE=UNIT_TESTS) runs the host
# suites against the real kernel. Some allocator/stack tests deliberately
# exhaust the heap / shrink stacks; disable the watermark panics for that
# build only, exactly as tests/CMakeLists.txt does for the host suite.
if(VAIOS_EXAMPLE STREQUAL "UNIT_TESTS")
  add_compile_definitions(HEAP_WATERMARK_ENABLE=0 TASK_STACK_WATERMARK_ENABLE=0)
  # The runner defines its own _write/_sbrk (examples/99_unit_tests.c routes the
  # framework's stdio to the console and backs it with a private arena). Its
  # definitions used to win by being first on the link line; vaios's retargeting
  # now is linked as objects, so it would be a duplicate. See kernel/CMakeLists.
  # A normal variable, not a FORCEd cache entry: option() honours it (CMP0077)
  # for this configure only. A cache entry would stick, and reconfiguring the
  # same build dir for another example would keep the retargeting off, with the
  # guard compiled out, so nosys's _sbrk could win again silently.
  set(VAIOS_NEWLIB_RETARGET OFF)
endif()

# Force-include the generated vaios config into vaios's OWN sources only
# (portable/kernel/examples/tests, added below) — NOT NavHAL, which was added
# above and owns its own config via navhal_target.h. Order matters: the
# Kconfig-generated scalars first, then the derived/composite layer that builds
# on them. SHELL: prevents CMake from de-duplicating the `-include` tokens
# against each other and NavHAL's force-include (which would drop a header's
# -include and make it an input file).
add_compile_options("SHELL:-include ${VAIOS_AUTOCONF}")
add_compile_options("SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/include/vaios_config_derived.h")

# ---------------------------------------------------------------------------
# On-target gcov coverage (VAIOS_GCOV). Instruments vaios's OWN translation
# units — portable/kernel/examples, added below — with --coverage so a run under
# semihosting (QEMU/Renode) can measure the ARM-only enforcement code host gcov
# cannot reach (context switch, MPU, SVC dispatch, fault handlers, semihosting).
# NavHAL was added above and keeps its own uninstrumented flags. Plain
# --coverage (NOT -fprofile-info-section) so the embedded .gcda path survives for
# __gcov_info_to_gcda; portable/armv7e-m/gcov_sections.ld (prepended -> parsed
# first) bounds .init_array; --coverage at link pulls the correct multilib
# libgcov. The linker fragment sits with its companion dumper
# (portable/armv7e-m/gcov_dump.c); drive it via tools/coverage_target.sh.
# Default OFF: normal builds are byte-for-byte unaffected.
# ---------------------------------------------------------------------------
option(VAIOS_GCOV "Instrument vaios for on-target gcov coverage (.gcda streamed over UART)" OFF)
if(VAIOS_GCOV)
  # -O0 (trailing, overrides the -O2 in CMAKE_C_FLAGS) so gcov attributes
  # lines/branches to source faithfully, matching the host coverage.sh. Note the
  # instruction-count cost: an instrumented image runs slowly under Renode's
  # virtual-time model, so keep on-target coverage runners lean (the no-scheduler
  # UNIT_TESTS runner is the validated CI path; scheduler-heavy runners are far
  # slower and better exercised on real hardware, which runs at full speed).
  string(APPEND CMAKE_C_FLAGS " --coverage -O0")
  set(CMAKE_EXE_LINKER_FLAGS
      "-T ${CMAKE_CURRENT_SOURCE_DIR}/portable/${VAIOS_PORT}/gcov_sections.ld ${CMAKE_EXE_LINKER_FLAGS} --coverage")
  add_compile_definitions(VAIOS_GCOV)
  # gcov's per-arc counter arrays inflate .bss substantially, pushing _heap_start
  # up. The default 88 KB heap (memset in full by v_heap_memory_init) then runs
  # off the end of the 96 KB SRAM and faults before the suite starts. Shrink the
  # heap for coverage builds so .bss + heap + stack fit; still ample for the
  # on-target unit suite's allocations. Tunable via -DVAIOS_GCOV_HEAP_SIZE.
  set(VAIOS_GCOV_HEAP_SIZE 32768 CACHE STRING
      "Heap size (bytes) for -DVAIOS_GCOV builds (smaller so gcov .bss + heap fit RAM)")
  add_compile_definitions(HEAP_SIZE=${VAIOS_GCOV_HEAP_SIZE})
  message(STATUS "VAIOS: on-target gcov instrumentation ENABLED (UART .gcda dump); "
                 "HEAP_SIZE forced to ${VAIOS_GCOV_HEAP_SIZE} for RAM fit")
endif()

add_subdirectory(portable) # implementations for specific architectures (context switching, interrupt handling)
add_subdirectory(kernel) # The heart of your RTOS (scheduling, tasks, synchronization, etc.) — totally architecture independent

# A consumer links its own executable, so vaios's CMAKE_EXE_LINKER_FLAGS never
# reach it and __vaios_vector_base, which port_hw.c reads when it arms the NULL
# guard, would be missing from the image. Linking the vaios target adds the
# fragment to the consumer's link. Only a build embedded by a parent project
# (vaios's own executables already carry it in CMAKE_EXE_LINKER_FLAGS: ld
# refuses the same script twice) and only where the symbol is read. A consumer
# whose script defines the symbol itself is unaffected (the fragment PROVIDEs it)
# and may turn this off with -DVAIOS_LINK_VECTOR_BASE=OFF.
if(has_parent AND VAIOS_LINK_VECTOR_BASE AND VAIOS_VECTOR_BASE_LD
   AND NAVHAL AND CONFIG_VAIOS_MPU_NULL_GUARD)
  target_link_options(vaios INTERFACE "SHELL:-T \"${VAIOS_VECTOR_BASE_LD}\"")
endif()
if(EXAMPLES)
add_subdirectory(examples) # Small test apps showing how to use the RTOS
endif()
if(TEST)
  enable_testing()
  add_subdirectory(tests) # For unit tests 
endif()
