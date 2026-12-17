#include "vaios.h"
#include "utils.h"
#include "task.h"
#include "memory.h"

static void beat(void *arg) {
  (void)arg;
  for (;;)
    v_log(LOG_INFO, "consumer app heartbeat");
}

int main(void) {
  vaios_init_config_t cfg = {.internal_clock_setup = 1,
                             .internal_sd_card_setup = 0};
  v_init(&cfg);
  v_heap_memory_init();
  scheduler_init();
  task_create(beat, 0, 1024, 1);
  scheduler_start();
  for (;;)
    ;
}
