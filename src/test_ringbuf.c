/*
 * ringbuf 自测：功能正确性 + 溢出语义 + 双线程并发压测
 *
 * 编译：make test_ringbuf
 * 运行：./test_ringbuf [总字节数，默认 10000000]
 *
 * 并发部分用 TSan 再跑一遍见 make tsan —— 普通压测跑通只说明这次没触发，
 * 不能说明没有数据竞争。
 */
#define _POSIX_C_SOURCE 200809L

#include "ringbuf.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_fail;

#define CHECK(cond, fmt, ...)                                        \
    do {                                                             \
        if (!(cond)) {                                               \
            g_fail++;                                                \
            printf("  [FAIL] " fmt "\n", ##__VA_ARGS__);             \
        }                                                            \
    } while (0)

/* ---------------------------------------------------------------- 1. 参数 */

static void test_invalid_args(void)
{
    uint8_t mem[32];
    ringbuf_t rb;

    printf("[1] 参数与容量约束\n");
    CHECK(!ringbuf_init(NULL, mem, 32), "rb 为 NULL 应失败");
    CHECK(!ringbuf_init(&rb, NULL, 32), "buf 为 NULL 应失败");
    CHECK(!ringbuf_init(&rb, mem, 0), "cap 为 0 应失败");
    /* 掩码取模要求 cap 是 2 的幂，否则会被静默接受并越界/算错 */
    CHECK(!ringbuf_init(&rb, mem, 24), "cap 非 2 的幂应失败");
    CHECK(ringbuf_init(&rb, mem, 32), "cap 为 32 应成功");
    CHECK(ringbuf_capacity(&rb) == 32, "capacity 应为 32");
    CHECK(ringbuf_is_empty(&rb), "初始应为空");
    CHECK(ringbuf_free(&rb) == 32, "初始可写 32 字节");
    printf("    通过\n");
}

/* ------------------------------------------------------------ 2. 单线程绕圈 */

static void test_wrap_single_thread(void)
{
    uint8_t mem[16];
    ringbuf_t rb;
    ringbuf_init(&rb, mem, sizeof(mem));

    printf("[2] 单线程反复绕圈（容量 16，写入 100000 字节）\n");

    unsigned      seq       = 0;   /* 已写入的全局字节序号 */
    unsigned char expect    = 0;
    size_t        got_total = 0;
    int           bad       = -1;

    while (seq < 100000) {
        size_t chunk = (seq % 7) + 1;          /* 1..7 字节，故意不对齐 */
        if (chunk > 100000 - seq)
            chunk = 100000 - seq;              /* 收尾别写过头 */
        uint8_t tmp[8];
        for (size_t i = 0; i < chunk; i++)
            tmp[i] = (uint8_t)((seq + i) & 0xFF);

        size_t space = ringbuf_free(&rb);
        if (space == 0) {
            uint8_t out[8];
            size_t  got = ringbuf_read(&rb, out, sizeof(out));
            for (size_t i = 0; i < got && bad < 0; i++, got_total++)
                if (out[i] != expect++)
                    bad = (int)seq;
            continue;
        }
        if (chunk > space)
            chunk = space;

        size_t w = ringbuf_write(&rb, tmp, chunk);
        CHECK(w == chunk, "写入应完整（要 %zu 得 %zu）", chunk, w);
        seq += (unsigned)w;

        uint8_t out[4];
        size_t  got = ringbuf_read(&rb, out, (seq % 3) + 1);
        for (size_t i = 0; i < got && bad < 0; i++, got_total++)
            if (out[i] != expect++)
                bad = (int)seq;
    }

    uint8_t out[32];
    size_t  got;
    while ((got = ringbuf_read(&rb, out, sizeof(out))) > 0)
        for (size_t i = 0; i < got && bad < 0; i++, got_total++)
            if (out[i] != expect++)
                bad = (int)seq;

    CHECK(bad < 0, "第 %d 字节处内容错位", bad);
    CHECK(got_total == 100000, "读出的总字节数应为 100000，实际 %zu", got_total);
    CHECK(ringbuf_overflow_count(&rb) == 0, "不该有溢出");
    printf("    通过\n");
}

/* ---------------------------------------------------------------- 3. 溢出 */

static void test_overflow(void)
{
    uint8_t mem[16];
    ringbuf_t rb;
    ringbuf_init(&rb, mem, sizeof(mem));

    printf("[3] 溢出语义（drop-newest）\n");

    uint8_t in[32], out[32];
    for (int i = 0; i < 32; i++)
        in[i] = (uint8_t)i;

    size_t w = ringbuf_write(&rb, in, 24);      /* 只能进 16 */
    CHECK(w == 16, "应写入 16 字节，实际 %zu", w);
    CHECK(ringbuf_is_full(&rb), "写满后应 is_full");
    CHECK(ringbuf_size(&rb) == 16, "已存应为 16");

    /* 满了以后单字节写入：返回 false，overflow 再加 1 */
    CHECK(!ringbuf_put(&rb, 0xAA), "满时 put 应返回 false");

    /* 丢的是新数据：保留的是前 16 个，第 16 个才是被丢的第一字节 */
    size_t r = ringbuf_read(&rb, out, sizeof(out));
    CHECK(r == 16, "应读出 16 字节，实际 %zu", r);
    CHECK(out[0] == 0 && out[15] == 15, "保留的应是前 16 字节");

    uint32_t of = ringbuf_overflow_count(&rb);
    CHECK(of == 9, "overflow 应为 8（写 24 只进 16）+ 1（满时 put），实际 %u", of);
    printf("    通过（overflow = %u）\n", of);
}

/* ---------------------------------------------------------------- 4. 并发 */

#define CAP_BYTES   (1u << 16)      /* 64 KB，2 的幂 */
#define CHUNK       512             /* 每次搬运的字节数 */

static ringbuf_t      g_rb;
static _Atomic bool   g_done;
static size_t         g_total;      /* 生产端要发的总字节数 */
static size_t         g_produced;
static size_t         g_consumed;
static int            g_bad_at = -1;/* 第一个错位的位置 */

static void *producer(void *arg)
{
    (void)arg;
    uint8_t tmp[CHUNK];

    for (size_t sent = 0; sent < g_total; ) {
        size_t chunk = CHUNK;
        if (chunk > g_total - sent)
            chunk = g_total - sent;

        for (size_t i = 0; i < chunk; i++)
            tmp[i] = (uint8_t)((sent + i) & 0xFF);

        /* 关键：生产者是 head 的唯一写者，free() 的快照只会变大，
         * 所以「先问空间、再写不超过它」一定不会写短，也就不会计入 overflow。 */
        size_t space = ringbuf_free(&g_rb);
        if (space < chunk) {
            sched_yield();
            continue;
        }

        size_t w = ringbuf_write(&g_rb, tmp, chunk);
        sent += w;
        g_produced = sent;
    }

    atomic_store_explicit(&g_done, true, memory_order_release);
    return NULL;
}

static void *consumer(void *arg)
{
    (void)arg;
    uint8_t tmp[CHUNK];

    for (;;) {
        size_t r = ringbuf_read(&g_rb, tmp, sizeof(tmp));

        for (size_t i = 0; i < r; i++) {
            if (tmp[i] != (uint8_t)((g_consumed + i) & 0xFF) && g_bad_at < 0)
                g_bad_at = (int)(g_consumed + i);
        }
        g_consumed += r;

        if (r == 0) {
            if (atomic_load_explicit(&g_done, memory_order_acquire) &&
                ringbuf_is_empty(&g_rb))
                break;
            sched_yield();
        }
    }
    return NULL;
}

static void test_concurrent(void)
{
    static uint8_t mem[CAP_BYTES];

    printf("[4] 双线程并发：%zu 字节，环容量 %u 字节\n", g_total, CAP_BYTES);

    ringbuf_init(&g_rb, mem, sizeof(mem));
    atomic_init(&g_done, false);
    g_produced = g_consumed = 0;
    g_bad_at   = -1;

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    pthread_t tp, tc;
    pthread_create(&tc, NULL, consumer, NULL);
    pthread_create(&tp, NULL, producer, NULL);
    pthread_join(tp, NULL);
    pthread_join(tc, NULL);

    clock_gettime(CLOCK_MONOTONIC, &t1);
    double sec = (double)(t1.tv_sec - t0.tv_sec) +
                 (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;

    CHECK(g_bad_at < 0, "第 %d 字节处内容错位（说明有竞争或搬运错误）", g_bad_at);
    CHECK(g_consumed == g_total, "消费 %zu 应等于生产 %zu", g_consumed, g_total);
    CHECK(ringbuf_overflow_count(&g_rb) == 0, "用法正确时不该触发溢出");

    printf("    通过：%.2f s，%.1f MB/s，%zu 字节逐字节校验一致\n",
           sec, (double)g_total / sec / (1024.0 * 1024.0), g_total);
}

int main(int argc, char **argv)
{
    g_total = (argc > 1) ? (size_t)strtoull(argv[1], NULL, 10) : 10000000u;
    if (g_total == 0)
        g_total = 10000000u;

    printf("=== ringbuf 自测 ===\n");
    test_invalid_args();
    test_wrap_single_thread();
    test_overflow();
    test_concurrent();

    printf("=== %s（失败 %d 项）===\n", g_fail ? "FAILED" : "ALL PASS", g_fail);
    return g_fail ? 1 : 0;
}
