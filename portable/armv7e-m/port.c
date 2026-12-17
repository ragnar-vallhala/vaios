#include "ipc.h" // VA_PASS
#include "port.h"
#include "syscall.h"
#include "task.h"
#include "utils.h"
#include <stddef.h>
#include <stdint.h>

extern void v_print(const char *str);

// Nesting counter for v_enter_critical / v_exit_critical. The functions
// themselves are defined inline in port.h so each critical section emits a
// bare `msr basepri` instead of a bl round-trip; only the shared counter
// lives here.
volatile uint32_t critical_nesting = 0;

uint32_t v_port_get_psp(void) {
  uint32_t psp;
  __asm volatile("mrs %0, psp" : "=r"(psp));
  return psp;
}

void v_port_disable_interrupts(void) { __asm volatile("cpsid i" ::: "memory"); }

void v_port_halt(void) {
  while (1) {
    __asm volatile("nop");
  }
}

#define ICSR (*(volatile uint32_t *)0xE000ED04)
#define ICSR_PENDSVSET (1 << 28)

// The barriers make the switch happen here, before the caller's next
// instruction. Without them a Cortex-M7 running from cache executes a few more
// instructions first, and a thread-mode semaphore take then reads its own
// wait_sem still set and reports a timeout while the task is still queued.
void v_port_trigger_pendsv(void) {
  ICSR |= ICSR_PENDSVSET;
  __asm volatile("dsb\n isb" ::: "memory");
}

// Top of RAM, from the linker script (startup.s / the board linker.ld both
// export it). Only its address is taken, never dereferenced.
extern uint32_t _estack;
int v_port_ptr_is_ram(const void *p) {
  uintptr_t a = (uintptr_t)p;
  // 0x20000000 is the ARMv7-M architectural SRAM region base (M7 §B3.1), not a
  // vendor literal; _estack bounds it above for whatever board is linked.
  return a >= 0x20000000u && a < (uintptr_t)&_estack;
}

int v_port_user_region(uintptr_t a, int write, uintptr_t *end) {
  if (write || a < V_PORT_USER_RO_BASE ||
      a >= V_PORT_USER_RO_BASE + V_PORT_USER_RO_SIZE)
    return 0;
  *end = V_PORT_USER_RO_BASE + V_PORT_USER_RO_SIZE;
  return 1;
}

// Exception stack frame automatically pushed by Cortex-M on exception
typedef struct {
  uint32_t r0;
  uint32_t r1;
  uint32_t r2;
  uint32_t r3;
  uint32_t r12;
  uint32_t lr;
  uint32_t pc;
  uint32_t xpsr;
} ExceptionStackFrame;


static void print_hex_blocking(uint32_t val) {
  char buf[9];
  buf[8] = '\0';
  for (int i = 7; i >= 0; i--) {
    uint8_t nibble = val & 0xF;
    buf[i] = (nibble < 10) ? ('0' + nibble) : ('A' + (nibble - 10));
    val >>= 4;
  }
  v_print("0x");
  v_print(buf);
  v_print("\r\n");
}

// Optional: simple backtrace by scanning stack for plausible return addresses
void print_backtrace(uint32_t *stack, uint32_t stack_size) {
  v_print("HardFault Backtrace (approx):\r\n");
  for (uint32_t i = 0; i < stack_size; i++) {
    uint32_t addr = stack[i];
    // crude check: skip null and small addresses
    if (addr > 0x1000) {
      v_print(" ");
      print_hex_blocking(addr);
    }
  }
}

// This function is called by the naked HardFault_Handler
void hardfault_handler_c(ExceptionStackFrame *frame, uint32_t *stack_pointer,
                         uint32_t exc_return) {
  v_print("\r\n\r\n********************************\r\n");
  v_print("**** SYSTEM HARDFAULT! ****\r\n");
  v_print("********************************\r\n\r\n");
  v_print("EXC_RET: ");
  print_hex_blocking(exc_return);
  v_print("PC: ");
  print_hex_blocking(frame->pc);
  v_print("LR: ");
  print_hex_blocking(frame->lr);
  v_print("R0: ");
  print_hex_blocking(frame->r0);
  v_print("SP: ");
  print_hex_blocking((uint32_t)stack_pointer);

  // Print SCB fault registers
  uint32_t cfsr = *(volatile uint32_t *)0xE000ED28;
  uint32_t hfsr = *(volatile uint32_t *)0xE000ED2C;
  uint32_t mmfar = *(volatile uint32_t *)0xE000ED34;
  uint32_t bfar = *(volatile uint32_t *)0xE000ED38;
  v_print("CFSR: ");
  print_hex_blocking(cfsr);
  v_print("HFSR: ");
  print_hex_blocking(hfsr);
  v_print("MMFAR: ");
  print_hex_blocking(mmfar);
  v_print("BFAR: ");
  print_hex_blocking(bfar);

  // Optional backtrace: scan 32 words from stack
  print_backtrace(stack_pointer, 32);

  v_panic("HardFault", 0,
          "System encountered a HardFault! Check above for registers.");
}

