#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Controllers screen, shared by the main menu and the in-game menu: which
 * player each device is, pad set-up (a table of functions: learn one row or
 * all of them; saved per model), and the core's turbo rate (in game). The host draws rows 0..top-1
 * and hands over input; everything runs inside an ops session. */
enum { PA_BODY, PA_SEL, PA_HEAD, PA_HELP, PA_MSG };
typedef void (*pads_put_fn)(int row, int col, const char *text, int attr, int width);

void pads_open(bool in_game);
void pads_close(void);
bool pads_is_open(void);
/* one poll: held pad bits and presses latched since the last poll (pad word
 * bits, docs/USB.md). Returns true when the screen changed. */
bool pads_service(uint16_t held, uint16_t pressed, int64_t now_us);
void pads_render(pads_put_fn put, int cols, int rows, int top);
