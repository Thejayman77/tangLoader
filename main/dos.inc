#include "dos_format.h"
// The existing card session owns FatFs, including during a directory walk.
static bool read_dos_bytes(void *ctx,uint32_t offset,uint8_t *buf,unsigned count)
{
    FIL *f=ctx;
    UINT got=0;
    return (f_tell(f)==offset || f_lseek(f,offset)==FR_OK) &&
        f_read(f,buf,count,&got)==FR_OK && got==count;
}
int dos_binary(const char *path)
{
    const char *ext=strrchr(path,'.');
    if(!ext || (strcasecmp(ext,".COM") && strcasecmp(ext,".EXE")))return DOS_UNKNOWN;
    uint8_t *head=heap_caps_malloc(1024,MALLOC_CAP_SPIRAM);
    if(!head)return DOS_IO;
    int result=DOS_IO;
    if(f_open(&s_f,path,FA_READ)==FR_OK){
        result=dos_format(read_dos_bytes,&s_f,f_size(&s_f),!strcasecmp(ext,".COM"),head);
        if(f_close(&s_f)!=FR_OK)result=DOS_IO;
    }
    free(head);
    return result;
}
#include "dos_catalog.h"
#include "dos_guest.h"
#define REQ "0:/TL91.REQ"
#define COM "0:/TL91.COM"
static bool read_exact(const char *path, void *buf, UINT len)
{
    if(f_open(&s_f,path,FA_READ)!=FR_OK) return false;
    UINT got=0;
    bool ok=f_size(&s_f)==len && f_read(&s_f,buf,len,&got)==FR_OK && got==len;
    return f_close(&s_f)==FR_OK && ok;
}
static bool dos_write(const char *path, const void *data, UINT len, BYTE mode)
{
    if(f_open(&s_f,path,FA_WRITE|mode)!=FR_OK) return false;
    UINT wr=0;
    bool ok=f_write(&s_f,data,len,&wr)==FR_OK && wr==len;
    return f_close(&s_f)==FR_OK && ok;
}
static bool matches_guest(const uint8_t *bytes,UINT len)
{
    uint8_t *copy=heap_caps_malloc(len,MALLOC_CAP_SPIRAM);
    if(!copy)return false;
    bool ok=read_exact(COM,copy,len) && !memcmp(copy,bytes,len);
    free(copy);
    return ok;
}
static bool dos_helper(void)
{
    return matches_guest(guest,sizeof guest);
}
static bool clear_request(void)
{
    static FILINFO fi;
    FRESULT r=f_stat(REQ,&fi);
    if(r==FR_NO_FILE)return true;
    uint8_t b[198];
    if(r!=FR_OK || fi.fsize!=sizeof b || !read_exact(REQ,b,fi.fsize))return false;
    if(memcmp(b,"TL93",4))return false;
    return f_unlink(REQ)==FR_OK;
}
static void make_ticket(uint8_t ticket[198],const char *path,const char *args)
{
    memset(ticket,0,198);
    memcpy(ticket,"TL93",4);
    char *exe=(char *)ticket+68,*dir=(char *)ticket+4;
    strcpy(exe,"C:\\GAMES\\");
    strcat(exe,path);
    for(char *s=exe;*s;s++)if(*s=='/')*s='\\';
    memcpy(dir,exe,strrchr(exe,'\\')-exe);
    size_t len=strlen(args);
    if(len){
        ticket[132]=len+1;
        ticket[133]=' ';
        memcpy(ticket+134,args,len);
    }
    ticket[133+ticket[132]]=13;
}
bool dos_prepare(const char *path,const char *args,char *msg,size_t n)
{
    if(path && (!dos_path(path)||!dos_args(args)))return false;
    if(!card_begin_for(OPS_WEB_WRITE,msg,n))return false;
    char vol[3]="";
    bool ok=shell_version()>=4 && mount(REQ,vol);
    if(ok){
        card_write_enable(true);
        ok=clear_request();
        if(ok && path){
            char file[68];
            snprintf(file,sizeof file,"0:/GAMES/%s",path);
            static FILINFO fi;
            uint8_t ticket[198],verify[198];
            ok=f_stat(file,&fi)==FR_OK && !(fi.fattrib&AM_DIR) && fi.fsize && dos_binary(file)==DOS_NATIVE && dos_helper();
            if(ok){
                make_ticket(ticket,path,args);
                ok=dos_write(REQ,ticket,sizeof ticket,FA_CREATE_NEW) &&
                   read_exact(REQ,verify,sizeof verify) && !memcmp(ticket,verify,sizeof ticket);
            }
        }
        card_write_enable(false);
    }
    if(vol[0])f_mount(NULL,vol,0);
    card_end();
    if(!ok)snprintf(msg,n,"Check native DOS program, TL91.COM and SD card.");
    return ok;
}

#define AUTO "0:/FDAUTO.BAT"
static const char hook[]="IF EXIST C:\\TL91.REQ C:\\TL91.COM\r\n";
static bool installed_on_card(void)
{

    char line[sizeof hook-1];
    UINT got=0;
    if(f_open(&s_f,AUTO,FA_READ)!=FR_OK) return false;
    bool ok=f_size(&s_f)>=sizeof line && f_lseek(&s_f,f_size(&s_f)-sizeof line)==FR_OK &&
            f_read(&s_f,line,sizeof line,&got)==FR_OK && got==sizeof line &&
            !memcmp(line,hook,sizeof line);
    if(f_close(&s_f)!=FR_OK || !ok) return false;
    return matches_guest(guest,sizeof guest);
}
bool dos_installed(void)
{
    char msg[96],vol[3]="";
    if(!card_begin(msg,sizeof msg)) return false;
    bool ready=mount(AUTO,vol) && installed_on_card();
    if(vol[0]) f_mount(NULL,vol,0);
    card_end();
    return ready;
}
