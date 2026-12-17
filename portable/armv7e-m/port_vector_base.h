// Which address SCB->VTOR gets. The image's vector table address comes from
// the linker (vector_base.ld: __vaios_vector_base), so a flat image at
// 0x08000000 and a bootloader slot image at 0x08020200 each relocate onto
// their own table. Kept free of hardware access so the host tests can run the
// selection for both link addresses.
#ifndef V_PORT_VECTOR_BASE_H
#define V_PORT_VECTOR_BASE_H

#include <stdint.h>

// VTOR must be aligned to a power of two >= the table size (ARMv7-M B3.2.5);
// 512 B covers the vector count of the supported Cortex-M4 parts.
#define V_PORT_VECTOR_ALIGN 0x200u
// Flash lives in the code region (ARMv7-M memory map, 0x00000000-0x1FFFFFFF);
// the 0x0 alias is the reset-time view, so the real flash window starts here.
#define V_PORT_FLASH_BASE 0x08000000u
#define V_PORT_FLASH_LIMIT 0x10000000u

// The value to write to VTOR for a table linked at `table_addr`, or 0 if that
// address cannot be a vector table (misaligned, or outside flash). 0 is never
// valid: the flash window starts at V_PORT_FLASH_BASE.
static inline uint32_t v_port_vector_base(uint32_t table_addr) {
  if (table_addr & (V_PORT_VECTOR_ALIGN - 1u))
    return 0u;
  if (table_addr < V_PORT_FLASH_BASE || table_addr >= V_PORT_FLASH_LIMIT)
    return 0u;
  return table_addr;
}

#endif
