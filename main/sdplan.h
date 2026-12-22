#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

enum { SD_LINUX_LENGTH = 33554432, SD_SLOT = 478 };
typedef struct {
    uint32_t sectors;
    uint8_t cid[16], mbr[512], boot[512];
} sd_snapshot;
typedef struct {
    uint32_t start[4], length[4], proposed, free_sectors;
    uint8_t type[4];
    bool valid, eligible, installed;
    const char *message;
} sd_layout;
sd_layout sd_plan(const sd_snapshot *s);
bool sd_propose(const sd_snapshot *s, uint8_t result[512]);
typedef struct {
    bool (*snapshot)(sd_snapshot *);
    bool (*backup)(const sd_snapshot *);
    bool (*commit)(const uint8_t *);
} sd_backend;
typedef enum { SD_NO_CHANGE, SD_UNKNOWN, SD_VERIFIED } sd_outcome;
sd_outcome sd_create(const sd_snapshot *preview,const sd_backend *backend);
bool sd_dos(const sd_snapshot *);
