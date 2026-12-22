/* host test stub (tools/link_test.c): tasks are not run; the test calls worker_step() */
#pragma once
#include <stdint.h>
typedef void *TaskHandle_t;
typedef enum { eSetBits } eNotifyAction;
static inline void vTaskDelay(int t) { (void)t; }
static inline void vTaskDelete(void *t) { (void)t; }
static inline int xTaskCreate(void (*f)(void *), const char *n, int s, void *a, int p, TaskHandle_t *h)
{ (void)f; (void)n; (void)s; (void)a; (void)p; if (h) *h = (TaskHandle_t)1; return 1; }
extern uint32_t test_notified;
static inline int xTaskNotify(TaskHandle_t t, uint32_t bits, eNotifyAction a) { (void)t; (void)a; test_notified |= bits; return 1; }
static inline int xTaskNotifyWait(uint32_t a, uint32_t b, uint32_t *bits, int t) { (void)a; (void)b; (void)t; *bits = test_notified; test_notified = 0; return 1; }
