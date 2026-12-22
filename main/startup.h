#pragma once
#include <stdbool.h>
#include <stdatomic.h>

/* Written once during boot, except for the menu progress counters. Diagnostics
 * must work even when the menu never runs or holds its own mutex. */
typedef struct {
    atomic_bool menu_created, web_ready, link_ready, storage_ready;
    atomic_uint free_before_menu, largest_before_menu, polls, completed;
    _Atomic(const char *) stage;
} startup_t;

extern startup_t startup;

static inline bool startup_healthy(const startup_t *s)
{
    return s->storage_ready && s->web_ready && s->link_ready && s->menu_created && s->completed != 0;
}
