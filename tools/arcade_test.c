/* Host test of main/arcade.c (arcade sets from MAME zips; tangCade
 * docs/LOADING.md): the AS1 set-list parser and the zip reader, with zips
 * built here by zlib. arc_inflate is zlib's here (the S3's, main/arcinf.c,
 * uses the ROM's tinfl and is exercised on the board).
 *   cc -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -I tools/stubs -I main \
 *      tools/arcade_test.c main/arcade.c -lz -o /tmp/arcade_test && /tmp/arcade_test [pacman.zip]
 * With a zip (a user-supplied pacman.zip; never copied into this repo) it also extracts
 * Pac-Man's set from it and checks every file's CRC.
 * Cases:
 * - the parser: Pac-Man's list; NUL and end-of-range termination; every
 *   broken rule refused with its line (or 0 for a rule over the whole list).
 * - the library: the core that runs a zip (rank, then lowest id; case;
 *   device zips and other files claimed by nobody); a kept list's set
 *   compared with the running core's (each kind of change seen; a
 *   reordered list with the set unchanged is the same).
 * - zips: deflate and stored members; a file in another zip; missing, wrong
 *   size, wrong CRC (named); a damaged member (CRC); more and less output
 *   than the directory says; unsupported compression; encryption; zip64;
 *   split; truncated and garbage files; a comment after the directory; a
 *   member in a folder. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "arcade.h"
#include "esp_rom_crc.h"

uint32_t esp_rom_crc32_le(uint32_t c, const uint8_t *b, size_t n) { return (uint32_t)crc32(c, b, (uInt)n); }

static int fails;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            fails++;                                                                                                   \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

/* ---- memory sources ---- */
typedef struct {
    uint8_t *d;
    uint32_t n;
} mem_t;
static bool mem_read(void *ctx, uint32_t off, void *dst, uint32_t n)
{
    mem_t *m = ctx;
    if (off > m->n || n > m->n - off) return false;
    memcpy(dst, m->d + off, n);
    return true;
}
static arc_src_t src_of(mem_t *m) { return (arc_src_t){m, m->n, mem_read, m->d != NULL}; } /* {NULL, 0}: not found */

/* zlib's raw inflate, with the S3's rules: exactly size bytes */
int arc_inflate(const arc_src_t *s, uint32_t off, uint32_t csize, uint8_t *out, uint32_t size)
{
    uint8_t *in = malloc(csize ? csize : 1);
    if (!s->read(s->ctx, off, in, csize)) return free(in), ARC_INF_READ;
    z_stream z = {0};
    inflateInit2(&z, -15);
    z.next_in = in, z.avail_in = csize;
    z.next_out = out, z.avail_out = size;
    int r = inflate(&z, Z_FINISH);
    int res;
    if (r == Z_STREAM_END) res = z.total_out == size ? ARC_INF_OK : ARC_INF_SHORT;
    else if (r == Z_BUF_ERROR && z.avail_out == 0) {
        uint8_t one;
        z.next_out = &one, z.avail_out = 1;
        r = inflate(&z, Z_FINISH);
        res = (r == Z_STREAM_END || r == Z_OK || r == Z_BUF_ERROR) && z.avail_out == 0 ? ARC_INF_LONG : ARC_INF_DAMAGED;
    } else
        res = ARC_INF_DAMAGED;
    inflateEnd(&z);
    free(in);
    return res;
}

/* ---- building zips ---- */
typedef struct {
    const char *name;
    const uint8_t *data;
    uint32_t len;
    int method;          /* 0 stored, 8 deflate, other: written as that method, stored bytes */
    uint16_t flags;
    int32_t crc_delta;   /* added to the directory's CRC */
    int32_t usize_set;   /* directory's uncompressed size if not 0 */
    int corrupt;         /* flip a byte of the data */
    int cut;             /* compressed bytes dropped from the end */
} member_t;

typedef struct {
    uint8_t b[1 << 20];
    uint32_t n;
} zbuf_t;
static void put(zbuf_t *z, const void *p, uint32_t n) { memcpy(z->b + z->n, p, n), z->n += n; }
static void p16(zbuf_t *z, uint32_t v) { uint8_t b[2] = {v, v >> 8}; put(z, b, 2); }
static void p32(zbuf_t *z, uint32_t v) { uint8_t b[4] = {v, v >> 8, v >> 16, v >> 24}; put(z, b, 4); }

