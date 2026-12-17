/**
 * @file test_vector_base.c
 * @brief VTOR selection (portable/armv7e-m/port_vector_base.h) for the two
 *        link layouts: a flat image at 0x08000000 and a bootloader slot image
 *        at 0x08020200. The link side (vector_base.ld naming the table at each
 *        origin) is checked by vector_base_link_test.sh.
 */
#include "../portable/armv7e-m/port_vector_base.h"
#include "framework.h"

#define FLAT_TABLE 0x08000000u
#define SLOT_ORIGIN 0x08020200u

static void test_flat_image_uses_flash_origin(void) {
  TEST_ASSERT_EQ(v_port_vector_base(FLAT_TABLE), FLAT_TABLE);
}

static void test_slot_image_uses_its_own_table(void) {
  /* Not 0x08000000: that is stage 1's table. */
  TEST_ASSERT_EQ(v_port_vector_base(SLOT_ORIGIN), SLOT_ORIGIN);
  TEST_ASSERT(v_port_vector_base(SLOT_ORIGIN) != FLAT_TABLE);
}

static void test_misaligned_table_is_rejected(void) {
  TEST_ASSERT_EQ(v_port_vector_base(SLOT_ORIGIN + 4u), 0u);
  TEST_ASSERT_EQ(v_port_vector_base(0x08020100u), 0u); /* 256 B: too coarse */
  TEST_ASSERT_EQ(v_port_vector_base(FLAT_TABLE + 0x80u), 0u);
}

static void test_outside_flash_is_rejected(void) {
  TEST_ASSERT_EQ(v_port_vector_base(0u), 0u); /* the reset alias, not flash */
  TEST_ASSERT_EQ(v_port_vector_base(0x20000000u), 0u); /* SRAM */
  TEST_ASSERT_EQ(v_port_vector_base(0x10000000u), 0u);
}

static const test_case_t vector_base_cases[] = {
    TEST_CASE(test_flat_image_uses_flash_origin),
    TEST_CASE(test_slot_image_uses_its_own_table),
    TEST_CASE(test_misaligned_table_is_rejected),
    TEST_CASE(test_outside_flash_is_rejected),
};

const test_suite_t vector_base_suite = {
    .name = "Vector base",
    .cases = vector_base_cases,
    .count = TEST_COUNT(vector_base_cases),
};
