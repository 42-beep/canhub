/*
 * can_send.c —— 往 CAN 网卡发帧
 *
 * 为什么需要它：
 *   can_epoll 只有 read，不会 write；板子上又没装 can-utils（没有 cangen）。
 *   所以板子上没有任何东西能往 can0 发帧，接收端永远 frames=0。
 *   这个程序补上发送这一侧。
 *
 * 配合控制器 loopback 模式，一块板子就能验证完整收发链路
 * （socket 层 / 驱动层 / CAN 协议层全走真的，只有物理电平是内部回环）：
 *
 *   ip link set can0 down
 *   ip link set can0 type can bitrate 500000 loopback on
 *   ip link set can0 up
 *
 * 用法：
 *   ./can_send vcan0                  # 0x123, 8 字节, 100ms 一帧, 一直发到 Ctrl-C
 *   ./can_send -n 100 -g 20 vcan0     # 发 100 帧, 20ms 间隔
 *   ./can_send -i 456 -D i vcan0      # ID=0x456, data[0] 每帧加一（和 cangen -D i 一样）
 *   ./can_send -d "11 22 33" vcan0    # 指定数据，DLC 由数据个数决定
 *   ./can_send -g 0 vcan0             # 不停顿，满速发（对应 cangen -g 0）
 *
 * 退出统计走 stderr，不污染任何东西：
 *   sent=100 failed=0
 */

/*
 * 必须放在所有 include 之前：-std=c11 严格模式下 glibc 会隐藏
 * struct ifreq / IFNAMSIZ / struct sigaction / nanosleep 这些扩展接口，
 * 不声明就报 "storage size of 'ifr' isn't known"。
 * 这个坑和 can_epoll.c 里那个是同一个。
 */
#define _DEFAULT_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <net/if.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <linux/can.h>
#include <linux/can/raw.h>

static volatile sig_atomic_t g_stop = 0;

static void on_sigint(int sig)
{
    (void)sig;              /* 故意不用这个参数，骗过 -Wunused-parameter */
    g_stop = 1;
}

/*
 * 开一张 CAN 网卡。三步和 can_epoll 完全一样：
 *   socket 建套接字 → ioctl 把网卡名换成 ifindex → bind 绑上去
 * 成功返回 fd，失败返回 -1。
 */
static int can_open(const char *ifname, int *out_ifindex)
{
    int s = socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (s < 0) {
        perror("socket");
        return -1;
    }

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);

    if (ioctl(s, SIOCGIFINDEX, &ifr) < 0) {
        fprintf(stderr, "ioctl SIOCGIFINDEX(%s): %s\n", ifname, strerror(errno));
        close(s);
        return -1;
    }

    struct sockaddr_can addr;
    memset(&addr, 0, sizeof(addr));
    addr.can_family  = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;

    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(s);
        return -1;
    }

    if (out_ifindex)
        *out_ifindex = ifr.ifr_ifindex;
    return s;
}

/* 把 "11 22 33" 这种字符串解析成字节数组，返回解析到的个数 */
static int parse_data(const char *p, unsigned char *out, int max)
{
    int k = 0;
    while (*p && k < max) {
        while (*p == ' ')
            p++;
        if (*p == '\0')
            break;

        unsigned v;
        if (sscanf(p, "%x", &v) != 1)
            break;
        out[k++] = (unsigned char)v;

        /* 跳过刚解析掉的这个十六进制串 */
        while (*p && *p != ' ')
            p++;
    }
    return k;
}

int main(int argc, char **argv)
{
    const char *ifname  = NULL;
    long        nframes = 0;        /* 0 = 无限 */
    int         gap_ms  = 100;
    unsigned    id      = 0x123;
    int         dlc     = 8;
    int         data_inc = 0;
    unsigned char data[8];
    memset(data, 0, sizeof(data));

    /* ---------- 参数解析 ---------- */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            nframes = atol(argv[++i]);
        } else if (strcmp(argv[i], "-g") == 0 && i + 1 < argc) {
            gap_ms = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
            id = (unsigned)strtoul(argv[++i], NULL, 16);
        } else if (strcmp(argv[i], "-L") == 0 && i + 1 < argc) {
            dlc = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-D") == 0 && i + 1 < argc) {
            ++i;
            if (strcmp(argv[i], "i") == 0)
                data_inc = 1;
        } else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            dlc = parse_data(argv[++i], data, 8);
        } else if (argv[i][0] != '-') {
            ifname = argv[i];
        } else {
            fprintf(stderr, "未知选项: %s\n", argv[i]);
            return 1;
        }
    }

    if (dlc < 0)
        dlc = 0;
    if (dlc > 8)
        dlc = 8;
    if (gap_ms < 0)
        gap_ms = 0;

    /* ---------- Ctrl-C 优雅退出 ---------- */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;                    /* 不设 SA_RESTART，否则 nanosleep 不会被打断 */
    sigaction(SIGINT,  &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    /* ---------- 开网卡 ---------- */
    int ifindex = 0;
    int s = can_open(ifname ? ifname : "can0", &ifindex);
    if (s < 0)
        return 1;

    printf("opened %s   fd=%d ifindex=%d\n", ifname ? ifname : "can0", s, ifindex);

    /* ---------- 组好一帧，后面只改 data ---------- */
    struct can_frame f;
    memset(&f, 0, sizeof(f));
    f.can_id  = id;
    f.can_dlc = (unsigned char)dlc;
    memcpy(f.data, data, sizeof(data));

    struct timespec ts;
    ts.tv_sec  = gap_ms / 1000;
    ts.tv_nsec = (long)(gap_ms % 1000) * 1000000L;

    printf("sending ID=0x%X DLC=%d gap=%dms%s\n",
           id, dlc, gap_ms, nframes > 0 ? "" : " (无限, Ctrl-C 停)");
    fflush(stdout);

    /* ---------- 发送主循环 ---------- */
    unsigned long sent   = 0;
    unsigned long failed = 0;

    while (!g_stop) {
        if (nframes > 0 && (long)sent >= nframes)
            break;

        ssize_t r = write(s, &f, sizeof(f));
        if (r != (ssize_t)sizeof(f)) {
            /* ENOBUFS = 发送队列满。真实 CAN 上总线上没有对端 ACK 时会走到这里 */
            if (errno == EAGAIN || errno == ENOBUFS) {
                failed++;
                if (gap_ms > 0)
                    nanosleep(&ts, NULL);
                continue;
            }
            perror("write");
            break;
        }
        sent++;

        /* -D i：每帧把 data[0] 加一，canview 画出来就是一条阶梯爬升的曲线 */
        if (data_inc)
            f.data[0]++;

        if (gap_ms > 0)
            nanosleep(&ts, NULL);      /* 被 Ctrl-C 打断会返回 -1，循环顶检查 g_stop */
    }

    fprintf(stderr, "sent=%lu failed=%lu\n", sent, failed);
    close(s);
    return 0;
}