enum { Z_NORMAL, Z_ZIP64, Z_SPLIT };
static mem_t make_zip(zbuf_t *z, const member_t *m, int nm, const char *comment, int kind)
{
    z->n = 0;
    uint32_t lho[16], csz[16], crc[16];
    static uint8_t comp[16][1 << 17];
    for (int i = 0; i < nm; i++) {
        crc[i] = (uint32_t)crc32(0, m[i].data, m[i].len);
        if (m[i].method == 8) {
            z_stream s = {0};
            deflateInit2(&s, 9, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY);
            s.next_in = (uint8_t *)m[i].data, s.avail_in = m[i].len;
            s.next_out = comp[i], s.avail_out = sizeof comp[i];
            deflate(&s, Z_FINISH);
            csz[i] = s.total_out;
            deflateEnd(&s);
        } else {
            memcpy(comp[i], m[i].data, m[i].len);
            csz[i] = m[i].len;
        }
        if (m[i].corrupt) comp[i][csz[i] / 2] ^= 0x55;
        csz[i] -= m[i].cut;
        lho[i] = z->n;
        p32(z, 0x04034b50), p16(z, 20), p16(z, m[i].flags), p16(z, m[i].method), p16(z, 0), p16(z, 0);
        p32(z, crc[i]), p32(z, csz[i]), p32(z, m[i].len), p16(z, strlen(m[i].name)), p16(z, 0);
        put(z, m[i].name, strlen(m[i].name));
        put(z, comp[i], csz[i]);
    }
    uint32_t cd = z->n;
    for (int i = 0; i < nm; i++) {
        p32(z, 0x02014b50), p16(z, 20), p16(z, 20), p16(z, m[i].flags), p16(z, m[i].method), p16(z, 0), p16(z, 0);
        p32(z, crc[i] + (uint32_t)m[i].crc_delta), p32(z, csz[i]), p32(z, m[i].usize_set ? (uint32_t)m[i].usize_set : m[i].len);
        p16(z, strlen(m[i].name)), p16(z, 0), p16(z, 0), p16(z, 0), p16(z, 0), p32(z, 0), p32(z, lho[i]);
        put(z, m[i].name, strlen(m[i].name));
    }
    uint32_t cds = z->n - cd;
    uint16_t cl = comment ? strlen(comment) : 0;
    p32(z, 0x06054b50), p16(z, kind == Z_SPLIT ? 1 : 0), p16(z, 0);
    p16(z, kind == Z_ZIP64 ? 0xFFFF : nm), p16(z, kind == Z_ZIP64 ? 0xFFFF : nm);
    p32(z, cds), p32(z, cd), p16(z, cl);
    if (cl) put(z, comment, cl);
    return (mem_t){z->b, z->n};
}

/* ---- the parser ---- */
static const char *PAC =
    "AS1\n"
    "set=pacman,Pac-Man (Midway)\n"
    "pacman.6e=c1e6ab10,4096@000000@004000\n"
    "pacman.6f=1a6fb2d4,4096@001000@005000\n"
    "pacman.6h=bcdd1beb,4096@002000@006000\n"
    "pacman.6j=817d94e3,4096@003000@007000\n"
    "pacman.5e=0c944964,4096@008000\n"
    "pacman.5f=958fedf9,4096@009000\n"
    "82s126.1m=a9cc86bf,256@00C000\n"
    "82s126.4a=3eb3a8e4,256@00C100\n"
    "82s126.3m=0d968558,256@00C200\n"
    "82s123.7f=2fc650bd,32@00C300\n";

static as1_list_t L;

static int parse(const char *t, int *bad) { return as1_parse((const uint8_t *)t, strlen(t), &L, bad); }

static void broken(const char *body, int want_line, const char *why)
{
    char t[8192];
    snprintf(t, sizeof t, "AS1\nset=a,A\n%s", body);
    int bad = -9, r = parse(t, &bad);
    CHECK(r == -1 && bad == want_line, "%s: got %d line %d, want -1 line %d", why, r, bad, want_line);
}

