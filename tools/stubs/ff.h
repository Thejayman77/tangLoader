/* host test stub (tools/sysrom_test.c) */
#pragma once
/* a tiny in-memory FatFs: enough for rominfo's folder walk */
#include <stdint.h>
typedef unsigned int UINT; typedef uint32_t FSIZE_t; typedef uint32_t DWORD; typedef uint8_t BYTE;
typedef enum { FR_OK = 0, FR_DISK_ERR, FR_INT_ERR, FR_NOT_READY, FR_NO_FILE, FR_NO_PATH, FR_INVALID_NAME, FR_DENIED, FR_EXIST, FR_NO_FILESYSTEM } FRESULT;
#define AM_RDO 0x01
#define AM_HID 0x02
#define AM_SYS 0x04
#define AM_DIR 0x10
#define FA_READ 0x01
#define FA_WRITE 0x02
#define FA_CREATE_NEW 0x04
#define f_tell(f) ((FSIZE_t)0)
#define FA_CREATE_ALWAYS 0x08
typedef struct { DWORD csize, database; } FATFS;
typedef struct { int at; char path[260]; } FF_DIR;
typedef struct { DWORD fsize; BYTE fattrib; char fname[256]; } FILINFO;
typedef struct { DWORD *cltbl; } FIL;
#define CREATE_LINKMAP ((FSIZE_t)0xFFFFFFFF)
FRESULT f_mount(FATFS *fs, const char *path, BYTE opt);
FRESULT f_opendir(FF_DIR *d, const char *path);
FRESULT f_readdir(FF_DIR *d, FILINFO *fi);
FRESULT f_closedir(FF_DIR *d);
FRESULT f_open(FIL *f, const char *p, BYTE m);
FRESULT f_close(FIL *f);
FRESULT f_read(FIL *f, void *b, UINT n, UINT *got);
FRESULT f_write(FIL *f, const void *b, UINT n, UINT *w);
FRESULT f_lseek(FIL *f, FSIZE_t o);
FRESULT f_mkdir(const char *p);
FRESULT f_rename(const char *a, const char *b);
FRESULT f_unlink(const char *p);
FRESULT f_stat(const char *p, FILINFO *fi);
#define f_size(f) ((FSIZE_t)0)
