/*
 * canhub M2.0 · 最简接收器
 *
 * 目标：从 vcan0 收帧，把 ID / DLC / 原始字节打印出来。
 *
 * M2.1 起改用 epoll 同时监听多张网卡。
 *
 * 用法：
 *   ./can_epoll can0               # 只听一张卡（板子上用）
 *   ./can_epoll vcan0 vcan1        # 双卡
 *   ./can_epoll -o run.log can0    # 顺手把帧写进日志文件
 *   ./can_epoll                    # 不传网卡名 → 打印用法后退出（不再默认 vcan0/vcan1）
 *
 * 造数据：
 *   cangen vcan0 -g 100       # 每 100ms 发一帧随机数据
 *
 * 这段代码里有四步，每一步对应一个系统调用：
 *   1. socket(PF_CAN, SOCK_RAW, CAN_RAW)  —— 开一个 CAN 套接字
 *   2. ioctl(SIOCGIFINDEX)                —— 用网卡名换 ifindex（套接字不认名字，只认编号）
 *   3. bind()                             —— 把套接字绑到这张网卡上
 *   4. read()                             —— 等帧，收到一个 struct can_frame
 *
 * 每一步都可能失败，全都要判。这就是 M2 和玩具代码的区别。
 */

/*
 * 这个 define 必须放在所有 include 之前，否则 -std=c11 下
 * <net/if.h> 不会暴露 struct ifreq 和 IFNAMSIZ：
 *   error: storage size of 'ifr' isn't known
 * 原因：严格 C 模式下 glibc 隐藏了 BSD/POSIX 之外的扩展接口，
 *      ifreq 属于后者，要显式声明"我要用这些扩展"。
 */
#define _DEFAULT_SOURCE

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>          /* fcntl / F_GETFL / O_NONBLOCK：把 socket 设成非阻塞 */
#include <net/if.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <sys/epoll.h>

#include "canlog.h"
#include "ringbuf.h"

/*
 * 收到 Ctrl-C / SIGTERM 时不要立刻死，先把日志正常关掉。
 *
 * 为什么必须做这件事：
 *   第一次实测时用 `timeout 2 ./can_receiver -o run.log` 跑，
 *   得到一个 0 字节的文件 —— 因为 SIGTERM 直接终止了进程，
 *   canlog_close_write 根本没执行，文件头里的 count 也没回填。
 *   现场调试时你会无数次 kill 采集进程，不做这个处理，日志基本全丢。
 *
 * 关键细节：这里不能设 SA_RESTART，否则 read() 会被自动重启，
 * 主循环没机会检查 g_stop，进程只能等到下一帧才退出。
 */
static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

#define MAX_SRC 8          /* 最多同时监听几张网卡，超了就报错，不做动态分配 */

struct can_src {
    int         fd;
    const char *name;
};

/* ------------------------------------------------------------------
 * 一帧在环形缓冲区里的样子
 *
 * 为什么不直接把 struct can_frame 塞进去：
 *   1. 时间戳必须在"读出来的那一刻"打，晚了测的就是排队延迟；
 *   2. 多张网卡混在一个 ringbuf 里，得记住这帧是从哪张卡来的。
 * 加起来 8(ts) + 1(src) + 1(dlc) + 2(对齐) + 16(can_frame) = 32 字节。
 * ---------------------------------------------------------------- */
struct ep_rec {
    uint64_t         ts_ns;
    uint8_t          src;
    uint8_t          dlc;
    uint8_t          _pad[2];
    struct can_frame f;
};

#define RB_RECS 4096
static uint8_t g_rb_mem[RB_RECS * sizeof(struct ep_rec)];   /* 128KB，静态分配，不调 malloc */

/* ------------------------------------------------------------------
 * 输出攒批
 *
 * 压测结论：极限速率下的瓶颈不是 epoll，是"每帧 4 次 printf + 1 次 fflush"。
 * 改成先 snprintf 进行缓冲，再 memcpy 进 8KB 大缓冲，攒满才 fwrite 一次，
 * 系统调用次数降到原来的千分之一。
 * ---------------------------------------------------------------- */
