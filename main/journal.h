#pragma once
#include "sdplan.h"
enum card_action { CREATE_LINUX=1, RESTORE_MBR, REPAIR_DOS };
void journal_boot(bool mounted);
bool journal_pending(void);
unsigned journal_id(void);
unsigned journal_action(void);
void journal_start(unsigned id,unsigned action);
bool journal_arm(const sd_snapshot *s,const uint8_t target[512]);
bool journal_recoverable(const sd_snapshot *s);
bool journal_finish(bool verified);
bool journal_inspect(const sd_snapshot *s);
bool journal_uncertain(void);
