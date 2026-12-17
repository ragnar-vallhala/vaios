# A bootloader slot app, and building vaios inside a nav app

**Severity:** High (for a bootloader slot image and for any nav app build)
**Release:** 0.3.0

## Symptoms

1. An app linked as a bootloader slot image (flash origin after a 512-byte
   header, for example 0x08020200 on the F401) ran on stage 1's vector table:
   `v_port_mpu_init` wrote `SCB->VTOR = 0x08000000` unconditionally when the
   NULL guard was armed, and `port.c` read the MSP top from the live VTOR.
2. vaios as a dependency of a nav app failed to configure:
   `Could not open '.../NavHAL/<dir>/' (EISDIR)`.
3. A nav app links its own executable with its own linker script, so it did not
   get vaios's vector-table symbol.

## Root causes

1. The vector table address was a constant, not the image's own table.
2. `Kconfig` ended in `osource "$(APP_KCONFIG)"`. A consumer that merges the
   Kconfig trees itself never sets it, the empty value resolves against
   `$srctree`, which is a directory.
3. The symbol came from a linker fragment that only vaios's own link line used.

## Fix

- `portable/armv7e-m/vector_base.ld` defines `__vaios_vector_base` as the
  address of `.isr_vector` and asserts 512-byte alignment and flash placement.
  `v_port_mpu_init` writes VTOR from it, checked again at boot. A bad value
  skips the NULL guard instead of faulting every vector fetch.
- `Kconfig` holds the vaios symbols only; the NavHAL and app `osource` lines
  moved to `Kconfig.top`, which vaios's own build and `tools/kconfig.py` open.
  `VAIOS_APP_KCONFIG`, `NAVHAL_KCONFIG` and `APP_KCONFIG` treat empty as none,
  and a directory or missing file stops with a message naming the variable.
- The `vaios` target adds the fragment to a consumer's link
  (`VAIOS_LINK_VECTOR_BASE`, `VAIOS_VECTOR_BASE_LD`); the reference is weak, so
  an image without the symbol still links, leaves VTOR as the bootloader set it
  and logs one warning once the console is up.

## Why 0.3.0

While the major version is 0, a minor bump may change the consumer interface.
This release adds the consumer Kconfig merge, the vector-base link option and
a NavHAL 0.4.2 pin, and changes what `Kconfig` pulls in (a tree that sourced
vaios's `Kconfig` and relied on it to load NavHAL's now has to source NavHAL's
itself, as nav does).

## Verification

Host suite, a vector-base link test against the real NavHAL flat and slot
scripts, and a nav-style consumer fixture built in CI. Not verified here:
a real nav build, and booting either layout on hardware or an emulator.
