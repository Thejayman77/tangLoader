#pragma once
#include "sdplan.h"

typedef bool (*sector_fetch)(uint32_t lba,uint8_t data[512]);
typedef enum { REGION_IO, REGION_GPT, REGION_SIGNATURE, REGION_DATA, REGION_BLANK } region_result;
region_result sd_edges(const sd_snapshot *s,sector_fetch fetch,unsigned width);
bool sd_signature(const uint8_t *);
/* Original is the validated, stored pre-create snapshot. Restore needs explicit
 * consent and refuses plausible foreign tables. */
sd_outcome sd_restore(const sd_snapshot *original,const sd_backend *backend);

typedef enum { MBR_CREATE, MBR_RESTORE } mbr_action;
typedef struct {
    sd_outcome result;
    region_result scan;
    bool mounted,stale;
} mbr_status;
/* Create requires a confirmed pre-change snapshot. Restore can pass NULL to
 * use the persisted snapshot. Both require the verified off-card copy.
 * No UI calls this entry point in the review build. */
struct sd_ticket;
mbr_status mbr_execute(mbr_action action,const sd_snapshot *approved,
                       const uint8_t off_card[512],bool accept_data,
                       const struct sd_ticket *ticket,bool restore_confirmed);
bool sd_gpt_clear(const sd_snapshot *s,sector_fetch fetch);

struct sd_ticket {
    sd_snapshot approved;
    region_result scan;
    bool archive_verified;
    const struct archive *proof;
};