static void test_parser(void)
{
    int bad;
    int r = parse(PAC, &bad);
    CHECK(r == 1 && L.nfiles == 10, "pacman: %d sets %d files", r, L.nfiles);
    CHECK(!strcmp(L.set[0].name, "pacman") && !strcmp(L.set[0].title, "Pac-Man (Midway)"), "names");
    CHECK(L.set[0].bytes == 6 * 4096 + 3 * 256 + 32, "bytes %u", L.set[0].bytes);
    CHECK(L.file[0].crc == 0xc1e6ab10 && L.file[0].naddr == 2 && L.file[0].addr[1] == 0x4000, "6e");
    CHECK(L.file[9].size == 32 && L.file[9].addr[0] == 0xC300, "7f");
    CHECK(as1_find(&L, "PACMAN") == 0 && as1_find(&L, "mspacman") == -1, "find");
    CHECK(arc_file_offset(&L, 0, 6) == 6 * 4096 && arc_file_offset(&L, 0, 9) == 6 * 4096 + 3 * 256, "offsets");

    /* termination: the NUL ends it (what follows is ignored); the range's end cuts a line */
    uint8_t blk[AS1_BYTES];
    memset(blk, 0, sizeof blk);
    memcpy(blk, PAC, strlen(PAC));
    memcpy(blk + strlen(PAC) + 1, "garbage", 7);
    CHECK(as1_parse(blk, sizeof blk, &L, &bad) == 1, "NUL-terminated block");
    CHECK(as1_parse(blk, strlen(PAC) - 3, &L, &bad) == -1 && bad == 12, "cut-off last line: line %d", bad);
    CHECK(parse("", &bad) == 0 && parse("AS3\n", &bad) == 0 && parse("AS1", &bad) == 0, "not AS1 or AS2");
    CHECK(parse("AS2\n", &bad) == -1, "AS2 with no sets: a set list, broken");
    /* a list filling the whole range, no NUL anywhere (as the core may answer): read only inside it */
    {
        uint8_t *full = malloc(AS1_BYTES); /* exactly the range: ASan catches a read past it */
        size_t o = 0;
        o += (size_t)snprintf((char *)full, AS1_BYTES, "AS1\n");
        for (int s = 0; o + 64 < AS1_BYTES; s++)
            o += (size_t)snprintf((char *)full + o, AS1_BYTES - o, "set=s%d,T\nf=00000000,1@000000\n", s);
        int last = (int)o;
        memset(full + o, 'x', AS1_BYTES - o - 1); /* a last line filling the rest */
        full[AS1_BYTES - 1] = '\n';
        memcpy(full + last, "f=00000000,1@000001", 19);
        CHECK(as1_parse(full, AS1_BYTES, &L, &bad) == -1, "full range with a broken last line");
        int sets = 0;
        for (size_t i = 0; i + 4 <= AS1_BYTES; i++) sets += !memcmp(full + i, "set=", 4);
        CHECK(as1_count_sets(full, AS1_BYTES) == sets, "set count over a full range: %d of %d", as1_count_sets(full, AS1_BYTES), sets);
        free(full);
    }
    CHECK(parse("AS1\n", &bad) == -1 && bad == 0, "no sets");
    CHECK(parse("AS1\nset=a,A\n", &bad) == -1 && bad == 0, "a set with no files");
    CHECK(parse("AS1\nf=00000000,1@000000\n", &bad) == -1 && bad == 2, "file before any set");

    /* set lines (line 3 in these: after "set=a,A") */
    broken("set=a,B\nx=00000000,1@000000\n", 3, "repeated set name");
    broken("set=A,B\n", 3, "upper-case set name");
    broken("set=abcdefghijklmnopq,B\n", 3, "17-character set name");
    broken("set=b,\n", 3, "empty title");
    broken("set=b\n", 3, "no title");
    broken("set=b,0123456789012345678901234567890123456789012345678\n", 3, "49-character title");
    broken("set=b,T\x01\n", 3, "control character in the title");
    broken("set=b,T,z1,z2,z3,z4,z5\n", 3, "five other zips");
    broken("set=b,T,Z1\n", 3, "upper-case zip name");
    broken("set=b,T,\n", 3, "empty zip name");
    CHECK(parse("AS1\nset=b,T,z1,z2,z3,z4\nx=00000000,1@000000\n", &bad) == 1 && L.set[0].nzip == 4 &&
              !strcmp(L.set[0].zip[3], "z4"), "four other zips");
    /* file lines */
    broken("x=0000000g,1@000000\n", 3, "CRC not hex");
    broken("x=0000000A,1@000000\n", 3, "CRC upper case");
    broken("x=0000000,1@000000\n", 3, "CRC 7 digits");
    broken("x=00000000,0@000000\n", 3, "size 0");
    broken("x=00000000,1048577@000000\n", 3, "size over 1 MB");
    broken("x=00000000,12345678@000000\n", 3, "size 8 digits");
    broken("x=00000000,1\n", 3, "no address");
    broken("x=00000000,1@00000\n", 3, "5-digit address");
    broken("x=00000000,1@0000000\n", 3, "7-digit address");
    broken("x=00000000,1@000000@000010@000020@000030@000040\n", 3, "5 addresses");
    broken("x=00000000,2@1FFFFF\n", 3, "past 0x200000");
    broken("=00000000,1@000000\n", 3, "no file name");
    broken(" x=00000000,1@000000\n", 3, "file name starting with a space");
    broken("012345678901234567890123456789012=00000000,1@000000\n", 3, "33-character file name");
    broken("\n", 3, "empty line");
    broken("x=00000000,1@000000 \n", 3, "trailing space");
    CHECK(parse("AS1\nset=a,A\nx=00000000,1@1FFFFF\n", &bad) == 1, "last byte below 0x200000");
    CHECK(parse("AS1\nset=a,A\nx=00000000,16@000000@0000a0\n", &bad) == 1, "lower-case address");
    /* rules over the whole list or a set */
    broken("x=00000000,16@000000\ny=00000000,16@00000F\n", 0, "overlapping regions");
    broken("x=00000000,16@000000@000008\n", 0, "one file's two regions overlap");
    {
        char t[8192] = "AS1\nset=a,A\n";
        for (int i = 0; i < 65; i++) snprintf(t + strlen(t), sizeof t - strlen(t), "f%d=00000000,1@%06X\n", i, i);
        CHECK(parse(t, &bad) == -1 && bad == 67, "65 files in a set: line %d", bad);
    }
    broken("x=00000000,1048576@000000\ny=00000000,1@100000\n", 4, "set over 1 MB");
}

