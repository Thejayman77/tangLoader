#pragma once
#include "sdplan.h"
typedef struct archive archive;
typedef bool (*meta_read)(uint32_t,uint8_t *);
typedef bool (*meta_sink)(void *,const void *,size_t);
typedef bool (*meta_write)(uint32_t,const uint8_t *);
archive *meta_build(const sd_snapshot *,meta_read);
bool meta_send(const archive *,meta_sink,void *);
void meta_free(archive *);
size_t meta_size(const archive *);
bool meta_match(const archive *,size_t offset,const uint8_t *,size_t);
bool meta_restore(const archive *,const sd_snapshot *,meta_read,meta_write);

void tool_clear(void);
bool tool_matches(const archive *);
bool tool_backup(meta_sink,void *);
bool tool_eligible(void);
bool tool_verified(const archive *);
const char *tool_repair(archive *);
const char *tool_scan(unsigned,unsigned *);
bool tool_nonzero(void);
const char *tool_apply(bool,bool,const uint8_t original[512],const archive *);
typedef bool (*meta_source)(void *,uint8_t *,size_t);
archive *meta_import(meta_source,void *,size_t);
bool meta_hash(const archive *,uint8_t out[32]);
bool meta_fresh(const archive *,meta_read);

enum phase { IDLE, RUNNING, VERIFIED, REFUSED, UNKNOWN };
enum phase tool_outcome(void);
bool tool_mount_failed(void);
void edge_report(char *out,size_t n);