static char   g_out[8192];
static size_t g_out_len;

static void out_flush(void)
{
    if (g_out_len == 0)
        return;
    fwrite(g_out, 1, g_out_len, stdout);
    fflush(stdout);
    g_out_len = 0;
}

static int can_open(const char *ifname, int *ifindex_out)
{

/* --- 1. 开套接字 --- */
    int s = socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (s < 0) {
        perror("socket");
        return -1;
    }

/* --- 1.5 设成非阻塞 ---
 *
 * 为什么要设：
 *   水平触发 + 阻塞 read 的组合是"一次 epoll_wait 只读走一帧"，
 *   内核里堆了 1000 帧就得进出 epoll_wait 1000 次。
 *   设成非阻塞后可以 while(read()>0) 一直读到 EAGAIN，一次把内核抽干。
 *   注意：非阻塞只影响"没数据时的行为"，有数据照样能读。
 */
    int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0 || fcntl(s, F_SETFL, flags | O_NONBLOCK) < 0) {
        perror("fcntl O_NONBLOCK");
        close(s);
        return -1;
    }

    /* --- 2. 网卡名 → ifindex ---
     * 报错必须带上名字。之前用 perror("ioctl SIOCGIFINDEX")，
     * 板上试的是 "2" 还是 "can0" 完全看不出来，排查绕了一大圈。 */
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    if (ioctl(s, SIOCGIFINDEX, &ifr) < 0) {
        fprintf(stderr, "ioctl SIOCGIFINDEX(%s): %s\n", ifname, strerror(errno));
        close(s);
        return -1;
    }

    /* --- 3. 绑定到这张网卡 --- */
    struct sockaddr_can addr;
    memset(&addr, 0, sizeof(addr));
    addr.can_family  = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "bind(%s): %s\n", ifname, strerror(errno));
        close(s);
        return -1;
    }
    if (ifindex_out)
    *ifindex_out = ifr.ifr_ifindex;
    return s;
}

/* 从卡片下标反查网卡名。
 * rec 里只存了 src 下标（1 字节）而不是字符串指针（8 字节），
 * 因为 ringbuf 里一帧才 32 字节，能省就省。 */
static const char *src_name(const struct can_src *src, int nsrc, int idx)
{
    if (idx < 0 || idx >= nsrc)
        return "unknown";
    return src[idx].name;
}

