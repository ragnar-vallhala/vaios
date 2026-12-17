/* What an app that links with its own linker script adds so vaios finds its
 * vector table: the symbol and the alignment check (see
 * docs/consumer-interface.md). The fragment vaios ships does exactly this. */
SECTIONS
{
  __vaios_vector_base = ADDR(.isr_vector);
}
ASSERT((__vaios_vector_base & 0x1FF) == 0,
       "app: .isr_vector is not 512-byte aligned, so VTOR cannot point at it")
