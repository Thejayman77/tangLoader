#pragma once
// Relative to C:\GAMES. Only short path components, no shell or drive changes.
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
enum { DOS_MAX=512, DOS_BYTES=131072 };
typedef struct { char path[55], args[65]; } dos_target;
static bool dos_path(const char *p)
{
    if(!p || strlen(p)>=55) return false;
    for(;;){
        size_t n=strspn(p,"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-~");
        if(!n || n>8) return false;
        p+=n;
        if(*p!='/') return !strcmp(p,".EXE") || !strcmp(p,".COM");
        p++;
    }
}
static bool dos_args(const char *p)
{
    return strlen(p)<=63 && strspn(p,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_ /.,:+-=~")==strlen(p);
}
#ifdef DOS_MENU
typedef struct { int count; app_entry entries[DOS_MAX+1]; dos_target targets[DOS_MAX+1]; } dos_list;
static bool parse_dos(char *text,dos_list *out)
{
    if(strncmp(text,"TLDOS1\n",7)) return false;
    out->count=1;
    out->entries[0]=dos_apps.entries[0];
    char *p=text+7;
    while(*p){
        if(out->count>DOS_MAX) return false;
        char *end=strchr(p,'\n');
        if(!end)return false;
        *end=0;
        app_entry *e=out->entries+out->count;
        dos_target *t=out->targets+out->count;
        char *fields[]={e->id,e->title,e->hint,e->category,t->path,t->args};
        for(int i=0;i<6;i++){
            char *tab=strchr(p,'\t');
            if((tab!=NULL)!=(i<5)) return false;
            if(tab)*tab=0;
            if((!*p && i!=5)||strlen(p)>(i==0?7:i<4?21:i==4?54:64)) return false;
            for(char *q=p;*q;q++)if(*q<' '||(unsigned char)*q>126)return false;
            strcpy(fields[i],p);
            if(tab)p=tab+1;
        }
        if(e->id[0]<'a'||e->id[0]>'z'||strspn(e->id,"abcdefghijklmnopqrstuvwxyz0123456789")!=strlen(e->id)||
           !strcmp(e->id,"shell")||!dos_path(t->path)||!dos_args(t->args)) return false;
        for(int j=1;j<out->count;j++)if(!strcmp(out->entries[j].id,e->id)) return false;
        out->count++;
        p=end+1;
    }
    return true;
}
#endif