/* ---- zips ---- */
static uint8_t A[4096], B[256], C[32];
static zbuf_t ZB0, ZB1;
static const char *LIST3 =
    "AS1\n"
    "set=game,Game\n"
    "a.bin=%08x,4096@000000\n"
    "b.bin=%08x,256@002000\n"
    "set=clone,Clone,game\n"
    "a.bin=%08x,4096@000000\n"
    "c.bin=%08x,32@003000\n";

static char msg[200];
static uint8_t out[65536];

static bool extract(const char *set, mem_t *z0, mem_t *z1)
{
    int bad, s = as1_find(&L, set);
    (void)bad;
    arc_src_t src[2];
    src[0] = src_of(z0);
    if (z1) src[1] = src_of(z1);
    const char *names[2] = {"game.zip", "other.zip"};
    msg[0] = 0;
    memset(out, 0xEE, sizeof out);
    return arc_extract(&L, s, src, names, z1 ? 2 : 1, out, NULL, msg, sizeof msg);
}

static void expect_fail(bool ok, const char *want, const char *why)
{
    CHECK(!ok && strstr(msg, want), "%s: ok %d, msg \"%s\", want \"%s\"", why, ok, msg, want);
}

static void test_zips(void)
{
    for (int i = 0; i < 4096; i++) A[i] = (uint8_t)(i * 7 + (i >> 5));
    for (int i = 0; i < 256; i++) B[i] = (uint8_t)(255 - i);
    for (int i = 0; i < 32; i++) C[i] = (uint8_t)(i * 3);
    uint32_t ca = crc32(0, A, 4096), cb = crc32(0, B, 256), cc = crc32(0, C, 32);
    char t[512];
    snprintf(t, sizeof t, LIST3, ca, cb, ca, cc);
    int bad;
    CHECK(as1_parse((const uint8_t *)t, strlen(t), &L, &bad) == 2, "list3 %d", bad);

    member_t ma = {"a.bin", A, 4096, 8, 0, 0, 0, 0, 0}, mb = {"b.bin", B, 256, 0, 0, 0, 0, 0, 0},
             mc = {"sub/c.bin", C, 32, 8, 0, 0, 0, 0, 0};

    /* good: deflate and stored, in list order, in a buffer of the set's size */
    member_t g[2] = {mb, ma}; /* zip order differs from the list's */
    mem_t z = make_zip(&ZB0, g, 2, NULL, Z_NORMAL);
    bool ok = extract("game", &z, NULL);
    CHECK(ok && !memcmp(out, A, 4096) && !memcmp(out + 4096, B, 256) && out[4096 + 256] == 0xEE, "good: %s", msg);
    /* a comment after the directory */
    z = make_zip(&ZB0, g, 2, "a comment, 22 bytes...", Z_NORMAL);
    CHECK(extract("game", &z, NULL), "comment: %s", msg);
    /* the clone: a.bin from the parent zip (src 1), c.bin (in a folder) from its own */
    member_t cl[1] = {mc};
    mem_t zc = make_zip(&ZB1, cl, 1, NULL, Z_NORMAL);
    z = make_zip(&ZB0, g, 2, NULL, Z_NORMAL);
    ok = extract("clone", &zc, &z);
    CHECK(ok && !memcmp(out, A, 4096) && !memcmp(out + 4096, C, 32), "clone from the parent: %s", msg);
    /* the parent zip not on the card (size 0): a.bin missing */
    mem_t none = {NULL, 0};
    ok = extract("clone", &zc, &none);
    expect_fail(ok, "game.zip: missing a.bin", "parent absent");

    /* missing, wrong size, wrong CRC */
    member_t m1[1] = {ma};
    z = make_zip(&ZB0, m1, 1, NULL, Z_NORMAL);
    expect_fail(extract("game", &z, NULL), "game.zip: missing b.bin", "missing");
    member_t m2[2] = {ma, {"b.bin", B, 128, 0, 0, 0, 0, 0, 0}};
    z = make_zip(&ZB0, m2, 2, NULL, Z_NORMAL);
    expect_fail(extract("game", &z, NULL), "b.bin: 128 bytes, needs 256", "short member");
    uint8_t B2[256];
    memcpy(B2, B, 256), B2[3] ^= 1;
    member_t m3[2] = {ma, {"B.BIN", B2, 256, 0, 0, 0, 0, 0, 0}};
    z = make_zip(&ZB0, m3, 2, NULL, Z_NORMAL);
    expect_fail(extract("game", &z, NULL), "b.bin: CRC is", "bad dump (named, case ignored)");

    /* the directory says the right CRC, the data does not have it */
    member_t m4[2] = {ma, mb};
    m4[1].crc_delta = (int32_t)(cb - crc32(0, B, 256)); /* 0: same */
    m4[1].corrupt = 1;
    z = make_zip(&ZB0, m4, 2, NULL, Z_NORMAL);
    /* corrupt changes the local data only; the directory keeps the real CRC */
    expect_fail(extract("game", &z, NULL), "b.bin: CRC is", "stored data damaged");
    member_t m5[2] = {{"a.bin", A, 4096, 8, 0, 0, 0, 1, 0}, mb};
    z = make_zip(&ZB0, m5, 2, NULL, Z_NORMAL);
    ok = extract("game", &z, NULL);
    CHECK(!ok && (strstr(msg, "damaged (inflate)") || strstr(msg, "a.bin: CRC is") || strstr(msg, "bytes")),
          "deflate data damaged: %s", msg);
    /* inflates to more, or fewer, bytes than the directory says */
    static uint8_t A2[8192];
    memcpy(A2, A, 4096), memcpy(A2 + 4096, A, 4096);
    member_t m6[2] = {{"a.bin", A2, 8192, 8, 0, 0, 4096, 0, 0}, mb};
    m6[0].crc_delta = (int32_t)(ca - crc32(0, A2, 8192));
    z = make_zip(&ZB0, m6, 2, NULL, Z_NORMAL);
    expect_fail(extract("game", &z, NULL), "a.bin: more than 4096 bytes", "inflates long");
    member_t m7[2] = {{"a.bin", A, 2048, 8, 0, 0, 4096, 0, 0}, mb};
    m7[0].crc_delta = (int32_t)(ca - crc32(0, A, 2048));
    z = make_zip(&ZB0, m7, 2, NULL, Z_NORMAL);
    expect_fail(extract("game", &z, NULL), "a.bin: fewer than 4096 bytes", "inflates short");
    member_t m8[2] = {{"a.bin", A, 4096, 8, 0, 0, 0, 0, 40}, mb};
    z = make_zip(&ZB0, m8, 2, NULL, Z_NORMAL);
    expect_fail(extract("game", &z, NULL), "damaged (inflate)", "deflate stream cut off");
    member_t m9[2] = {{"b.bin", B, 256, 0, 0, 0, 0, 0, 10}, ma};
    m9[0].usize_set = 256;
    z = make_zip(&ZB0, m9, 2, NULL, Z_NORMAL);
    expect_fail(extract("game", &z, NULL), "damaged (b.bin)", "stored size differs");

    /* unsupported */
    member_t u1[2] = {ma, {"b.bin", B, 256, 12, 0, 0, 0, 0, 0}};
    z = make_zip(&ZB0, u1, 2, NULL, Z_NORMAL);
    expect_fail(extract("game", &z, NULL), "game.zip: compression not supported", "bzip2");
    member_t u2[2] = {ma, {"b.bin", B, 256, 0, 1, 0, 0, 0, 0}};
    z = make_zip(&ZB0, u2, 2, NULL, Z_NORMAL);
    expect_fail(extract("game", &z, NULL), "game.zip: encrypted, not supported", "encrypted");
    z = make_zip(&ZB0, g, 2, NULL, Z_ZIP64);
    expect_fail(extract("game", &z, NULL), "game.zip: zip64 not supported", "zip64");
    z = make_zip(&ZB0, g, 2, NULL, Z_SPLIT);
    expect_fail(extract("game", &z, NULL), "game.zip: split zips not supported", "split");

    /* damaged files */
    z = make_zip(&ZB0, g, 2, NULL, Z_NORMAL);
    mem_t cut = {z.d, z.n - 5};
    expect_fail(extract("game", &cut, NULL), "game.zip: damaged (no directory)", "end record cut");
    mem_t tiny = {z.d, 10};
    expect_fail(extract("game", &tiny, NULL), "game.zip: not a zip", "10 bytes");
    static uint8_t junk[3000];
    for (int i = 0; i < 3000; i++) junk[i] = (uint8_t)(i * 31);
    mem_t jm = {junk, sizeof junk};
    expect_fail(extract("game", &jm, NULL), "damaged (no directory)", "garbage");
    z = make_zip(&ZB0, g, 2, NULL, Z_NORMAL);
    ZB0.b[z.n - 6] ^= 0x40; /* the directory offset */
    expect_fail(extract("game", &z, NULL), "damaged (directory)", "directory offset wrong");
    z = make_zip(&ZB0, g, 2, NULL, Z_NORMAL);
    uint32_t cdoff = ZB0.b[z.n - 6] | ZB0.b[z.n - 5] << 8;
    ZB0.b[cdoff] = 'X'; /* the first entry's signature */
    expect_fail(extract("game", &z, NULL), "damaged (directory)", "entry signature");
    z = make_zip(&ZB0, g, 2, NULL, Z_NORMAL);
    ZB0.b[0] = 'X'; /* b.bin's local header */
    expect_fail(extract("game", &z, NULL), "damaged (b.bin)", "local header");
}

