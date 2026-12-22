// Called while held under the exclusive launch lock. Hash, body CRC and
// length all belong to the current stream. No reuse across launches.
static bool stream_proof(const struct extent *e,uint32_t size,bool checking,bool install,check_image *p)
{
    uint8_t body[4];
    *p=(check_image){.base=e->base,.count=e->count,.length=size};
    if(shell_creg_r8(0xb1b)!=1 || shell_creg_r8(0xb1a)!=1 ||
       !shell_creg_read(0xb80,p->digest,32) || !shell_creg_read(0xb1c,body,4) ||
       shell_creg_r8(0xb1a)!=1 || shell_creg_r8(0xb1b)!=1)return false;
    for(int i=3;i>=0;i--)p->body=(p->body<<8)|body[i];
    return install?pin_INSTALL(p):checking?check_expected(p):pin_TLRW(p);
}
