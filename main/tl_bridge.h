#pragma once
void tl_launch_set(const char *id);
#include <stdbool.h>
bool tl_launch_finished(void);
extern bool fast55;
bool tl_bridge_poll(bool local);
void tl_bridge_stop(void);