/* ---- AS2: optional files (tangCade galaga/docs/DESIGN.md "Optional files") ---- */
static const char *LISTO =
    "AS2\n"
    "set=game,Game,extra\n"
    "a.bin=%08x,4096@000000\n"
    "?c.bin=%08x,32@003000\n"
    "b.bin=%08x,256@002000\n";

static uint8_t present[8];
static bool extract_opt(mem_t *z0, mem_t *z1)
{
    arc_src_t src[2] = {src_of(z0), src_of(z1)};
    const char *names[2] = {"game.zip", "extra.zip"};
    msg[0] = 0;
    memset(out, 0xEE, sizeof out);
    memset(present, 0x77, sizeof present);
    return arc_extract(&L, 0, src, names, 2, out, present, msg, sizeof msg);
}

static void test_optional(void)
{
    uint32_t ca = crc32(0, A, 4096), cb = crc32(0, B, 256), cc = crc32(0, C, 32);
    char t[512];
    int bad;
    /* the parser: '?' marks an optional file in AS2 only */
    CHECK(parse("AS1\nset=a,A\n?x=00000000,1@000000\n", &bad) == 1 && !strcmp(L.file[0].name, "?x") && !L.file[0].opt,
          "AS1: '?' is part of the name");
    CHECK(parse("AS2\nset=a,A\n?x=00000000,1@000000\ny=00000000,1@000010\n", &bad) == 1 && !strcmp(L.file[0].name, "x") &&
              L.file[0].opt && !L.file[1].opt,
          "AS2: '?x' is x, optional; y required");
    CHECK(parse("AS2\nset=a,A\n?=00000000,1@000000\n", &bad) == -1 && bad == 3, "AS2: '?' with no name");
    {
        char t9[1024] = "AS2\nset=a,A\n";
        for (int i = 0; i < 9; i++) snprintf(t9 + strlen(t9), sizeof t9 - strlen(t9), "?o%d=00000000,1@%06X\n", i, i);
        CHECK(parse(t9, &bad) == -1 && bad == 11, "AS2: 9 optional files (0xB0A has 8 bits): line %d", bad);
        t9[strlen(t9) - strlen("?o8=00000000,1@000008\n")] = 0;
        CHECK(parse(t9, &bad) == 1 && L.set[0].nopt == 8, "AS2: 8 optional files");
    }
    /* a set with the optional c.bin in the middle */
    snprintf(t, sizeof t, LISTO, ca, cc, cb);
    CHECK(as1_parse((const uint8_t *)t, strlen(t), &L, &bad) == 1 && L.set[0].bytes == 4096 + 32 + 256, "listo %d", bad);
    member_t ma = {"a.bin", A, 4096, 8, 0, 0, 0, 0, 0}, mb = {"b.bin", B, 256, 0, 0, 0, 0, 0, 0},
             mc = {"c.bin", C, 32, 8, 0, 0, 0, 0, 0};
    member_t g[2] = {ma, mb}, x1[1] = {mc};
    static zbuf_t ZB2;
    mem_t z = make_zip(&ZB0, g, 2, NULL, Z_NORMAL), zx = make_zip(&ZB2, x1, 1, NULL, Z_NORMAL);
    /* present in the other zip: loaded */
    bool ok = extract_opt(&z, &zx);
    CHECK(ok && present[0] == 1 && present[1] == 1 && present[2] == 1 && !memcmp(out + 4096, C, 32) && !memcmp(out + 4128, B, 256),
          "optional present: loaded: %s", msg);
    /* the other zip not on the card: absent, skipped, its room zeroed */
    mem_t none = {NULL, 0};
    ok = extract_opt(&z, &none);
    CHECK(ok && present[1] == 0 && present[0] == 1 && present[2] == 1 && out[4096] == 0 && out[4127] == 0 &&
              !memcmp(out + 4128, B, 256),
          "optional, its zip absent: skipped: %s", msg);
    /* the other zip there without it (another member): absent */
    member_t other[1] = {{"z.bin", B, 256, 0, 0, 0, 0, 0, 0}};
    zx = make_zip(&ZB2, other, 1, NULL, Z_NORMAL);
    ok = extract_opt(&z, &zx);
    CHECK(ok && present[1] == 0, "optional, not in its zip: skipped: %s", msg);
    /* in the game's own zip: found there */
    member_t g3[3] = {ma, mc, mb};
    mem_t z3 = make_zip(&ZB0, g3, 3, NULL, Z_NORMAL);
    ok = extract_opt(&z3, &none);
    CHECK(ok && present[1] == 1 && !memcmp(out + 4096, C, 32), "optional in the game's zip: loaded: %s", msg);
    /* a member of its name with another CRC: present but wrong, fails */
    member_t badc[1] = {{"c.bin", B, 32, 0, 0, 0, 0, 0, 0}};
    z = make_zip(&ZB0, g, 2, NULL, Z_NORMAL);
    zx = make_zip(&ZB2, badc, 1, NULL, Z_NORMAL);
    expect_fail(extract_opt(&z, &zx), "c.bin: CRC is", "optional, wrong dump: fails");
    /* its zip there but not a readable zip: fails, never skipped */
    static uint8_t junk2[3000];
    for (int i = 0; i < 3000; i++) junk2[i] = (uint8_t)(i * 13);
    mem_t jm = {junk2, sizeof junk2};
    expect_fail(extract_opt(&z, &jm), "extra.zip: damaged (no directory)", "optional, its zip damaged: fails");
    /* its zip there but empty (0 bytes): not a zip, fails; never the same as not found */
    static uint8_t empty1[1];
    mem_t em = {empty1, 0};
    expect_fail(extract_opt(&z, &em), "extra.zip: not a zip", "optional, its zip empty: fails");
    /* a required file still fails as before */
    member_t only_a[1] = {ma};
    z = make_zip(&ZB0, only_a, 1, NULL, Z_NORMAL);
    zx = make_zip(&ZB2, x1, 1, NULL, Z_NORMAL);
    expect_fail(extract_opt(&z, &zx), "game.zip: missing b.bin", "required missing, optional present: fails");
    /* the comparison of kept and running lists counts the optional mark */
    static as1_list_t L2;
    snprintf(t, sizeof t, LISTO, ca, cc, cb);
    as1_parse((const uint8_t *)t, strlen(t), &L2, &bad);
    CHECK(arc_set_equal(&L, 0, &L2, 0), "same AS2 lists equal");
    char t2[512];
    snprintf(t2, sizeof t2, "AS2\nset=game,Game,extra\na.bin=%08x,4096@000000\nc.bin=%08x,32@003000\nb.bin=%08x,256@002000\n", ca, cc, cb);
    as1_parse((const uint8_t *)t2, strlen(t2), &L2, &bad);
    CHECK(!arc_set_equal(&L, 0, &L2, 0), "c.bin required instead of optional: not equal");
}

