#pragma once
#include <stdbool.h>
#include <stdint.h>
void lease_boot(bool mounted);
bool lease_active(void);
bool lease_attachable(void);
bool lease_dirty(void);
bool lease_web_begin(void);
void lease_web_end(void);
bool lease_arm(const uint8_t cid[16],const uint8_t token[16],uint32_t menu_crc);
bool lease_clean(void);
bool lease_force(void);
bool lease_forcing(void);
void lease_end_turn(void);
bool lease_take_force(void);

bool lease_match(const uint8_t cid[16],const uint8_t *token);
uint32_t lease_menu_crc(void);
bool lease_resume(void);
bool lease_lost(void);
bool session_stage(const uint8_t cid[16]);
bool session_menu(int id);
bool session_confirm_release(void);
bool session_recover(unsigned core, int *flags, bool handoff);
bool session_blank(void);

typedef struct {
    uint32_t base, count, length, body;
    uint8_t digest[32];
} check_image;
bool check_expected(const check_image *image);
bool lease_start_check(const uint8_t cid[16],const uint8_t token[16],uint32_t crc,
                       const check_image *image,uint8_t generation);
bool lease_checking(void);
int lease_next_check(void);
int lease_last_code(void);
bool lease_finish_check(int gen,int code);
bool session_check_stage(const uint8_t cid[16],const check_image *proof);
void silent_sample(bool missing,unsigned now);
unsigned silent_offer(unsigned now);
bool silent_confirm(unsigned n,unsigned now);
bool lease_manual(uint8_t tag[16],bool confirm,int *code);

bool pin_TLRW(const check_image *p);

bool lease_installer(void);
bool lease_install(const uint8_t cid[16],const uint8_t token[16],uint32_t crc,const check_image *proof);
bool pin_INSTALL(const check_image *p);
