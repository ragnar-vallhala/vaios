/**
 * @file port.h
 * @brief Host-native stub replacing portable/armv7e-m/port.h
 *
 * Replaces ARM-specific inline assembly macros with no-ops so that kernel
 * C code can be compiled and tested on the host machine.
 *
 * This file is placed in tests/stubs/ and the stub include path is given
 * BEFORE the real portble/ include path so that it shadows the real port.h.
 */
#ifndef VAIOS_CORTEX_M4_PORT_H /* matches the real port.h guard */
#define VAIOS_CORTEX_M4_PORT_H

#include <stdint.h>
#include "v_time.h" // v_datetime_t, for the RTC calls

/* Critical section stubs — no-ops on host */
#define ENTER_CRITICAL()                                                       \
  do {                                                                         \
  } while (0)
#define EXIT_CRITICAL()                                                        \
  do {                                                                         \
  } while (0)
#define ENTER_CRITICAL_FROM_ISR() ((uint32_t)0)
#define EXIT_CRITICAL_FROM_ISR(saved)                                          \
  do {                                                                         \
    (void)(saved);                                                             \
  } while (0)
#define V_PORT_MB()                                                            \
  do {                                                                         \
  } while (0)

/* NVIC priority model, host-emulated to match portable/armv7e-m/port.h — the
 * FromISR priority predicate (vaios_isr_priority_is_safe) is exercised by
 * test_ipc.c. __NVIC_PRIO_BITS is hardcoded here, not taken from Kconfig: the
 * host arch has no VAIOS_ARCH_HAS_IRQ_PRIORITY, so NVIC_PRIO_BITS isn't emitted. */
#define __NVIC_PRIO_BITS 4
#ifndef MAX_SYSCALL_INTERRUPT_PRIORITY
#define MAX_SYSCALL_INTERRUPT_PRIORITY                                          \
  (VAIOS_MAX_SYSCALL_PRIO_LEVEL << (8 - __NVIC_PRIO_BITS))
#endif
#define VAIOS_ARCH_FIRST_EXTERNAL_IRQ 16u
static inline int v_port_prio_is_more_urgent(uint32_t a, uint32_t b) {
  return a < b;
}

/* Minimum task stack, mirroring portable/armv7e-m/port.h so the scheduler's
 * size validation behaves identically under host test as on target. */
#define VAIOS_ARCH_MIN_STACK 128u

/* CPU-relax spin hint — no-op on host. */
static inline void v_port_cpu_relax(void) {}

/* Host is always privileged (no CONTROL.nPRIV). Mirrors the real port.h. */
static inline int v_port_is_privileged(void) { return 1; }

/* Scheduler / CPU control seam. Same prototypes as the real port.h; the host
 * implementations are no-ops/counters in tests/stubs/{stubs,port_hw_stub}.c.
 * Declared here so the kernel TUs don't hit -Wimplicit-function-declaration. */
uint32_t v_port_get_psp(void);
void v_port_disable_interrupts(void);
void v_port_halt(void);
void v_port_trigger_pendsv(void);
int v_port_ptr_is_ram(const void *p);
int v_port_user_region(uintptr_t a, int write, uintptr_t *end);
void v_port_mpu_init(void);
static inline void v_port_mpu_report(void) {}
void v_port_hw_cpu_idle(void);
uint32_t v_port_hw_active_irq_priority(uint32_t *vectactive_out);
int v_port_hw_in_isr(void);

/* Port hardware facade — same prototypes as the real port.h. Host
 * implementations are no-op/stub equivalents in tests/stubs/port_hw_stub.c. */
void v_port_hw_clock_init(uint8_t internal_clock_setup);
void v_port_hw_debug_init(void); // keep SWD alive in sleep; no-op off-target
void v_port_hw_fpu_enable(void);
void v_port_hw_systick_init(uint32_t period_us);
void v_port_hw_sched_irq_init(void);
void v_port_hw_console_init(uint32_t baudrate, void (*dma_tx_done_cb)(void));
/* No DMA console here — write_dma completes before it returns, so the buffered
 * logger releases its own read lock. See portable/armv7e-m/port.h. */
#define VAIOS_PORT_CONSOLE_DMA 0

void v_port_hw_console_write_dma(const uint8_t *bytes, uint32_t len);
void v_port_hw_console_write_string(const char *str);
/* Deliver received console bytes to `sink` from the RX interrupt. 1 if an
 * interrupt was armed, 0 if this port/route has none (the caller then polls
 * v_port_hw_console_try_read). `data` is valid only for the call. */
int v_port_hw_console_rx_irq_init(void (*sink)(const uint8_t *data,
                                                uint16_t len));
/* Non-blocking console read: 1 if a byte was placed in *c, 0 if none waiting.
 * The CDC route has no RX interrupt, so its readers poll this. */
int v_port_hw_console_try_read(char *c);

#define VAIOS_PORT_BOARD "host-test"
#define VAIOS_PORT_SOC "native"
void v_port_hw_system_reset(void);

/* The RTC. start brings it up, waiting for its 32.768 kHz crystal on a cold
 * start -- seconds -- so call it from a task that may wait, never at boot;
 * later boots adopt the running calendar at once. 0, or -1 when there is no
 * RTC or the crystal did not start. get: 0 and the time; 1 when the clock runs
 * but nothing has set it since power-up (*out is its power-on default); -1 when
 * no clock is running. set: 0, or -1 (no clock, or a date out of range).
 * Privileged: the RTC registers are the port's. */
int v_port_hw_rtc_start(void);
int v_port_hw_rtc_get(v_datetime_t *out);
int v_port_hw_rtc_set(const v_datetime_t *in);

uint32_t v_port_hw_cpu_hz(void);

int v_port_hw_sdio_init(void);
int v_port_hw_sdio_card_present(void);
int v_port_hw_sdio_card_init(void);
void v_port_hw_cycle_counter_init(void);
uint32_t v_port_hw_cycle_counter_read(void);

#endif /* VAIOS_CORTEX_M4_PORT_H */
