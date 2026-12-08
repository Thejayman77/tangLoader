/* Host test of main/sysmain.h: which core is a system's main core.
 *   cc -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -I main tools/sysmain_test.c -o /tmp/sysmain_test && /tmp/sysmain_test
 * The storage side (main/storage.c) keeps one rank per core and changes it
 * with one file write; this models those writes, including one that fails. */
#include <stdio.h>
#include <string.h>

#include "sysmain.h"

static int s_bad, s_checks;
#define CHECK(c, ...)                                  \
    do {                                               \
        s_checks++;                                    \
        if (!(c)) {                                    \
            s_bad++;                                   \
            printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                       \
            printf("\n");                              \
        }                                              \
    } while (0)

#define N 10
static bool in[N];
static uint32_t rank[N];

static bool others(int id)
{
    for (int i = 0; i < N; i++)
        if (i != id && in[i]) return true;
    return false;
}
static void settle(int skip) /* storage.c settle(): write the winner a rank of its own */
{
    bool was = skip >= 0 && in[skip];
    if (skip >= 0) in[skip] = false;
    int id;
    uint32_t r;
    if (sysmain_settle(in, rank, N, &id, &r)) rank[id] = r;
    if (skip >= 0) in[skip] = was;
}
static void join(int id) /* storage_meta_set: a core given this system */
{
    settle(id);
    rank[id] = sysmain_join_rank(others(id));
    in[id] = true;
}
static void leave(int id) /* deleted, moved over, or another system; then settled */
{
    in[id] = false, rank[id] = 0;
    settle(-1);
}
static void reorder(int a, int b) /* storage_swap: settle, then the cores change slots */
{
    settle(-1);
    bool ti = in[a];
    uint32_t tr = rank[a];
    in[a] = in[b], rank[a] = rank[b], in[b] = ti, rank[b] = tr;
}
/* storage_make_default: one write of the new rank; ok false = that write failed */
static void make_main(int id, bool ok)
{
    uint32_t r = sysmain_top_rank(in, rank, N);
    if (ok) rank[id] = r;
}
static int mains(void) /* how many cores the home screen would list: always 0 or 1 */
{
    int n = 0, p = sysmain_pick(in, rank, N);
    for (int i = 0; i < N; i++) n += in[i] && i == p;
    return n;
}

int main(void)
{
    CHECK(sysmain_pick(in, rank, N) == -1, "empty system");

    /* the first core of a system is its main core */
    join(7);
    CHECK(sysmain_pick(in, rank, N) == 7 && rank[7] == 1, "first core main");

    /* a test build in a lower slot does not take over */
    join(4);
    CHECK(sysmain_pick(in, rank, N) == 7 && rank[4] == 0, "later core not main: %d", sysmain_pick(in, rank, N));

    /* Main: one write, the new core above all */
    make_main(4, true);
    CHECK(sysmain_pick(in, rank, N) == 4 && mains() == 1, "Main switched");
    make_main(7, true);
    CHECK(sysmain_pick(in, rank, N) == 7 && mains() == 1, "and back");

    /* a failed Main write: the old main core stays, still exactly one */
    make_main(4, false);
    CHECK(sysmain_pick(in, rank, N) == 7 && mains() == 1, "failed switch keeps the old main core");

    /* the main core deleted: the core made Main before it takes over */
    make_main(4, true); /* ranks: 7 = 2, 4 = 3 */
    join(9);            /* rank 0 */
    leave(4);
    CHECK(sysmain_pick(in, rank, N) == 7, "next-highest rank takes over: %d", sysmain_pick(in, rank, N));
    /* then only rank-0 cores left besides: deleting 7 -> lowest id of the rest, written */
    join(2);
    leave(7);
    CHECK(sysmain_pick(in, rank, N) == 2 && mains() == 1 && rank[2] > rank[9], "ties: lowest id, settled: %d",
          sysmain_pick(in, rank, N));
    /* review repro 1: after a delete, uploading a core into a lower slot must not take over as main */
    join(0);
    CHECK(sysmain_pick(in, rank, N) == 2, "lower-slot upload after a delete: %d", sysmain_pick(in, rank, N));
    /* review repro 2: reordering slots must not change which build is main */
    reorder(2, 9); /* the main build moves to slot 9, the other to slot 2 */
    CHECK(sysmain_pick(in, rank, N) == 9, "reorder: the same build stays main: %d", sysmain_pick(in, rank, N));
    reorder(0, 9);
    CHECK(sysmain_pick(in, rank, N) == 0, "reorder to slot 0: %d", sysmain_pick(in, rank, N));
    leave(2), leave(9), leave(0);

    /* review of 22dba2d: a sole survivor at rank 0 is settled too, so a lower slot joining does not win */
    join(6), join(8); /* 6: rank 1, 8: rank 0 */
    leave(6);
    CHECK(sysmain_pick(in, rank, N) == 8 && rank[8] >= 1, "sole rank-0 survivor settled (rank %u)", (unsigned)rank[8]);
    join(1);
    CHECK(sysmain_pick(in, rank, N) == 8, "lower slot joining after that: %d", sysmain_pick(in, rank, N));
    leave(8), leave(1);

    /* a core rejoining after the system emptied is main again */
    CHECK(sysmain_pick(in, rank, N) == -1, "system gone");
    join(5);
    CHECK(sysmain_pick(in, rank, N) == 5 && rank[5] == 1, "first again");

    /* old files: "main=1" is rank 1, others rank 0 (migration wrote 1 for each existing core) */
    memset(in, 0, sizeof in), memset(rank, 0, sizeof rank);
    in[2] = in[3] = true, rank[2] = 0, rank[3] = 1;
    CHECK(sysmain_pick(in, rank, N) == 3, "main=1 file");
    /* two old files both main=1 (the earlier scheme's failed demotion): one listed, the lower id */
    rank[2] = 1;
    CHECK(sysmain_pick(in, rank, N) == 2 && mains() == 1, "duplicate main=1 shows one");
    /* ... and a reorder settles it before the slots change, so the same core stays main */
    reorder(2, 3);
    CHECK(sysmain_pick(in, rank, N) == 3, "tie settled before a reorder: %d", sysmain_pick(in, rank, N));
    /* a settle whose write fails leaves the tie: still one listed */
    rank[3] = rank[2] = 4;
    CHECK(mains() == 1, "unsettled tie still lists one");

    printf("%d checks, %d wrong\n%s\n", s_checks, s_bad, s_bad ? "FAIL" : "PASS");
    return s_bad != 0;
}
