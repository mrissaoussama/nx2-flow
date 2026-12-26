// Reads of a file that a PC serves (the "NXN1" protocol, remote.c), with more than one request on its way at a time: the PC
// answers them in the order they were asked, so its next answer is already coming while the last one is taken in. Four choices,
// each as it always was when it is left alone (1, 256 KB, nothing, no):
//   at_once   how many requests are on their way at a time
//   window    how many bytes past a game that reads in a row are read before it asks
//   piece     how many bytes one request asks for (the companion answers up to 1 MB)
//   straight  what comes is received in the reader's own memory, not in a buffer first (na_read's last argument: the caller
//             knows which memory the console's sockets can fill)
// One place for the game loader (remote.c) and for the menu, which measures them (menu/source/pc_switch.cpp). It knows no socket
// and no C library but memcpy and memcmp: a test runs it on a computer (loader/tests/net_ahead_test.c).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define NA_BLOCK 0x40000u        // (a block read ahead, and the buffer that is received in)
#define NA_BLOCKS 16u            // (4 MB ahead at most)
#define NA_MOST_AT_ONCE 8u
#define NA_MOST_PIECE 0x100000u  // (what the companion answers at most)

typedef struct {
    char magic[4];
    uint32_t operation;
    uint64_t offset;
    uint32_t size, zero;
} NaRequest;
typedef struct {
    char magic[4];
    uint32_t status;
    uint64_t size;
} NaReply;

typedef struct {
    // given by the one who uses it
    int (*send)(void *ctx, const void *bytes, size_t size);  // all of it: 0, or not 0
    long (*recv)(void *ctx, void *bytes, size_t size);       // some of it: how many bytes, or 0 or less
    void *ctx;
    uint8_t *bounce;  // NA_BLOCK bytes
    uint8_t *ring;    // `window` bytes, or NULL: nothing is read ahead
    uint32_t at_once, piece, window;
    // what is read ahead: `count` blocks of a file in a row from `ring_at`, the first in the ring's place `first`. The first
    // `full` of them are here, the others were asked for
    int ring_file;
    uint64_t ring_at, ring_end;  // (ring_end: the file's size)
    uint32_t first, count, full;
    uint32_t idle_for;           // (reads since one was answered from it)
    int wanted;                  // (more is to be read ahead)
    // who reads in a row: the last places read from
    struct {
        int file;
        uint64_t next;
        uint32_t streak, seen;
    } rows[4];
    uint32_t clock;
    uint64_t from_ring;  // (bytes that were here before they were asked for)
} NetAhead;

static inline void na_choose(NetAhead *n, uint32_t at_once, uint32_t piece, uint32_t window) {
    n->at_once = at_once < 1 ? 1 : at_once > NA_MOST_AT_ONCE ? NA_MOST_AT_ONCE : at_once;
    n->piece = piece < 0x1000 ? NA_BLOCK : piece > NA_MOST_PIECE ? NA_MOST_PIECE : piece;
    n->window = window > NA_BLOCK * NA_BLOCKS ? NA_BLOCK * NA_BLOCKS : window / NA_BLOCK * NA_BLOCK;
}
// Nothing is here and nothing is on its way: a new connection.
static inline void na_reset(NetAhead *n) {
    n->ring_file = -1, n->first = n->count = n->full = 0, n->wanted = 0, n->idle_for = 0;
    for (int k = 0; k < 4; k++) n->rows[k].file = -1, n->rows[k].streak = n->rows[k].seen = 0, n->rows[k].next = 0;
}

static inline int na_take(NetAhead *n, void *to, uint64_t size) {
    uint8_t *p = (uint8_t *)to;
    while (size) {
        const long k = n->recv(n->ctx, p, (size_t)size);
        if (k <= 0) return -1;
        p += k, size -= (uint64_t)k;
    }
    return 0;
}
static inline int na_head(NetAhead *n, uint64_t size) {
    NaReply r;
    return na_take(n, &r, sizeof r) || memcmp(r.magic, "NXN1", 4) || r.status || r.size != size ? -1 : 0;
}
static inline NaRequest na_request(uint64_t at, uint32_t size) {
    NaRequest q = {{'N', 'X', 'N', '1'}, 2, at, size, 0};
    return q;
}

static inline uint32_t na_block_size(const NetAhead *n, uint32_t k) {
    const uint64_t left = n->ring_end - (n->ring_at + (uint64_t)k * NA_BLOCK);
    return left < NA_BLOCK ? (uint32_t)left : NA_BLOCK;
}
static inline uint8_t *na_block(const NetAhead *n, uint32_t k) {
    return n->ring + (uint64_t)((n->first + k) % (n->window / NA_BLOCK)) * NA_BLOCK;
}
static inline int na_fill_one(NetAhead *n) {
    const uint32_t size = na_block_size(n, n->full);
    if (na_head(n, size) || na_take(n, na_block(n, n->full), size)) return -1;
    n->full++;
    return 0;
}
// What was asked for ahead is taken in: before another file is opened, or a read that isn't in it. 0, or -1 (it broke).
static inline int na_drain(NetAhead *n) {
    while (n->full < n->count)
        if (na_fill_one(n)) return -1;
    return 0;
}