__attribute__((naked)) void HardFault_Handler(void) {
  __asm volatile(
      "tst lr, #4                   \n" // Check EXC_RETURN, which stack to use
      "ite eq                       \n"
      "mrseq r0, msp                \n"  // Main Stack Pointer
      "mrsne r0, psp                \n"  // Process Stack Pointer
      "mov r1, lr                    \n" // Pass LR as second arg
      "ldr r2, =0                    \n" // dummy, not used here
      "b hardfault_handler_entry     \n");
}

// Entry point that reconstructs ExceptionStackFrame
void hardfault_handler_entry(uint32_t *stack_pointer, uint32_t exc_return,
                             uint32_t dummy) {
  ExceptionStackFrame frame;
  frame.r0 = stack_pointer[0];
  frame.r1 = stack_pointer[1];
  frame.r2 = stack_pointer[2];
  frame.r3 = stack_pointer[3];
  frame.r12 = stack_pointer[4];
  frame.lr = stack_pointer[5];
  frame.pc = stack_pointer[6];
  frame.xpsr = stack_pointer[7];

  hardfault_handler_c(&frame, stack_pointer, exc_return);
}

/* ---------------------------------------------------------------------------
 * System-fault vectors — OS-owned placeholders.
 *
 * NavHAL's startup.s names these vectors and, under SUBMODULE, cedes them to
 * the OS: what a fault *means* (kill the task, panic, recover) is kernel policy,
 * not the HAL's to decide. NMI/BusFault/UsageFault/DebugMon are still minimal
 * shims (behaviour TBD; BusFault/UsageFault will route into the CFSR + v_panic
 * diagnostics like HardFault). MemManage_Handler is the MPU stack-overflow trap
 * (docs/plan/MPU_CACHE_INTEGRATION_PLAN.md).
 * ------------------------------------------------------------------------- */
void NMI_Handler(void) {
  for (;;) {
  }
}

// MPU violation. Phase 1: a task overran its stack into the no-access guard.
// Phase 2 (VAIOS_MPU_STATIC_PROTECT) adds execute-from-RAM (W^X), flash-write,
// NULL-deref, and bad-peripheral faults. Decode CFSR/MMFAR and panic with the
// offending task + address. (Recovery/task-kill is a later phase.) MMFSR bits:
// IACCVIOL(0) = instruction-fetch (XN) violation, DACCVIOL(1) = data AP.
#define SCB_CFSR (*(volatile uint32_t *)0xE000ED28)
#define SCB_MMFAR (*(volatile uint32_t *)0xE000ED34)
#define SCB_BFAR (*(volatile uint32_t *)0xE000ED38)
#define MMFSR_MMARVALID (1u << 7)
#define BFSR_BFARVALID (1u << 7)
#if VAIOS_MPU_FAULT_RECOVERY
#define SCB_FPCCR (*(volatile uint32_t *)0xE000EF34)
#define FPCCR_LSPACT (1u << 0)
#define EXC_RETURN_THREAD (1u << 3)
#define EXC_RETURN_PSP (1u << 2)
v_mpu_fault_stats_t v_mpu_fault_stats;

#if VAIOS_MPU_FAULT_ISR
#define NVIC_ICER ((volatile uint32_t *)0xE000E180)
#define NVIC_ICPR ((volatile uint32_t *)0xE000E280)
#define NVIC_IABR ((volatile uint32_t *)0xE000E300)
#define SCB_SHCSR (*(volatile uint32_t *)0xE000ED24)
#define SCB_VTOR_REG (*(volatile uint32_t *)0xE000ED08)
#define SHCSR_ACTIVE 0xD8Bu /* MEMFAULT BUSFAULT USGFAULT SVCALL MONITOR PENDSV SYSTICK */
#define SHCSR_MEMFAULTACT (1u << 0)
#define FPCCR_LSPEN (1u << 30)
#define XPSR_ICI_IT 0x0600FC00u
#define IRQ_WORDS 4u /* 128 IRQs: enough for every F4/F7 */
static uint32_t irq_containable[IRQ_WORDS];
static volatile uint32_t irq_failed[IRQ_WORDS];
// What isr_abandon finishes the ISR with: its stack top and its EXC_RETURN.
__attribute__((used)) uint32_t v_isr_abandon_msp, v_isr_abandon_exc;

