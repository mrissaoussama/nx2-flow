// net_ahead.h on a computer: against a pretend PC that answers in order, and breaks when it is told to.
//   gcc -O2 -Wall -Wextra -o net_ahead_test net_ahead_test.c && ./net_ahead_test
// With an address, a port and a path, against a PC that serves (the companion), whose bytes are compared with a file's here:
//   ./net_ahead_test <address> <port> <path there> <file here>        (Windows: add -lws2_32)
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif
#include "../runtime/net_ahead.h"

#define CHECK(x) do { if (!(x)) { printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static uint32_t seed = 1;
static uint32_t rnd(uint32_t most) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % most; }

// ---- the pretend PC: files whose bytes are known by their place, and the answers it owes
#define QUEUE 64
static uint64_t file_size[3] = {9000001, 3 * NA_BLOCK, 100};
static int opened = -1;
static struct { int file; uint64_t at; uint32_t size, sent; } owes[QUEUE];
static uint32_t owe_first, owe_count, owe_most;
static long budget = -1;  // (bytes until it breaks; -1: it doesn't)
static uint8_t byte_of(int file, uint64_t at) { return (uint8_t)((at * 2654435761u >> 13) + (uint64_t)file * 77 + at); }
static int pc_send(void *ctx, const void *b, size_t n) {
    (void)ctx;
    CHECK(n % sizeof(NaRequest) == 0);
    const NaRequest *q = b;
    for (size_t k = 0; k < n / sizeof *q; k++) {
        CHECK(!memcmp(q[k].magic, "NXN1", 4) && q[k].operation == 2 && q[k].size && q[k].size <= NA_MOST_PIECE);
        CHECK(q[k].offset + q[k].size <= file_size[opened]);
        CHECK(owe_count < QUEUE);
        const uint32_t w = (owe_first + owe_count++) % QUEUE;
        owes[w].file = opened, owes[w].at = q[k].offset, owes[w].size = q[k].size, owes[w].sent = 0;
        if (owe_count > owe_most) owe_most = owe_count;
    }
    return 0;
}
static long pc_recv(void *ctx, void *b, size_t n) {
    (void)ctx;
    CHECK(owe_count);  // (nothing was asked: this would wait for ever)
    if (!budget) return -1;
    const uint32_t w = owe_first % QUEUE, whole = 16 + owes[w].size;
    NaReply r = {{'N', 'X', 'N', '1'}, 0, owes[w].size};
    size_t k = 0, most = 1 + rnd(200000);
    for (; k < n && k < most && owes[w].sent < whole && budget; k++, owes[w].sent++) {
        ((uint8_t *)b)[k] = owes[w].sent < 16 ? ((uint8_t *)&r)[owes[w].sent] : byte_of(owes[w].file, owes[w].at + owes[w].sent - 16);
        if (budget > 0) budget--;
    }
    if (owes[w].sent == whole) owe_first++, owe_count--;
    return k ? (long)k : -1;
}
static uint8_t bounce[NA_BLOCK], ring[NA_BLOCK * NA_BLOCKS], out[5000000];
static NetAhead net(uint32_t at_once, uint32_t piece, uint32_t window) {
    NetAhead n = {0};
    n.send = pc_send, n.recv = pc_recv, n.bounce = bounce, n.ring = window ? ring : NULL;
    na_choose(&n, at_once, piece, window);
    na_reset(&n);
    owe_first = owe_count = 0, opened = 0, budget = -1;
    return n;
}
static void read_right(NetAhead *n, int file, uint64_t at, uint64_t size, int straight) {
    if (opened != file) {
        CHECK(!na_drain(n) && !owe_count);
        opened = file;
    }
    memset(out, 0xAA, size + 1);
    CHECK(!na_read(n, file, file_size[file], at, out, size, straight));
    for (uint64_t k = 0; k < size; k++) CHECK(out[k] == byte_of(file, at + k));
    CHECK(out[size] == 0xAA);
}

