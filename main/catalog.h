#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// Row zero always boots the shell. No path, argument or executable in this file.
typedef struct { char id[8], title[22], hint[22], category[22]; } app_entry;
enum { APP_MAX=32 };
typedef struct { int count; app_entry entries[APP_MAX]; } app_list;
static const app_list default_apps = {3,{
    {"","Start Linux","Command prompt","System"},
    {"web","Web Browser","Browse text pages","Internet"},
    {"fm","Tang Files","Explore files","Utilities"}
}};

static bool parse_apps(char *text, app_list *out)
{
    *out=default_apps;
    out->count=1;
    if (strncmp(text,"TLAPPS1\n",8)) return false;
    char *line=text+8;
    while (*line) {
        char *end=strchr(line,'\n');
        if (!end || out->count>=APP_MAX) return false;
        *end=0;
        char *part=line;
        app_entry *app=&out->entries[out->count];
        char *fields[]={app->id,app->title,app->hint,app->category};
        for (int i=0;i<4;i++) {
            char *tab=strchr(part,'\t');
            if ((tab!=NULL)!=(i<3)) return false;
            if (tab) *tab=0;
            if (!*part || strlen(part)>=(i?sizeof app->title:sizeof app->id)) return false;
            for (char *s=part;*s;s++) {
                if (*s<' ' || (unsigned char)*s>126) return false;
                if (!i && !(*s>='a' && *s<='z') && !(s>part && *s>='0' && *s<='9')) return false;
            }
            memcpy(fields[i],part,strlen(part)+1);
            if (tab) part=tab+1;
        }
        for (int j=1;j<out->count;j++)
            if (!strcmp(out->entries[j].id,app->id)) return false;
        out->count++;
        line=end+1;
    }
    return out->count>1;
}
