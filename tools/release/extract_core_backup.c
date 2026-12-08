/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 JSJ Designs LLC
 * Read a core file from an offline S3 LittleFS partition backup.
 * Build with the pinned littlefs sources and -DLFS_READONLY. Never formats.
 * Usage: extract_core_backup partition.bin /04.tlc NEW_OUTPUT.tlc
 */
#ifndef LFS_READONLY
#error "Build with -DLFS_READONLY to prohibit filesystem writes"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include "lfs.h"
static int read_block(const struct lfs_config *c, lfs_block_t block,
                      lfs_off_t off, void *buffer, lfs_size_t size)
{
    FILE *f=c->context;
    if (block >= c->block_count || off > c->block_size || size > c->block_size-off)
        return LFS_ERR_IO;
    if (fseek(f, (long)block*c->block_size+off, SEEK_SET)) return LFS_ERR_IO;
    return fread(buffer,1,size,f)==size ? 0 : LFS_ERR_IO;
}
int main(int argc, char **argv)
{
    if (argc!=4) { fprintf(stderr,"usage: %s partition.bin /NN.tlc NEW_OUTPUT.tlc\n",argv[0]);return 2; }
    FILE *image=fopen(argv[1],"rb"); if (!image) {perror("input");return 1;}
    if (fseek(image,0,SEEK_END)) return 1;
    long size=ftell(image);
    if (size<=0 || size%4096) {fprintf(stderr,"not a 4096-byte-block partition\n");return 1;}
    struct lfs_config cfg={.context=image,.read=read_block,.read_size=128,
        .prog_size=256,.block_size=4096,.block_count=(lfs_size_t)(size/4096),
        .cache_size=512,.lookahead_size=128,.block_cycles=512};
    lfs_t fs;int rc=lfs_mount(&fs,&cfg);
    if (rc) {fprintf(stderr,"read-only mount failed: %d\n",rc);fclose(image);return 1;}
    lfs_file_t file;
    rc=lfs_file_open(&fs,&file,argv[2],LFS_O_RDONLY);
    if (rc) {fprintf(stderr,"open failed: %d\n",rc);lfs_unmount(&fs);fclose(image);return 1;}
    int fd=open(argv[3],O_WRONLY|O_CREAT|O_EXCL,0600);
    if (fd<0) {perror("new output");lfs_file_close(&fs,&file);lfs_unmount(&fs);fclose(image);return 1;}
    unsigned char buf[4096];long total=0;int failed=0;
    for (;;) {
        lfs_ssize_t n=lfs_file_read(&fs,&file,buf,sizeof buf);
        if (n<0) {failed=1;break;}
        if (!n) break;
        ssize_t done=0;
        while (done<n) {ssize_t w=write(fd,buf+done,(size_t)(n-done));if(w<=0){failed=1;break;}done+=w;}
        if(failed)break;
        total+=n;
    }
    if (close(fd)) failed=1;
    lfs_file_close(&fs,&file);lfs_unmount(&fs);fclose(image);
    if(failed){unlink(argv[3]);fprintf(stderr,"extract failed\n");return 1;}
    printf("Extracted %ld bytes (offline, read-only).\n",total);return 0;
}