static void pretend(void) {
    static const uint32_t once[] = {1, 2, 4, 8}, pieces[] = {NA_BLOCK, NA_MOST_PIECE}, windows[] = {0, 1u << 20, 2u << 20, 4u << 20};
    for (int a = 0; a < 4; a++)
        for (int p = 0; p < 2; p++)
            for (int w = 0; w < 4; w++) {
                NetAhead n = net(once[a], pieces[p], windows[w]);
                // in a row, small and large, to the file's very end
                for (int round = 0; round < 2; round++) {
                    const uint32_t step = round ? 1500000 : 65536;
                    for (uint64_t at = 0; at < file_size[0]; at += step) {
                        const uint64_t left = file_size[0] - at;
                        read_right(&n, 0, at, left < step ? left : step, round);
                        for (int k = (int)rnd(4); k-- && na_idle(&n, opened) > 0;) {}
                    }
                }
                if (windows[w]) CHECK(n.from_ring > file_size[0] / 2);
                else CHECK(!n.from_ring);
                // anywhere, some of it in a row, two at a time by turns, files changed in between
                uint64_t next[2] = {0, 4000000};
                for (int k = 0; k < 400; k++) {
                    const int file = rnd(12) ? 0 : 1 + (int)rnd(2), who = (int)rnd(2);
                    uint64_t size = 1 + rnd(rnd(3) ? 70000 : 900000), at;
                    if (size > file_size[file]) size = file_size[file];
                    if (file || !rnd(6)) at = rnd((uint32_t)(file_size[file] - size + 1));
                    else at = next[who] + size > file_size[0] ? 0 : next[who], next[who] = at + size;
                    read_right(&n, file, at, size, (int)rnd(2));
                    for (int j = (int)rnd(5); j-- && na_idle(&n, opened) > 0;) {}
                }
                CHECK(!na_drain(&n) && !owe_count);
                CHECK(owe_most <= once[a]);
                opened = 0, na_reset(&n);
                // broken anywhere: said, and right again once connected anew
                for (int k = 0; k < 60; k++) {
                    budget = rnd(3000000);
                    uint64_t at = 0;
                    int broke = 0;
                    while (!broke && at + 100000 <= file_size[0]) {
                        broke = na_read(&n, 0, file_size[0], at, out, 100000, k & 1) != 0;
                        for (uint64_t j = 0; !broke && j < 100000; j += 97) CHECK(out[j] == byte_of(0, at + j));
                        at += 100000;
                        while (!broke && rnd(3)) {
                            const int more = na_idle(&n, 0);
                            broke = more < 0;
                            if (more <= 0) break;
                        }
                    }
                    CHECK(broke);
                    na_reset(&n), owe_first = owe_count = 0, budget = -1;
                    read_right(&n, 0, rnd(5000000), 300000, 0);
                }
                owe_most = 0;
            }
    printf("net_ahead: all right\n");
}

// ---- a PC that serves
static int s;
static double now(void) { struct timespec t; timespec_get(&t, TIME_UTC); return (double)t.tv_sec + t.tv_nsec / 1e9; }
static int sock_send(void *ctx, const void *b, size_t n) { (void)ctx; return send(s, b, (int)n, 0) == (long)n ? 0 : -1; }
static long sock_recv(void *ctx, void *b, size_t n) { (void)ctx; return recv(s, b, (int)n, 0); }
static void served(char **v) {
#ifdef _WIN32
    WSADATA d;
    WSAStartup(0x202, &d);
#endif
    s = (int)socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in to = {0};
    to.sin_family = AF_INET, to.sin_port = htons((unsigned short)atoi(v[2])), to.sin_addr.s_addr = inet_addr(v[1]);
    int on = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof on);
    CHECK(!connect(s, (struct sockaddr *)&to, sizeof to));
    NaRequest q = {{'N', 'X', 'N', '1'}, 1, 0, (uint32_t)strlen(v[3]), 0};
    CHECK(!sock_send(NULL, &q, sizeof q) && !sock_send(NULL, v[3], strlen(v[3])));
    NetAhead n = net(1, NA_BLOCK, 0);
    n.send = sock_send, n.recv = sock_recv;
    NaReply r;
    CHECK(!na_take(&n, &r, sizeof r) && !r.status);
    FILE *f = fopen(v[4], "rb");
    CHECK(f);
    static uint8_t want[4u << 20], got[4u << 20];
    const uint64_t region = r.size < (64u << 20) ? r.size : 64u << 20;
    static const uint32_t form[][4] = {{1, 256, 0, 0}, {2, 256, 0, 0}, {4, 256, 0, 0}, {8, 256, 0, 0}, {4, 1024, 0, 0}, {4, 256, 0, 1}, {4, 256, 2, 0}};
    for (int small = 0; small < 2; small++)
        for (int k = 0; k < 7; k++) {
            na_choose(&n, form[k][0], form[k][1] << 10, form[k][2] << 20);
            na_reset(&n), n.ring = form[k][2] ? ring : NULL;
            const uint32_t step = small ? 0x10000 : sizeof got;
            uint64_t at = 0, sum = 0;
            double t = 0;
            for (; at + step <= region && t < 3; at += step, sum += step) {
                const double b = now();
                CHECK(!na_read(&n, 0, r.size, at, got, step, (int)form[k][3]));
                t += now() - b;
                const double c = now();
                CHECK(na_idle(&n, 0) >= 0);
                t += now() - c;
                fseek(f, (long)at, SEEK_SET);
                CHECK(fread(want, 1, step, f) == step && !memcmp(want, got, step));
            }
            CHECK(!na_drain(&n));
            printf("%s reads: %u at once, %u KB, %u MB ahead%s: %.0f MB/s, right\n", small ? "64 KB" : "4 MB", form[k][0], form[k][1], form[k][2], form[k][3] ? ", straight" : "", sum / 1e6 / t);
        }
    fclose(f);
}

int main(int c, char **v) {
    if (c == 5) served(v);
    else pretend();
    return 0;
}
