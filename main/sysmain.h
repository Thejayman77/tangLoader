#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Which stored core is its system's main core (docs/LIBRARY.md, "Systems and
 * their cores"). Each core's metadata keeps a rank, written in one file write:
 *   - a core given a system that has no other core: rank 1;
 *   - a core given a system that already has cores: rank 0 (never takes over);
 *   - Main (storage_make_default): the system's highest rank + 1.
 * The main core is the highest rank, ties to the lowest id. When the main
 * core is deleted or leaves, the next-highest takes over (a core made Main
 * before it), else the lowest-numbered. Settled (sysmain_settle): a main
 * core has a rank of at least 1 that no other core of its system shares,
 * so a core joining at rank 0, or a reorder, can never change it. The
 * storage side settles after the main core leaves and before any core joins
 * or two cores swap, and refuses the join or swap when that write fails.
 * Every switch is a single write, so a failed write leaves the old main core
 * and never two.
 * Hardware-free (host test tools/sysmain_test.c). */

/* in[i]: core i is in the system; rank[i] its rank. -1 when none is. */
static inline int sysmain_pick(const bool *in, const uint32_t *rank, int n)
{
    int best = -1;
    for (int i = 0; i < n; i++)
        if (in[i] && (best < 0 || rank[i] > rank[best])) best = i;
    return best;
}

/* The rank a core gets when it joins a system (others: the system has other cores). */
static inline uint32_t sysmain_join_rank(bool others) { return others ? 0 : 1; }

/* The rank that makes a core main: above every rank in the system. */
static inline uint32_t sysmain_top_rank(const bool *in, const uint32_t *rank, int n)
{
    uint32_t top = 0;
    for (int i = 0; i < n; i++)
        if (in[i] && rank[i] > top) top = rank[i];
    return top + 1;
}

/* The main core now, if it is not settled (rank 0, or a rank another core of
 * the system shares, which the slot numbers decide): true with the rank
 * that settles it, to write. */
static inline bool sysmain_settle(const bool *in, const uint32_t *rank, int n, int *id, uint32_t *r)
{
    int p = sysmain_pick(in, rank, n);
    if (p < 0) return false;
    bool need = rank[p] == 0;
    for (int i = 0; i < n && !need; i++) need = in[i] && i != p && rank[i] == rank[p];
    if (need) *id = p, *r = rank[p] + 1;
    return need;
}
