/* host test stub (tools/storage_test.c): one thread, no locking */
#pragma once
typedef void *SemaphoreHandle_t;
#define portMAX_DELAY 0
#define xSemaphoreCreateMutex() ((SemaphoreHandle_t)0)
#define xSemaphoreTake(m, t) ((void)(m), (void)(t), 1)
#define xSemaphoreGive(m) ((void)(m), 1)
