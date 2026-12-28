/*
 * memcheck: ogles2/runtime.c's memcpy, memmove and memset against byte
 * loops, for every start address within a long word, the lengths 0 to 200
 * and some longer ones, and every overlap up to 40 bytes either way; memcmp
 * with a difference at every place; and their speed. Package m10-2. Run after
 * a change of runtime.c.   usage: memcheck
 */
#include <stdio.h>
#include <devices/timer.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/timer.h>
#define memcpy rt_memcpy
#define memmove rt_memmove
#define memset rt_memset
#define memcmp rt_memcmp
#define strlen rt_strlen
#define strcpy rt_strcpy
#define strcat rt_strcat
#define strncat rt_strncat
#define strchr rt_strchr
#define strrchr rt_strrchr
#define strcmp rt_strcmp
#define strncmp rt_strncmp
#define strstr rt_strstr
#define strncpy rt_strncpy
#include "../../ogles2/runtime.c"

struct Device *TimerBase;
static unsigned char a[4096], b[4096], c[4096];
static unsigned long bad;

static void check(const char *what, unsigned long d, unsigned long s, unsigned long n)
{
    unsigned long i;
    for (i = 0; i < sizeof(b); i++)
        if (b[i] != c[i]) {
            if (bad++ < 10)
                printf("%s dst %lu src %lu n %lu: byte %lu is %u, not %u\n", what, d, s, n, i, b[i], c[i]);
            return;
        }
}

static double now(void)
{
    struct EClockVal v;
    ULONG f = ReadEClock(&v);
    return ((double)v.ev_hi * 4294967296.0 + v.ev_lo) * 1e9 / f;
}

int main(void)
{
    static const unsigned long more[] = {255, 256, 257, 511, 512, 515, 1024, 1027, 2000};
    struct MsgPort *port = CreateMsgPort();
    struct timerequest *req = port ? (struct timerequest *)CreateIORequest(port, sizeof(*req)) : 0;
    unsigned long d, s, n, i, k, tests = 0;
    unsigned char *big = AllocVec(1048576 + 64, MEMF_FAST), *to = AllocVec(1048576 + 64, MEMF_FAST);
    if (!req || OpenDevice("timer.device", UNIT_ECLOCK, (struct IORequest *)req, 0) || !big || !to)
        return 20;
    TimerBase = req->tr_node.io_Device;
    for (i = 0; i < sizeof(a); i++)
        a[i] = (unsigned char)(i * 7 + (i >> 8) * 13 + 1);
    for (d = 0; d < 4; d++)
        for (s = 0; s < 4; s++)
            for (k = 0; k < 201 + 9; k++) {
                n = k <= 200 ? k : more[k - 201];
                for (i = 0; i < sizeof(b); i++)
                    b[i] = c[i] = 0xEE;
                for (i = 0; i < n; i++)
                    c[64 + d + i] = a[32 + s + i];
                if (rt_memcpy(b + 64 + d, a + 32 + s, n) != b + 64 + d)
                    bad++;
                check("memcpy", d, s, n);
                tests++;
                if (s)
                    continue;
                for (i = 0; i < sizeof(b); i++)
                    b[i] = c[i] = 0xEE;
                for (i = 0; i < n; i++)
                    c[64 + d + i] = 0x5A;
                rt_memset(b + 64 + d, 0x15A, n);
                check("memset", d, s, n);
                tests++;
            }
    for (s = 60; s < 64; s++)
        for (d = s - 40; d <= s + 40; d++)
            for (k = 0; k < 100; k++) {
                n = k < 80 ? k : 80 + (k - 80) * 37;
                for (i = 0; i < 1200; i++)
                    b[i] = c[i] = a[i];
                for (i = 1200; i < sizeof(b); i++)
                    b[i] = c[i] = 0;
                if (n) {
                    unsigned char t[1024];
                    for (i = 0; i < n; i++)
                        t[i] = c[s + i];
                    for (i = 0; i < n; i++)
                        c[d + i] = t[i];
                }
                rt_memmove(b + d, b + s, n);
                check("memmove", d, s, n);
                tests++;
            }
    for (d = 0; d < 4; d++)
        for (s = 0; s < 4; s++)
            for (n = 0; n < 41; n++) {
                for (i = 0; i < n + 8; i++)
                    b[d + i] = c[s + i] = a[i];
                b[d + n] = 1; /* past the end: not looked at */
                c[s + n] = 2;
                if (rt_memcmp(b + d, c + s, n))
                    bad++;
                for (i = 0; i < n; i++) {
                    unsigned char was = b[d + i];
                    b[d + i] = (unsigned char)(was ^ 0x80);
                    k = (unsigned long)(b[d + i] > c[s + i]);
                    if ((rt_memcmp(b + d, c + s, n) > 0) != k || (rt_memcmp(c + s, b + d, n) < 0) != k) {
                        if (bad++ < 10)
                            printf("memcmp %lu %lu n %lu: a difference at %lu\n", d, s, n, i);
                    }
                    b[d + i] = was;
                    tests++;
                }
            }
    printf("%s: %lu checks, %lu wrong\n", bad ? "FAIL" : "PASS", tests, bad);
    for (k = 0; k < 7; k++) {
        static const char *const name[] = {"memcpy 64K", "memcpy 64K odd source", "memmove 64K up", "memset 64K",
                                           "memset 1M", "memcpy 32", "memset 32"};
        double t = now();
        unsigned long r = k == 4 ? 20 : k > 4 ? 20000 : 200, len = k == 4 ? 1048576 : k > 4 ? 32 : 65536;
        for (i = 0; i < r; i++)
            switch (k) {
            case 0: case 5: rt_memcpy(to, big, len); break;
            case 1: rt_memcpy(to, big + 1, len); break;
            case 2: rt_memmove(big + 32, big, len); break;
            default: rt_memset(to, 0, len); break;
            }
        t = now() - t;
        printf("%-22s %8ld ns a call, %ld ps a byte\n", name[k], (long)(t / r), (long)(t * 1000 / r / len));
    }
    CloseDevice((struct IORequest *)req);
    return bad ? 10 : 0;
}
