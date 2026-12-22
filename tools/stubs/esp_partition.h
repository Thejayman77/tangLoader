#pragma once
#include "nvs.h"
#include <stdbool.h>
typedef struct { size_t size; int subtype; bool encrypted; } esp_partition_t;
enum { ESP_PARTITION_TYPE_DATA=1, ESP_PARTITION_SUBTYPE_ANY=255, ESP_PARTITION_SUBTYPE_DATA_SPIFFS=130 };
const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label);
esp_err_t esp_partition_read(const esp_partition_t *, size_t, void *, size_t);