int v_irq_set_containable(int irqn) {
  if (irqn < 0 || (uint32_t)irqn >= 32u * IRQ_WORDS)
    return V_TASK_EINVAL;
  ENTER_CRITICAL();
  irq_containable[irqn >> 5] |= 1u << (irqn & 31);
  EXIT_CRITICAL();
  return VA_PASS;
}

int v_irq_failed_take(void) {
  int irq = -1;
  ENTER_CRITICAL();
  for (uint32_t w = 0; w < IRQ_WORDS && irq < 0; w++)
    if (irq_failed[w]) {
      uint32_t b = (uint32_t)__builtin_ctz(irq_failed[w]);
      irq_failed[w] &= ~(1u << b);
      irq = (int)(w * 32u + b);
    }
  EXIT_CRITICAL();
  return irq;
}

// Runs in place of the abandoned ISR, as that ISR: drops everything it had on
// MSP and does its exception return, back to the task it interrupted.
__attribute__((naked)) static void isr_abandon(void) {
  __asm volatile("   ldr r0, =v_isr_abandon_msp \n"
                 "   ldr r0, [r0]               \n"
                 "   msr msp, r0                \n"
                 "   ldr r0, =v_isr_abandon_exc \n"
                 "   ldr r0, [r0]               \n"
                 "   bx r0                      \n");
}

// A fault in handler mode, `frame` its stacked frame on MSP. Contained only
// when the ISR's own state can be undone exactly, which needs all of:
//  - a containable IRQ (v_irq_set_containable), the only active exception
//    besides this one: it interrupted a task, so it began at the top of MSP
//    and returns to thread mode on PSP;
//  - no FP use in the ISR (a basic frame here), so FPCCR.LSPACT still tells
//    whether the task's frame is the extended one;
//  - BASEPRI and PRIMASK clear: not inside a FromISR critical section, where
//    a kernel list may be half-updated.
// Then the IRQ is disabled and marked failed, and this exception returns into
// isr_abandon instead of the faulting instruction.
static int isr_contain(uint32_t exc_return, uint32_t *frame) {
  extern uint8_t scheduler_running;
  uint32_t basepri, primask;
  __asm volatile("mrs %0, basepri" : "=r"(basepri));
  __asm volatile("mrs %0, primask" : "=r"(primask));
  if (exc_return != 0xFFFFFFF1u || !scheduler_running || basepri || primask)
    return 0;
  uint32_t ipsr = frame[7] & 0x1FFu;
  if (ipsr < 16u)
    return 0; // SysTick, PendSV, SVCall: the kernel itself
  uint32_t irq = ipsr - 16u, w = irq >> 5, bit = 1u << (irq & 31u);
  if (w >= IRQ_WORDS || !(irq_containable[w] & bit))
    return 0;
  for (uint32_t i = 0; i < IRQ_WORDS; i++)
    if (NVIC_IABR[i] != (i == w ? bit : 0u))
      return 0;
  if (SCB_SHCSR & SHCSR_ACTIVE & ~SHCSR_MEMFAULTACT)
    return 0; // no other system handler active (MemManage's own bit: Renode
              // does not model the active bits)
  uint32_t exc = 0xFFFFFFFDu;
#ifdef _FPU_ENABLED
  if (!(SCB_FPCCR & FPCCR_LSPEN))
    return 0; // without lazy stacking LSPACT says nothing
  if (SCB_FPCCR & FPCCR_LSPACT)
    exc = 0xFFFFFFEDu;
#endif
  NVIC_ICER[w] = bit;
  NVIC_ICPR[w] = bit;
  irq_failed[w] |= bit;
  // MSP's top: word 0 of the live vector table. VTOR is the image's own table
  // (v_port_mpu_init, or the bootloader before it), so this is right for a flat
  // image and a slot image alike.
  v_isr_abandon_msp = *(volatile uint32_t *)SCB_VTOR_REG;
  v_isr_abandon_exc = exc;
  frame[6] = (uint32_t)isr_abandon & ~1u;
  frame[7] = (frame[7] & ~XPSR_ICI_IT) | (1u << 24);
  return 1;
}
#endif

// What a thread-mode fault in `t` does. An unprivileged task follows its
// policy. A privileged one panics unless VAIOS_MPU_FAULT_PRIV is on, its policy
// was set explicitly (so kernel tasks such as idle keep panicking), and it was
// where v_task_kill could have ended it anyway: outside every critical section.
// MemManage outranks BASEPRI, so a fault inside one still lands here, with the
// kernel's lists possibly half-updated.
static v_fault_policy_t fault_policy_for(const TCB *t) {
  if (!t->privileged)
    return task_fault_policy(t);
#if VAIOS_MPU_FAULT_PRIV
  uint32_t basepri, primask;
  __asm volatile("mrs %0, basepri" : "=r"(basepri));
  __asm volatile("mrs %0, primask" : "=r"(primask));
  if (t->fault_policy != V_FAULT_DEFAULT && critical_nesting == 0 &&
      basepri == 0 && primask == 0)
    return task_fault_policy(t);
#endif
  return V_FAULT_PANIC;
}