// Bytes of the file that is open, asked for and taken in: `straight` in the reader's memory, or in the buffer first.
static inline int na_direct(NetAhead *n, uint64_t at, uint8_t *to, uint64_t size, int straight) {
    uint64_t ask_at = at, ask_left = size;
    uint32_t sizes[NA_MOST_AT_ONCE], oldest = 0, waiting = 0;
    while (size) {
        NaRequest q[NA_MOST_AT_ONCE];
        uint32_t nq = 0;
        while (ask_left && waiting < n->at_once) {
            const uint32_t s = ask_left > n->piece ? n->piece : (uint32_t)ask_left;
            q[nq++] = na_request(ask_at, s);
            sizes[(oldest + waiting++) % NA_MOST_AT_ONCE] = s;
            ask_at += s, ask_left -= s;
        }
        if (nq && n->send(n->ctx, q, nq * sizeof q[0])) return -1;
        const uint32_t s = sizes[oldest];
        oldest = (oldest + 1) % NA_MOST_AT_ONCE, waiting--;
        if (na_head(n, s)) return -1;
        if (straight) {
            if (na_take(n, to, s)) return -1;
        } else {
            for (uint32_t got = 0; got < s;) {
                const uint32_t left = s - got;
                const long k = n->recv(n->ctx, n->bounce, left > NA_BLOCK ? NA_BLOCK : left);
                if (k <= 0) return -1;
                memcpy(to + got, n->bounce, (size_t)k);
                got += (uint32_t)k;
            }
        }
        to += s, size -= s;
    }
    return 0;
}

// A read of `file`, which the PC has open (`file_size` bytes). 0, or -1: the connection is to be dropped, and na_reset called.
static inline int na_read(NetAhead *n, int file, uint64_t file_size, uint64_t at, void *to_, uint64_t size, int straight) {
    uint8_t *to = (uint8_t *)to_;
    const int ahead = n->ring && n->window;
    if (!ahead) return na_direct(n, at, to, size, straight);
    const uint64_t end = at + size;
    // who this is: one of the last ones, going on where it stopped (or just past it), or a new one in the oldest's place
    int row = -1, old = 0;
    n->clock++;
    for (int k = 0; k < 4; k++) {
        if (n->rows[k].file == file && at >= n->rows[k].next && at - n->rows[k].next <= 0x10000) row = k;
        if (n->rows[k].seen < n->rows[old].seen) old = k;
    }
    if (row < 0) row = old, n->rows[row].file = file, n->rows[row].streak = 0;
    n->rows[row].streak++, n->rows[row].next = end, n->rows[row].seen = n->clock;
    int mine = 0;
    if (n->count && n->ring_file == file && at >= n->ring_at && at < n->ring_at + (uint64_t)n->count * NA_BLOCK && at < n->ring_end) {
        mine = 1;
        while (n->count) {
            const uint32_t have = na_block_size(n, 0);
            const uint64_t block_end = n->ring_at + have;
            if (!n->full && na_fill_one(n)) return -1;
            if (size && at < block_end) {
                const uint64_t in = at - n->ring_at, k = size < have - in ? size : have - in;
                memcpy(to, na_block(n, 0) + in, (size_t)k);
                to += k, at += k, size -= k, n->from_ring += k;
            }
            if (at < block_end) break;  // (the rest of it is the next read's)
            n->first = (n->first + 1) % (n->window / NA_BLOCK), n->ring_at += NA_BLOCK, n->count--, n->full--;
            if (!size) break;
        }
    }
    n->idle_for = mine ? 0 : n->idle_for + 1;
    if (size && (na_drain(n) || na_direct(n, at, to, size, straight))) return -1;
    // more of it ahead: when it reads in a row, and what is ahead is its own, or nobody's by now
    if (n->rows[row].streak >= 3 && (mine || !n->count || n->idle_for >= 8)) {
        if (!mine || !n->count) {
            if (na_drain(n)) return -1;
            n->ring_file = file, n->ring_at = end, n->ring_end = file_size, n->first = n->count = n->full = 0;
        }
        n->wanted = 1;
    }
    return 0;
}

// Something read ahead, while nobody asks: one block of it at the most, so that a read that comes waits for no more than that.
// `file`: the one the PC has open. 1: there is more to do. 0: there isn't. -1: the connection is to be dropped, and na_reset called.
static inline int na_idle(NetAhead *n, int file) {
    if (!n->wanted || !n->ring || !n->window || file != n->ring_file) return 0;
    NaRequest q[NA_MOST_AT_ONCE];
    uint32_t nq = 0;
    while (n->count < n->window / NA_BLOCK && n->count - n->full < n->at_once && n->ring_at + (uint64_t)n->count * NA_BLOCK < n->ring_end) {
        q[nq++] = na_request(n->ring_at + (uint64_t)n->count * NA_BLOCK, na_block_size(n, n->count));
        n->count++;
    }
    if (nq && n->send(n->ctx, q, nq * sizeof q[0])) return -1;
    if (n->full == n->count) {
        n->wanted = 0;
        return 0;
    }
    return na_fill_one(n) ? -1 : 1;
}
