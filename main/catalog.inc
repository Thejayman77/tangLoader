#define DOS_MENU
#include "dos_catalog.h"
static dos_list *games;
typedef struct { char *data; size_t used; } dos_text;
static bool append_dos(void *ctx,const uint8_t *data,size_t len)
{
    dos_text *t=ctx;
    if(len>DOS_BYTES-t->used || memchr(data,0,len))return false;
    memcpy(t->data+t->used,data,len);
    t->used+=len;
    t->data[t->used]=0;
    return true;
}
static dos_list *read_dos(void)
{
    char msg[100];
    dos_text t={.data=heap_caps_calloc(1,DOS_BYTES+1,MALLOC_CAP_SPIRAM)};
    dos_list *next=heap_caps_calloc(1,sizeof *next,MALLOC_CAP_SPIRAM);
    if(!next || !t.data || !rominfo_file_read("0:/ROMS/INFO/DOS.TSV",append_dos,&t,msg,sizeof msg) ||
       !parse_dos(t.data,next)){
        free(next);
        next=NULL;
    }
    free(t.data);
    return next;
}