// Called from the naked MemManage entry with its EXC_RETURN. A fault raised by
// a task in thread mode follows fault_policy_for(): the task ended, or ended
// and recreated, then this returns, tail-chaining into the PendSV that
// task_exit_request pended -- or a panic. A fault in handler mode panics, as
// before (kernel state is suspect), unless isr_contain can undo it.
void v_port_memmanage(uint32_t exc_return, uint32_t *msp_frame) {
  extern TCB *current_task;
  uint32_t mmfsr = SCB_CFSR & 0xFFu; /* MemManage status is CFSR[7:0] */
  uint32_t addr = (mmfsr & MMFSR_MMARVALID) ? SCB_MMFAR : 0u;
  TCB *t = current_task;
  uint32_t id = t ? t->task_id : 0u;
#if VAIOS_MPU_FAULT_ISR
  if (!(exc_return & EXC_RETURN_THREAD) && isr_contain(exc_return, msp_frame)) {
    uint32_t irq = (msp_frame[7] & 0x1FFu) - 16u;
    SCB_CFSR = mmfsr;
    v_mpu_fault_stats.isr_faults++;
    v_mpu_fault_stats.last_irq = irq;
    V_KLOG(LOG_WARN, "[MPU] fault in IRQ %u contained, IRQ disabled | addr 0x%x "
           "MMFSR 0x%x", (unsigned)irq, (unsigned)addr, (unsigned)mmfsr);
    return;
  }
#else
  (void)msp_frame;
#endif
  int from_task = (exc_return & EXC_RETURN_THREAD) &&
                  (exc_return & EXC_RETURN_PSP) && t;
  v_fault_policy_t policy = from_task ? fault_policy_for(t) : V_FAULT_PANIC;
  if (policy == V_FAULT_PANIC)
    v_panic(__FILE__, __LINE__,
            "MPU fault in task %u | fault addr 0x%x MMFSR 0x%x", (unsigned)id,
            (unsigned)addr, (unsigned)mmfsr);

  SCB_CFSR = mmfsr; /* write-1-to-clear the MemManage status */
  v_mpu_fault_stats.faults++;
  v_mpu_fault_stats.last_task = id;
  v_mpu_fault_stats.last_addr = addr;
  v_mpu_fault_stats.last_mmfsr = mmfsr;

  // The faulting task never runs again, so its stack is not worth keeping, but
  // the switch-out still pushes onto PSP. After a stack-guard hit PSP points
  // into the no-access guard; after any fault a pending lazy FP save points at
  // the old frame. Cancel the lazy save and move PSP to the top of the task's
  // own block, which stays allocated until the idle task's GC frees it.
#ifdef _FPU_ENABLED // as PendSV's s16-s31 save; FPCCR exists only with an FPU
  SCB_FPCCR &= ~FPCCR_LSPACT;
#endif
  uint32_t top = (uint32_t)t->mem_block + t->stack_size;
  __asm volatile("msr psp, %0" ::"r"(top & ~7u) : "memory");
  // Only now: v_log panics on a PSP near the stack base, which is where a
  // stack-guard hit left it.
  V_KLOG(LOG_WARN, "[MPU] fault in task %u contained | addr 0x%x MMFSR 0x%x",
         (unsigned)id, (unsigned)addr, (unsigned)mmfsr);

  task_exit_request(id); // same teardown as v_task_kill; pends PendSV
  // t stays allocated until the idle task's GC, so it can still be read here.
  if (policy == V_FAULT_RESTART && task_fault_restart(t))
    v_mpu_fault_stats.restarts++;
}