/* ---- the library: which core runs a zip; a changed set ---- */
static void test_claim(void)
{
    static as1_list_t a, b, c;
    int bad;
    const char *ta = "AS1\nset=pacman,Pac-Man\nx=00000000,1@000000\nset=mspacman,Ms. Pac-Man\nx=00000000,1@000000\n";
    const char *tb = "AS1\nset=pacman,Pac-Man (new)\nx=00000000,1@000000\n";
    const char *tc = "AS1\nset=galaga,Galaga\nx=00000000,1@000000\n";
    CHECK(as1_parse((const uint8_t *)ta, strlen(ta), &a, &bad) == 2 && as1_parse((const uint8_t *)tb, strlen(tb), &b, &bad) == 1 &&
              as1_parse((const uint8_t *)tc, strlen(tc), &c, &bad) == 1, "claim lists");
    arc_core_t cs[3] = {{5, 1, &a}, {2, 1, &b}, {9, 0, &c}};
    int set = -9;
    CHECK(arc_claim(cs, 3, "PACMAN.ZIP", &set) == 1 && set == 0, "equal rank: the lower id (2)");
    cs[0].rank = 2;
    CHECK(arc_claim(cs, 3, "pacman.zip", &set) == 0 && set == 0, "higher rank wins");
    CHECK(arc_claim(cs, 3, "mspacman.zip", &set) == 0 && set == 1, "set number in that core's list");
    CHECK(arc_claim(cs, 3, "galaga.zip", &set) == 2, "the only core naming it");
    CHECK(arc_claim(cs, 3, "namco51.zip", &set) == -1, "a device zip: nobody");
    CHECK(arc_claim(cs, 3, "pacman.nes", &set) == -1 && arc_claim(cs, 3, ".zip", &set) == -1 &&
              arc_claim(cs, 3, "abcdefghijklmnopq.zip", &set) == -1, "not a set's zip");
    CHECK(arc_claim(cs, 0, "pacman.zip", &set) == -1, "no cores");
    /* the kept list still describes the core */
    CHECK(parse(PAC, &bad) == 1, "pac");
    static as1_list_t k;
    memcpy(&k, &L, sizeof k);
    CHECK(arc_set_equal(&k, 0, &L, 0), "same list");
    char t[1024];
    const char *muts[][2] = {{"Pac-Man (Midway)", "Pac-Man (Namco)"}, {"c1e6ab10", "c1e6ab11"}, {"4096@008000", "4096@00A000"},
                             {"@000000@004000", "@000000"}, {"pacman.5f", "pacman.5g"}, {"set=pacman,Pac-Man (Midway)", "set=pacman,Pac-Man (Midway),namco"}};
    for (int i = 0; i < 6; i++) {
        const char *at = strstr(PAC, muts[i][0]);
        snprintf(t, sizeof t, "%.*s%s%s", (int)(at - PAC), PAC, muts[i][1], at + strlen(muts[i][0]));
        CHECK(as1_parse((const uint8_t *)t, strlen(t), &L, &bad) == 1 && !arc_set_equal(&k, 0, &L, 0), "change %d seen", i);
    }
    snprintf(t, sizeof t, "AS1\nset=other,O\nx=00000000,1@000000\n%s", PAC + 4); /* the same set, now number 1 */
    CHECK(as1_parse((const uint8_t *)t, strlen(t), &L, &bad) == 2 && arc_set_equal(&k, 0, &L, as1_find(&L, "pacman")),
          "reordered list: the set by name is unchanged");
}

/* ---- the user-supplied ZIP, if given ---- */
static void test_real(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        CHECK(0, "cannot open %s", path);
        return;
    }
    static uint8_t d[1 << 20];
    uint32_t n = (uint32_t)fread(d, 1, sizeof d, f);
    fclose(f);
    int bad;
    CHECK(parse(PAC, &bad) == 1, "pacman list");
    mem_t m = {d, n};
    bool ok = extract("pacman", &m, NULL);
    CHECK(ok, "%s: %s", path, msg);
    for (int i = 0; ok && i < 10; i++)
        CHECK(crc32(0, out + arc_file_offset(&L, 0, i), L.file[i].size) == L.file[i].crc, "file %d", i);
    printf("%s: Pac-Man's 10 files %s\n", path, ok ? "extracted, every CRC right" : "NOT extracted");
}

int main(int argc, char **argv)
{
    test_parser();
    test_zips();
    test_optional();
    test_claim();
    if (argc > 1) test_real(argv[1]);
    printf(fails ? "arcade_test: %d FAILED\n" : "arcade_test: all passed\n", fails);
    return fails != 0;
}
