#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#ifndef BACKUP_ROOT
#define BACKUP_ROOT "/cores"
#endif

/* Caller holds the ops lock. Only this feature owns these two names. */
static bool matches_backup(int fd,const sd_snapshot *s)
{
    uint8_t copy[513];
    bool equal=read(fd,copy,sizeof copy)==512 && !memcmp(s->mbr,copy,512);
    return close(fd)==0 && equal;
}

static void backup_name(char *path,const sd_snapshot *s)
{
    int pos=snprintf(path,(sizeof(BACKUP_ROOT)+50),"%s/mbr-",BACKUP_ROOT);
    for(int i=0;i<16;i++) pos+=snprintf(path+pos,(sizeof(BACKUP_ROOT)+50)-pos,"%02x",s->cid[i]);
    strcpy(path+pos,".bin");
}

static bool preserve(const sd_snapshot *s)
{
    char path[sizeof(BACKUP_ROOT)+50], tmp[sizeof path];
    backup_name(path,s);
    size_t pos=strlen(path)-4;
    strcpy(tmp,path);
    strcpy(tmp+pos,".tmp");
    if(unlink(tmp) && errno!=ENOENT) return false;
    int fd=open(path,O_RDONLY);
    if(fd>=0) return matches_backup(fd,s);
    if(errno!=ENOENT) return false;
    fd=open(tmp,O_WRONLY|O_CREAT|O_EXCL,0600);
    if(fd<0) return false;
    bool ok=write(fd,s->mbr,512)==512 && fsync(fd)==0;
    if(close(fd) || !ok) goto failed;
    fd=open(tmp,O_RDONLY);
    if(fd<0 || !matches_backup(fd,s) || rename(tmp,path)) goto failed;
    fd=open(path,O_RDONLY);
    return fd>=0 && matches_backup(fd,s);
failed:
    unlink(tmp);
    return false;
}