__attribute__((naked)) void MemManage_Handler(void) {
  __asm volatile("   mov r0, lr                 \n"
                 "   mrs r1, msp                \n" /* the frame, if on MSP */
                 "   push {r0, lr}              \n" /* keeps SP 8-byte aligned */
                 "   bl v_port_memmanage        \n"
                 "   pop {r0, pc}               \n"); /* exception return */
}
#else
void MemManage_Handler(void) {
#if VAIOS_MPU_STACK_GUARD || VAIOS_MPU_STATIC_PROTECT
  extern TCB *current_task;
  uint32_t mmfsr = SCB_CFSR & 0xFFu; /* MemManage status is CFSR[7:0] */
  uint32_t addr = (mmfsr & MMFSR_MMARVALID) ? SCB_MMFAR : 0u;
  uint32_t id = current_task ? current_task->task_id : 0u;
  v_panic(__FILE__, __LINE__,
          "MPU fault in task %u | fault addr 0x%x MMFSR 0x%x", (unsigned)id,
          (unsigned)addr, (unsigned)mmfsr);
#endif
  for (;;) {
  }
}
#endif
// Bus fault. Enabled alongside MemManage under the MPU/user-separation config so
// a stray bus access reports with its BFSR/BFAR instead of escalating silently.
void BusFault_Handler(void) {
#if VAIOS_MPU_STACK_GUARD || VAIOS_MPU_STATIC_PROTECT
  extern TCB *current_task;
  uint32_t bfsr = (SCB_CFSR >> 8) & 0xFFu;
  uint32_t addr = (bfsr & BFSR_BFARVALID) ? SCB_BFAR : 0u;
  uint32_t id = current_task ? current_task->task_id : 0u;
  v_panic(__FILE__, __LINE__, "BusFault in task %u | BFSR 0x%x addr 0x%x",
          (unsigned)id, (unsigned)bfsr, (unsigned)addr);
#endif
  for (;;) {
  }
}
// Usage fault. Under the unprivileged flip this catches an unprivileged task
// attempting a privileged instruction (UFSR INVSTATE/NOCP/UNDEFINSTR).
void UsageFault_Handler(void) {
#if VAIOS_MPU_STACK_GUARD || VAIOS_MPU_STATIC_PROTECT
  extern TCB *current_task;
  uint32_t ufsr = (SCB_CFSR >> 16) & 0xFFFFu;
  uint32_t id = current_task ? current_task->task_id : 0u;
  v_panic(__FILE__, __LINE__, "UsageFault in task %u | UFSR 0x%x", (unsigned)id,
          (unsigned)ufsr);
#endif
  for (;;) {
  }
}
void DebugMon_Handler(void) {
  for (;;) {
  }
}

#define SCB_ICSR (*(volatile uint32_t *)0xE000ED04)
#define PENDSVSET (1U << 28)
void task_yield(void) {
#if VAIOS_SYSCALL_SVC
  /* Task-facing: trap into the kernel. Kernel-internal callers pend PendSV
     directly via v_port_trigger_pendsv() — issuing svc from a handler / while
     BASEPRI-masked would HardFault. */
  v_svc0(SYS_yield);
#else
  SCB_ICSR |= PENDSVSET;

  /* Data/Instruction barriers manually */
  asm volatile("dsb");
  asm volatile("isb");
#endif
}

__attribute__((naked)) void scheduler_start(void) {
  __asm volatile(
      /* Mask interrupts for the whole first-task setup. v_init left interrupts
         enabled (hal_delay needs the tick), so without this a SysTick landing
         after scheduler_running is set — but before the svc establishes PSP —
         pends PendSV, which then saves to PSP=0 (fault at 0xFFFFFFDC). The
         cpsie i further down re-enables them right before the svc. */
      "cpsid i                \n"
      "ldr r0, =scheduler_running\n"
      "mov r1, #1             \n"
      "strb r1, [r0]          \n"
      " ldr r0, =0xE000ED08   \n" /* Use the NVIC offset register to locate the
                                     stack. */
      " ldr r0, [r0]          \n"
      " ldr r0, [r0]          \n"
      " msr msp, r0           \n" /* Set the msp back to the start of the stack.
                                   */
      " mov r0, #0            \n" /* Clear the bit that indicates the FPU is in
                                     use, see comment above. */
      " msr control, r0       \n"
      /* First-task launch must not be preempted by SysTick. SysTick was started
         in v_init, so the instant interrupts are enabled a pending tick would
         take PendSV BEFORE the svc below establishes this task's PSP; PendSV then
         saves context to PSP=0, writing 9 words down to 0xFFFFFFDC (bus fault on
         QEMU; silent corruption on Renode/hardware). Disable the SysTick
         interrupt and clear any pending PendSV here; SVCall_Handler re-enables
         SysTick once PSP is valid, at priority 0 where a tick cannot preempt. */
      " ldr r0, =0xE000E010   \n" /* SysTick CSR: stop the counter entirely    */
      " ldr r1, [r0]          \n"
      " bic r1, r1, #3        \n" /* clear ENABLE|TICKINT                       */
      " str r1, [r0]          \n"
      " ldr r0, =0xE000ED04   \n" /* ICSR: drop any ALREADY-pending exceptions */
      " ldr r1, =0x0A000000   \n" /* PENDSVCLR (bit27) | PENDSTCLR (bit25)     */
      " str r1, [r0]          \n"
      " dsb                   \n"
      " isb                   \n"
      " cpsie i               \n" /* Globally enable interrupts. */
      " cpsie f               \n"
      " dsb                   \n"
      "svc 0                  \n"
      " nop                   \n"
      " .ltorg                \n");
}