int main(int argc, char **argv)
{
    const char *logpath = NULL;
    struct can_src src[MAX_SRC];
    int nsrc = 0;

    /* 参数：./can_epoll [-o 日志文件] [网卡名 ...] */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "-o 后面要跟日志文件名\n");
                return 1;
            }
            logpath = argv[++i];
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "未知选项: %s\n", argv[i]);
            return 1;
        } else {
            if (nsrc >= MAX_SRC) {
                fprintf(stderr, "最多监听 %d 张网卡\n", MAX_SRC);
                return 1;
            }
            src[nsrc++].name = argv[i];   /* 只存指针，argv 在进程结束前一直有效 */
        }
    }

    /* 一个网卡名都没给 → 直接报用法，不再默默默认 vcan0 + vcan1。
     *
     * 为什么去掉这个默认值：板上踩过一次，命令被拆坏后 can0 参数丢了，
     * 程序悄悄去开 vcan0，报 "No such device"，而错误信息里根本看不出
     * 它试的是哪张卡，白绕一圈。显式要求传名字，比猜更安全。
     */
    if (nsrc == 0) {
        fprintf(stderr,
                "用法: %s [-o 日志文件] 网卡名 [网卡名 ...]\n"
                "例:   %s can0\n"
                "      %s vcan0 vcan1\n"
                "      %s -o run.canlog can0\n",
                argv[0], argv[0], argv[0], argv[0]);
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT,  &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    /* 打印解析结果。
     * 参数里多出一个（比如误把 "2" 当成第二张网卡）一眼就能发现，
     * 不用等到 ioctl 报错再去猜。 */
    printf("监听 %d 张卡:", nsrc);
    for (int i = 0; i < nsrc; i++)
        printf(" %s", src[i].name);
    printf("\n");
    fflush(stdout);

    /* --- 1~3. 开套接字 + 绑网卡 --- */
    for (int i = 0; i < nsrc; i++) {
        int idx = 0;
        src[i].fd = can_open(src[i].name, &idx);
        if (src[i].fd < 0)
            return 1;
        printf("opened %-6s fd=%d ifindex=%d\n", src[i].name, src[i].fd, idx);
    }

    /* --- epoll 三件套之一、之二 --- */
    int ep = epoll_create1(0);
    if (ep < 0) {
        perror("epoll_create1");
        return 1;
    }

    for (int i = 0; i < nsrc; i++) {
        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.events  = EPOLLIN;        /* 只关心"可读" */
        ev.data.fd = src[i].fd;      /* 想让内核原样还给我的标签 */

        if (epoll_ctl(ep, EPOLL_CTL_ADD, src[i].fd, &ev) < 0) {
            perror("epoll_ctl ADD");
            return 1;
        }
        printf("registered %-6s fd=%d\n", src[i].name, src[i].fd);
    }

    
    /* --- 4. 日志（可选） --- */
    canlog_writer_t *log = NULL;
    if (logpath) {
        log = canlog_open_write(logpath);
        if (!log) {
            perror(logpath);
            return 1;
        }
    }

    /* --- 4.5 环形缓冲区 --- */
    ringbuf_t rb;
    if (!ringbuf_init(&rb, g_rb_mem, sizeof(g_rb_mem))) {
        fprintf(stderr, "ringbuf_init failed\n");
        return 1;
    }

    printf("listening on %s%s, Ctrl-C 退出\n",
           src[0].name, log ? "，日志写入中" : "");
    fflush(stdout);

    /* --- 5. epoll 主循环 --- */
    struct can_frame frame;
    unsigned long count   = 0;    /* 真正处理掉的帧数 */
    unsigned long dropped = 0;    /* ringbuf 满、被迫丢掉的帧数 */
    size_t        max_q   = 0;    /* 队列峰值字节数，用来看突发有多凶 */
    struct epoll_event events[8];
    char line[192];

    for (;;) {
        if (g_stop)
            break;

        int n = epoll_wait(ep, events, 8, -1);   /* -1 = 永久等，靠信号打断 */
        if (n < 0) {
            if (errno == EINTR)
                continue;                        /* Ctrl-C 打断，回顶部查 g_stop */
            perror("epoll_wait");
            break;
        }

        /* 外层循环 n 次 = 有 n 个 fd 就绪 */
        for (int i = 0; i < n; i++) {
            int fd = events[i].data.fd;

            /* fd 只是个整数，得靠 src[] 反查是哪张网卡 */
            int sidx = -1;
            for (int k = 0; k < nsrc; k++) {
                if (src[k].fd == fd) {
                    sidx = k;
                    break;
                }
            }

            /* 内层一直读到 EAGAIN：一次把内核 rcvbuf 抽干。
             * 这是 M2.2 相对 M2.1 的第一个改动 —— 原来一轮只读一帧。
             *
             * 但必须加预算上限！实测 3 路 cangen 满速灌时，read 永远有数据、
             * 永远返回不了 EAGAIN，于是这个内层循环永不退出，
             * 下面的消费代码根本轮不到执行 —— ringbuf 被灌满，
             * 一次测试丢掉 310 万帧（max_q=4096/4096 就是证据）。
             * 单线程里"读"和"处理"必须交替进行，谁都不能独占循环。 */
            int budget = 512;
            while (budget-- > 0) {
                ssize_t r = read(fd, &frame, sizeof(frame));
                if (r < 0) {
                    if (errno == EINTR)
                        continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK)
                        break;                       /* 内核里没帧了，正常退出 */
                    perror("read");
                    break;
                }
                if (r != (ssize_t)sizeof(frame)) {
                    fprintf(stderr, "短读: 期望 %zu 字节，实际 %zd\n", sizeof(frame), r);
                    continue;
                }

                /* 时间戳打在这里，不是打印的时候 —— 差的是排队延迟 */
                struct ep_rec rec;
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                rec.ts_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
                rec.src   = (uint8_t)(sidx < 0 ? 0 : sidx);
                rec.dlc   = frame.can_dlc;
                rec._pad[0] = rec._pad[1] = 0;
                rec.f     = frame;

                /* 先问空间够不够，再写。
                 * ringbuf_write 空间不足时是"写多少算多少"，会截断出半帧，
                 * 半帧比丢帧更难查，所以宁可整帧丢掉并计数。 */
                if (ringbuf_free(&rb) < sizeof(rec)) {
                    dropped++;
                    continue;
                }
                ringbuf_write(&rb, (const uint8_t *)&rec, sizeof(rec));

                size_t q = ringbuf_size(&rb);
                if (q > max_q)
                    max_q = q;
            }
        }

        /* --- 6. 消费：把 ringbuf 抽干，拼成整块再一次性写出去 --- */
        struct ep_rec rec;
        while (ringbuf_read(&rb, (uint8_t *)&rec, sizeof(rec)) == sizeof(rec)) {
            const struct can_frame *f = &rec.f;
            int is_ext = (f->can_id & CAN_EFF_FLAG) != 0;
            const char *name = src_name(src, nsrc, (int)rec.src);
            int p;

            count++;

            if (is_ext)
                p = snprintf(line, sizeof(line), "[%6lu] %-6.6s ID=%08X (扩展) DLC=%d [",
                             count, name, f->can_id & CAN_EFF_MASK, f->can_dlc);
            else
                p = snprintf(line, sizeof(line), "[%6lu] %-6.6s ID=%03X (标准) DLC=%d [",
                             count, name, f->can_id & CAN_SFF_MASK, f->can_dlc);
            if (p < 0)
                continue;

            for (int j = 0; j < f->can_dlc && j < 8 && p + 4 < (int)sizeof(line); j++) {
                char hex[4];
                snprintf(hex, sizeof(hex), " %02X", f->data[j]);
                line[p++] = hex[0];      /* " %02X" 永远是 3 个字符，直接搬 */
                line[p++] = hex[1];
                line[p++] = hex[2];
            }
            line[p++] = ' ';
            line[p++] = ']';
            line[p++] = '\n';

            /* 攒批：这一行塞不下就先刷出去 */
            if (g_out_len + (size_t)p > sizeof(g_out))
                out_flush();
            memcpy(g_out + g_out_len, line, (size_t)p);
            g_out_len += (size_t)p;

            if (log) {
                uint8_t lflags = is_ext ? CANLOG_F_EXT : 0;
                uint32_t raw_id = is_ext ? (f->can_id & CAN_EFF_MASK)
                                         : (f->can_id & CAN_SFF_MASK);
                canlog_write(log, rec.ts_ns, raw_id, f->can_dlc, lflags, f->data);
            }
        }

        /* 每轮收尾刷一次：低速率时也能立刻看到，不用等攒满 8KB */
        out_flush();
    }

    /* --- 7. 收尾 --- */
    out_flush();
    if (log)
        canlog_close_write(log);
    for (int i = 0; i < nsrc; i++)
        close(src[i].fd);
    close(ep);

    /* 统计走 stderr，不污染 stdout 的帧输出，重定向时能分开看 */
    fprintf(stderr, "frames=%lu dropped=%lu overflow=%u max_q=%zu/%d\n",
            count, dropped, ringbuf_overflow_count(&rb),
            max_q / sizeof(struct ep_rec), RB_RECS);
    return 0;

}
