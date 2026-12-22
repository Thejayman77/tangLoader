#pragma once
#include <stdint.h>
#include <string.h>
#include <stdbool.h>
enum { DOS_UNKNOWN=0, DOS_NATIVE=1, DOS_FOREIGN=2, DOS_EXTENDER=3, DOS_IO=4 };
// The relocation table of an ordinary MZ image can occupy offset 0x3c.
// A plausible new-header offset must point inside this file.
typedef bool (*dos_reader)(void *,uint32_t,uint8_t *,unsigned);
static int dos_format(dos_reader read_at,void *ctx,uint32_t size,bool com,uint8_t *head)
{
    if(!size)return DOS_UNKNOWN;
    unsigned n=size<1024?size:1024;
    if(!read_at(ctx,0,head,n))return DOS_IO;
    if(n<2 || (memcmp(head,"MZ",2) && memcmp(head,"ZM",2)))
        return com && size<=0xff00 ? DOS_NATIVE:DOS_UNKNOWN;
    if(n<28)return DOS_UNKNOWN;
    if(n>=64){
        uint32_t at=head[60]|(uint32_t)head[61]<<8|(uint32_t)head[62]<<16|(uint32_t)head[63]<<24;
        if(at>=64 && at<=size-4){
            uint8_t sig[4];
            if(at<=n-4)memcpy(sig,head+at,4);
            else if(!read_at(ctx,at,sig,4))return DOS_IO;
            if(!memcmp(sig,"PE\0\0",4)||!memcmp(sig,"NE",2)||!memcmp(sig,"LX",2))return DOS_FOREIGN;
            if(!memcmp(sig,"LE",2))return DOS_EXTENDER;
        }
    }
    for(unsigned i=0;i+6<=n;i++)if(!memcmp(head+i,"DOS/4G",6))return DOS_EXTENDER;
    unsigned pages=head[4]+256u*head[5], last=head[2]+256u*head[3];
    unsigned header=(head[8]+256u*head[9])*16u;
    if(!pages || last>=512)return DOS_UNKNOWN;
    unsigned len=(pages-1)*512u+(last?last:512);
    return header>=28 && header<len && len<=size ? DOS_NATIVE:DOS_UNKNOWN;
}