extern TCB *current_task;
extern void set_next_task(void);
#define TCB_SP_OFF ((int)offsetof(TCB, sp))

__attribute__((naked)) void PendSV_Handler(void) {
  __asm volatile(
      "   mrs r0, psp                         \n"
      "   isb                                 \n"
      "                                       \n"
      "   ldr r3, =current_task               \n" /* Get the location of the
                                                     current TCB. */
      "   ldr r2, [r3]                        \n"
      "                                       \n"
#ifdef _FPU_ENABLED
      "   tst r14, #0x10                      \n" /* Check if FPU was used. */
      "   it eq                               \n"
      "   vstmdbeq r0!, {s16-s31}             \n" /* Save FPU registers s16-s31.
                                                   */
#endif
      "                                       \n"
      "   stmdb r0!, {r4-r11,r14}            \n"  /* Save the core registers. */
      "   str r0, [r2]                        \n" /* Save the new top of stack
                                                     into the first member of
                                                     the TCB. */
      "                                       \n"
      // "   stmdb sp!, {r0, r3}                 \n"
      "   mov r0, %0                          \n"
      "   msr basepri, r0                     \n"
      "   dsb                                 \n"
      "   isb                                 \n"
      "   bl set_next_task                    \n"
#if VAIOS_MPU_STACK_GUARD || VAIOS_MPU_USER_SEPARATION
      /* The incoming task's MPU regions, inline: its pre-encoded RBAR/RASR
         pairs (TCB mpu_regs) in one load and one store to RBAR, RASR and their
         A1 alias, which program both regions; then its privilege into
         CONTROL.nPRIV; then a single barrier for both. r4-r7 are free: the
         outgoing task's are saved and the incoming one's are loaded below. */
      "   ldr r1, =current_task               \n"
      "   ldr r1, [r1]                        \n"
      "   addw r2, r1, %[regs]                \n"
#if VAIOS_TASK_MPU_REGIONS == 4
      "   ldmia r2, {r4-r11}                  \n"
      "   ldr r2, =0xE000ED9C                 \n" /* MPU_RBAR */
      "   stmia r2, {r4-r11}                  \n" /* RBAR RASR, A1, A2, A3 */
#elif VAIOS_TASK_MPU_REGIONS == 3
      "   ldmia r2, {r4-r9}                   \n"
      "   ldr r2, =0xE000ED9C                 \n" /* MPU_RBAR */
      "   stmia r2, {r4-r9}                   \n" /* RBAR RASR, A1, A2 */
#elif VAIOS_TASK_MPU_REGIONS == 2
      "   ldmia r2, {r4-r7}                   \n"
      "   ldr r2, =0xE000ED9C                 \n" /* MPU_RBAR */
      "   stmia r2, {r4-r7}                   \n" /* RBAR RASR RBAR_A1 RASR_A1 */
#else
      "   ldmia r2, {r4-r5}                   \n"
      "   ldr r2, =0xE000ED9C                 \n" /* MPU_RBAR */
      "   stmia r2, {r4-r5}                   \n" /* RBAR RASR */
#endif
#if VAIOS_MPU_USER_SEPARATION
      "   ldrb r4, [r1, %[priv]]              \n" /* TCB privileged */
      "   mrs r5, control                     \n"
      "   orr r5, r5, #1                      \n" /* nPRIV: unprivileged... */
      "   cmp r4, #0                          \n"
      "   it ne                               \n"
      "   bicne r5, r5, #1                    \n" /* ...unless privileged */
      "   msr control, r5                     \n"
#endif
      "   dsb                                 \n"
      "   isb                                 \n"
#endif
#if VAIOS_SYSCALL_SVC
      "   bl v_syscall_deliver_result         \n" /* deliver blocked syscall r0 */
#endif
      "   mov r0, #0                          \n"
      "   msr basepri, r0                     \n"
      "ldr r3, =current_task\n"
      "                                       \n"
      "   ldr r1, [r3]                        \n" /* The first item in
                                                     pxCurrentTCB is the task
                                                     top of stack. */
      "   ldr r0, [r1]                        \n"
      "                                       \n"
      "   ldmia r0!, {r4-r11,r14}            \n" /* Pop the core registers. */
      "                                       \n"
#ifdef _FPU_ENABLED
      "   tst r14, #0x10                      \n" /* Check if FPU was used. */
      "   it eq                               \n"
      "   vldmiaeq r0!, {s16-s31}             \n" /* Restore FPU registers
                                                     s16-s31. */
#endif
      "                                       \n"
      "                                       \n"
      "   msr psp, r0                         \n"
      "   isb                                 \n"
      "                                       \n"
      "                                       \n"
      "   bx lr                              \n"
      "                                       \n"
      "   .ltorg                              \n" ::"i"(
          MAX_SYSCALL_INTERRUPT_PRIORITY)
#if VAIOS_MPU_STACK_GUARD || VAIOS_MPU_USER_SEPARATION
      , [regs] "i"(offsetof(TCB, mpu_regs))
#endif
#if VAIOS_MPU_USER_SEPARATION
      , [priv] "i"(offsetof(TCB, privileged))
#endif
      : "r0", "r1", "r2", "r3");
}

