#ifndef VAIOS_HOST_PORT_H
#define VAIOS_HOST_PORT_H

/*
 * Host (POSIX / Linux) port — lets the scheduler actually RUN on the host, not
 * just have its data structures unit-tested (that is tests/stubs/). The four
 * things that are silicon on Cortex-M are emulated in software:
 *
 *   - context switch : ucontext (makecontext / swapcontext) — port.c
 *   - timer tick      : a POSIX interval timer raising SIGALRM — port_hw.c
 *   - critical section: block SIGALRM (the BASEPRI analogue) — below + port.c
 *   - console         : stdio — port_hw.c
 *
 * The kernel is reused verbatim; only this port layer is host-specific. See
 * docs/plan/HOST_PORT_PLAN.md.
 */

#include "vaios_config.h" // VAIOS_MAX_SYSCALL_PRIO_LEVEL
#include <stdint.h>
#include "v_time.h" // v_datetime_t, for the RTC calls

// --- NVIC priority model, host-emulated to match portable/armv7e-m/port.h so
// the FromISR priority predicate and any BASEPRI-level reasoning behave the same
// under host as on target. Hardcoded (the host arch has no NVIC_PRIO_BITS). ----
#define __NVIC_PRIO_BITS 4
#ifndef MAX_SYSCALL_INTERRUPT_PRIORITY
#define MAX_SYSCALL_INTERRUPT_PRIORITY                                          \
  (VAIOS_MAX_SYSCALL_PRIO_LEVEL << (8 - __NVIC_PRIO_BITS))
#endif
#define VAIOS_ARCH_FIRST_EXTERNAL_IRQ 16u
static inline int v_port_prio_is_more_urgent(uint32_t a, uint32_t b) {
  return a < b;
}

// Compiler barrier — no reordering across it. Host is a single execution context
// preempted by a signal, so a full memory fence is enough.
#define V_PORT_MB() __atomic_thread_fence(__ATOMIC_SEQ_CST)

// --- Critical sections. On ARM these mask the SysTick via BASEPRI; here they
// block SIGALRM (the timer that drives preemption), which is the exact analogue.
// Non-inline (unlike the ARM port): correctness over the cycle count, and the
// implementations touch signal state that does not belong in a header. ---------
extern volatile uint32_t critical_nesting; // defined in port.c
void v_enter_critical(void);
void v_exit_critical(void);
uint32_t v_enter_critical_from_isr(void);
void v_exit_critical_from_isr(uint32_t saved);

#define ENTER_CRITICAL() v_enter_critical()
#define EXIT_CRITICAL() v_exit_critical()
#define ENTER_CRITICAL_FROM_ISR() v_enter_critical_from_isr()
#define EXIT_CRITICAL_FROM_ISR(saved) v_exit_critical_from_isr(saved)

// Same floor as the Cortex-M port, so app code is portable between them: the
// large ucontext stack the host actually runs on is allocated separately by
// init_task_stack, decoupled from this requested size. task->mem_block is not
// used as the execution stack here, and the overflow watermark is off on host.
#define VAIOS_ARCH_MIN_STACK 128u

// --- Core port wrappers ------------------------------------------------------
uint32_t v_port_get_psp(void);        // returns 0 on host -> SP-based guards skip
void v_port_disable_interrupts(void); // block SIGALRM permanently (shutdown path)
void v_port_halt(void);               // never returns
void v_port_trigger_pendsv(void);     // request a context switch (deferred)
int v_port_ptr_is_ram(const void *p); // no known map on host -> always 1
// Syscall-validation extra region (see portable/armv7e-m/port.h): the
// executable's text/rodata for reads, and the running task's own ucontext
// stack (allocated outside mem_block) for reads and writes.
int v_port_user_region(uintptr_t a, int write, uintptr_t *end);

// CPU-relax spin hint: yield the host CPU rather than burn it.
void v_port_cpu_relax(void);
// Host is always privileged (no CONTROL.nPRIV).
static inline int v_port_is_privileged(void) { return 1; }

// --- MPU: no memory protection on host; all no-ops / "unavailable". ----------
void v_port_mpu_init(void);
static inline void v_port_mpu_report(void) {}
int v_port_stack_guard_encode(void *base, uint32_t size, uint32_t out[2]);
#if VAIOS_MPU_USER_SEPARATION
int v_port_task_region_encode(void *base, uint32_t size, uint32_t out[2]);
#endif
void v_port_mpu_apply(const uint32_t enc[2], uint32_t count);

// --- Port hardware facade (see portable/armv7e-m/port.h for the contract) ---
void v_port_hw_clock_init(uint8_t internal_clock_setup);
void v_port_hw_debug_init(void); // keep SWD alive in sleep; no-op off-target
void v_port_hw_fpu_enable(void);
void v_port_hw_systick_init(uint32_t period_us);
void v_port_hw_sched_irq_init(void);
void v_port_hw_cpu_idle(void);
int v_port_hw_in_isr(void);
uint32_t v_port_hw_active_irq_priority(uint32_t *vectactive_out);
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

#define VAIOS_PORT_BOARD "host"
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

uint32_t v_port_hw_cpu_hz(void); /* 0: the host does not say */

int v_port_hw_sdio_init(void);
int v_port_hw_sdio_card_present(void);
int v_port_hw_sdio_card_init(void);
void v_port_hw_cycle_counter_init(void);
uint32_t v_port_hw_cycle_counter_read(void);

#endif // !VAIOS_HOST_PORT_H
