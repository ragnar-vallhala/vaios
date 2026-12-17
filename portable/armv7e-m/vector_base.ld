/* =============================================================================
 * portable/armv7e-m/vector_base.ld - where this image's vector table landed.
 *
 * NavHAL's shared section layout places .isr_vector first in FLASH but defines
 * no symbol for it. A flat image links FLASH at 0x08000000; a bootloader slot
 * image links at the slot origin (0x08020200 on the F401 behind its 512-byte
 * header). v_port_mpu_init has to point SCB->VTOR at the table the image
 * actually carries, so this fragment names it: __vaios_vector_base is the load
 * address of .isr_vector, whatever FLASH origin the board script chose.
 *
 * Passed as an extra -T next to the board script (CMakeLists.txt); it only adds
 * a symbol and a check, no memory or section, so it needs no INSERT and no
 * submodule edit. The ASSERTs fail the link instead of a vector fetch:
 * ARMv7-M wants the table aligned to a power of two >= its size, 128 bytes
 * minimum; 512 is what a Cortex-M4 part with ~100 vectors needs and what
 * port_vector_base.h checks at boot too.
 * ========================================================================== */
SECTIONS
{
  PROVIDE(__vaios_vector_base = ADDR(.isr_vector));
}

ASSERT((__vaios_vector_base & 0x1FF) == 0,
       "vaios: .isr_vector is not 512-byte aligned, so VTOR cannot point at it")
ASSERT(__vaios_vector_base >= 0x08000000 && __vaios_vector_base < 0x10000000,
       "vaios: .isr_vector is not in the flash code region")