/* SVCall_Handler. `svc 0` is the first-task launch trampoline (scheduler_start):
   it loads the first task's saved context and returns onto PSP. When
   VAIOS_SYSCALL_SVC is on, `svc 1` is a syscall: the number is the stacked r12,
   arguments are the stacked r0-r3, and the result is written back into the
   stacked r0 (see include/syscall.h, kernel/syscall.c). */
__attribute__((naked)) void SVCall_Handler(void) {
#if VAIOS_SYSCALL_SVC
  __asm volatile(
      /* Locate the exception frame: EXC_RETURN bit 2 selects PSP (1) vs MSP (0). */
      "   mrs r2, msp                     \n"
      "   tst lr, #4                      \n"
      "   beq 20f                         \n"
      "   mrs r2, psp                     \n"
      "20:                                \n"
      /* Frame = {r0,r1,r2,r3,r12,lr,pc,xpsr}. Read the svc immediate from the
         halfword just before the stacked PC (offset 24). 0 = launch, else svc. */
      "   ldr r1, [r2, #24]               \n"
      "   ldrb r1, [r1, #-2]              \n"
      "   cmp r1, #0                      \n"
      "   bne 30f                         \n"
      /* ---- svc 0: first-task launch (unchanged) ---- */
      "   ldr r3, =current_task           \n"
      "   ldr r1, [r3]                    \n"
      "   ldr r0, [r1]                    \n"
      "   ldmia r0!, {r4-r11,r14}        \n"
#ifdef _FPU_ENABLED
      "   tst r14, #0x10                  \n"
      "   it eq                           \n"
      "   vldmiaeq r0!, {s16-s31}         \n"
#endif
      "   msr psp, r0                     \n"
      "   ldr r0, =0xE000E010             \n" /* SysTick CSR: enable ENABLE|TICKINT */
      "   ldr r1, [r0]                    \n"
      "   orr r1, r1, #3                  \n"
      "   str r1, [r0]                    \n"
      "   isb                             \n"
      "   mov r0, #0                      \n"
      "   msr basepri, r0                 \n"
      "   bx r14                          \n"
      /* ---- svc 1: syscall dispatch. r0=number (stacked r12), r1=frame ptr ---- */
      "30:                                \n"
      "   ldr r0, [r2, #16]               \n"
      "   mov r1, r2                      \n"
      "   push {r2, lr}                   \n"
      "   bl v_syscall_dispatch           \n"
      "   pop {r2, lr}                    \n"
      "   str r0, [r2, #0]               \n" /* result -> stacked r0 */
      "   bx lr                           \n"
      "   .ltorg                          \n");
#else
  __asm volatile(
      "   ldr r3, =current_task           \n" /* Restore the context. */
      "   ldr r1, [r3]                    \n" /* Get the pxCurrentTCB address.
                                               */
      "   ldr r0, [r1]                    \n" /* The first item in pxCurrentTCB
                                                 is the task top of stack. */
      "   ldmia r0!, {r4-r11,r14}        \n"  /* Pop core registers. */
      "                                   \n"
#ifdef _FPU_ENABLED
      "   tst r14, #0x10                  \n" /* Check if FPU was used. */
      "   it eq                           \n"
      "   vldmiaeq r0!, {s16-s31}         \n" /* Restore FPU registers s16-s31.
                                               */
#endif
      "   msr psp, r0                     \n" /* Restore the task stack pointer.
                                               */
      /* PSP is now valid and we are in SVCall at priority 0 (un-preemptible).
         Re-enable the SysTick interrupt that scheduler_start disabled, so the
         first preemptive tick only arrives after we return into the first task
         with a good PSP. */
      "   ldr r0, =0xE000E010             \n" /* SysTick CSR */
      "   ldr r1, [r0]                    \n"
      "   orr r1, r1, #3                  \n" /* set ENABLE|TICKINT */
      "   str r1, [r0]                    \n"
      "   isb                             \n"
      "   mov r0, #0                      \n"
      "   msr basepri, r0                 \n"
      "   bx r14                          \n"
      "                                   \n"
      "   .ltorg                          \n");
#endif
}

// Task stack initialization
void init_task_stack(TCB *task) {
  // Align sp to 8 bytes
  uint32_t *sp = (uint32_t *)((uint32_t)(task->sp) & (~7UL));

  // --- Hardware Stack Frame ---
  sp--;
  *sp = INITIAL_XPSR;
  sp--;
  // Stacked PC: the Thumb state comes from INITIAL_XPSR's T bit, so the
  // entry address itself must be halfword-aligned. A C function pointer in
  // Thumb has bit[0] set; leaving it set makes the exception-return PC odd,
  // which is UNPREDICTABLE on v7-M (QEMU warns "return from interrupt with
  // misaligned PC" and may execute from the bad address). Mask it off.
  *sp = (uint32_t)task->entry & ~1UL;
  sp--;
  *sp = (uint32_t)TASK_EXIT; // Hardware LR (entered via BX, keeps its Thumb bit)

  // R12, R3, R2, R1
  sp -= 4;

  // R0 (argument)
  sp--;
  *sp = (uint32_t)task->arg;

  // --- Software Stack Frame ---
  // Save EXC_RETURN (r14)
  sp--;
  *sp = 0xfffffffd; // Initial EXC_RETURN: Basic frame (no FPU)

  // Save R4-R11
  sp -= 8;

  task->sp = sp;

#if VAIOS_MPU_STACK_GUARD || VAIOS_MPU_USER_SEPARATION
  // Pre-encode this task's regions, in mpu_regs order. An encoder that fails
  // (no MPU) leaves its pair encoding the region as disabled.
  uint32_t *r = task->mpu_regs;
#if VAIOS_MPU_USER_SEPARATION
  // RW-unprivileged over the block: the task reaches its own stack+heap only.
  (void)v_port_task_region_encode(task->mem_block, task->stack_size, r);
  r += 2;
#endif
#if VAIOS_MPU_STACK_GUARD
  // No-access guard at the stack base: a store past the bottom traps.
  (void)v_port_stack_guard_encode(task->mem_block, VAIOS_MPU_GUARD_SIZE, r);
  r += 2;
#endif
#if VAIOS_TASK_MMIO
  // No MMIO window until v_task_grant_mmio: region 6 disabled.
  (void)v_port_mmio_region_encode(NULL, 0, r);
  r += 2;
#endif
#if VAIOS_UPIPE
  // No pipe yet: region 5 disabled (v_upipe_create fills this pair).
  (void)v_port_upipe_region_encode(NULL, 0, r);
#endif
#endif
}

// No-op: the Cortex-M initial frame lives inside the task's mem_block, so it is
// released when the GC frees mem_block — nothing separate to free.
void v_port_free_task_stack(TCB *task) { (void)task; }

// Apply the running task's MPU region set — the context-switch fast path, called
// from PendSV/ISR switch after set_next_task updates current_task.
void v_port_apply_current_mpu(void) {
#if VAIOS_MPU_STACK_GUARD || VAIOS_MPU_USER_SEPARATION
  extern TCB *current_task;
  TCB *t = current_task;
  if (!t)
    return;
  // The C form of PendSV's burst (see there), for load_next_task_from_isr.
  // Each pair carries its region number in RBAR, so order is irrelevant; the
  // guard (region 7) wins on overlap with the block region (region 4).
  v_port_mpu_apply(t->mpu_regs, VAIOS_TASK_MPU_REGIONS);
#if VAIOS_MPU_USER_SEPARATION
  // Set thread-mode privilege (CONTROL.nPRIV, bit 0) for the incoming task.
  // Written here in handler mode; it takes effect on exception return to thread.
  // Handler mode itself is privileged regardless, so the rest of the switch is
  // unaffected. Ordered after the MPU program so the region set and privilege
  // change land together.
  uint32_t control;
  __asm volatile("mrs %0, control" : "=r"(control));
  if (t->privileged)
    control &= ~1u;
  else
    control |= 1u;
  __asm volatile("msr control, %0" ::"r"(control) : "memory");
  __asm volatile("isb");
#endif
#endif
}

void load_next_task_from_isr(void) {
  __asm volatile("   mov r0, %0                          \n"
                 "   msr basepri, r0                     \n"
                 "   dsb                                 \n"
                 "   isb                                 \n"
                 "   bl set_next_task                    \n"
                 "   bl v_port_apply_current_mpu         \n"
                 "   mov r0, #0                          \n"
                 "   msr basepri, r0                     \n" ::"i"(
                     MAX_SYSCALL_INTERRUPT_PRIORITY)
                 : "r0");
}
