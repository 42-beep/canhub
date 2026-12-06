# canhub · 状态卡

> 完整方案在 `../../项目重构-canhub方案.md`。这里只记状态和下一个动作。

## 状态

**M1 已完成（2026.11.23）：ringbuf 11 个函数全实现，`make test` 44 checks / 0 failures。**

**M2.0 已完成（2026.11.25）：`src/can_receiver.c` 用阻塞 read 从 vcan0 收帧并打印，3 秒 30 帧。**

**M4 地基已完成（2026.11.25）：`src/canlog.c` 二进制日志（32B 头 + 24B 定长记录），
`src/canreplay.c` 回放工具。端到端实测：收帧写日志 96 帧 / 2336 字节，回放时间间隔与 cangen 的 -g 20 完全吻合。**

**M5 / canview V1 进行中（2026.11.26）：`src/canview/` 全 C++（QCustomPlot + Qt5 Widgets），
读离线 `.canlog` 画单个 ID 某个字节的曲线。不接实时源。**

**M2.1 已完成（2026.11.26）：`src/can_epoll.c` 用 epoll 监听 vcan0/vcan1 两路，定点压测内核收进 4440 帧 / 程序读到 4440 帧，零丢失。处理上限 55.7 万帧/秒（真实 CAN 需求约 3800，余量 460 倍）。完整过程见 `docs/M2.1-epoll压测记录.md`。**

**M2.2 已完成（2026.11.27）：`src/can_epoll.c` 加 `O_NONBLOCK` + 读到 EAGAIN + ringbuf（4096 帧 × 32B）暂存 + 8KB 批量输出。**

- 定点 `-g 1`：内核 4313 / 程序 4313，`dropped=0`
- 极限 `-g 0`：程序 **770,461 帧/秒**（M2.1 基线 557,213，**+38%**）；捕获率 **49.4% → 81.5%**
- 三路 cangen 满速灌（内核 227 万帧/秒）：程序 71.4 万帧/秒，`dropped=0`，`max_q=512`
- 注：x86 侧是 `-O0` 调试版，ARM 侧 `-O2`，两个版本的横向对比都在 `-O0` 口径下成立

**M2 真机闭环已完成（2026.11.27）：i.MX6ULL 上 `can0` 切控制器回环（`loopback on`），
新增 `src/can_send.c` 当发送端（板子 rootfs 没有 can-utils，没有 cangen），
`can_epoll_arm -o run.canlog can0` 采集 + `can_send_arm -n 200 -g 20 -i 123 -D i can0` 发送。**

- 板上实测：`sent=200 failed=0` / `frames=200 dropped=0 overflow=0 max_q=1/4096`
- 落盘 `run.canlog` = **4832 字节** = 32 + 200×24，头里 `count=200` 正确回填
- 逐帧校验：ID 全 `0x123`、DLC 全 8、`data[0]` 0→199 严格递增、`data[1..7]` 全 0、时间戳单调
- 帧间隔 min 20.08 / max 20.92 / 平均 20.18 ms（`-g 20`）
- canview 渲染：一条 `(0ms,0) → (4015ms,199)` 的完美直线，零跳变
- 曲线图存 `docs/canview-真机采集.png`，数据存 `docs/run-board.canlog`
- 板上 ringbuf 初始化验证：统计行 `max_q=0/4096` 说明 4096 槽位 + 128KB 静态区在板子上分配成功

**参数行为已收紧（2026.11.27，方案 B）：`can_epoll` 不再默认 `vcan0`+`vcan1`。**

- 不传网卡名 → 打印用法后退出码 1。**显式优于隐式**，避免板上出现"默默去开 vcan0 然后报 No such device"
- `ioctl SIOCGIFINDEX` / `bind` 的报错**带上网卡名**：`ioctl SIOCGIFINDEX(2): No such device`
- 开卡前打印 `监听 N 张卡: xxx yyy`，参数里多出一个（如误把 `2` 当网卡名）一眼可见
- 回归验证：vcan0 收发 50 帧，`sent=50 / frames=50 dropped=0`，日志 1232 字节 = 32+50×24
- 代价：x86 上原来「不带参数直接跑双卡」的便利没了，现在要写 `./can_epoll vcan0 vcan1`

**canview 实时模式已完成（2026.11.27，A-1）：`--listen 端口`，收 TCP 流边收边画。**

- `canview.pro` 加 `QT += network`（之前没有 QTcpServer）
- `CanLogFile` 加 `beginStream` / `appendRecord` / `trimTo` 三个方法，**实时和离线共用同一套查询逻辑**，不写第二份画图代码
- `QTcpServer` 监听 → `readyRead` 累积字节 → **按 24 字节定长切帧**（TCP 是字节流，不保证一次收整数条）
- 流开头若是 `CANHUBLG` 就跳过 32 字节文件头（板子 `-o /dev/stdout` 会带），否则当纯记录流
- `QTimer` 200ms 重画（5Hz）；超过 20 万条裁到 10 万，防内存吃光；实时模式 x 轴只看最近 10 秒
- 验收：`cat docs/run-board.canlog | nc 127.0.0.1 9000` → 200 点完美直线，头被正确跳过；python 推 300 条无头流 → `i%256` 锯齿正确
- 用法：`./canview --listen 9000`；无人值守验证 `--listen 9000 --after 5 --png out.png`
- **遗留**：板子侧 `-o /dev/stdout` 会和屏幕打印（printf 的帧）混在一起，A-2 前需要给 can_epoll 加 `-q` 静默参数

M2 拆成三段：
- **M2.0 阻塞 read 收帧** —— 已跑通，不需要 epoll
- **M2.1 epoll 多路复用** —— 已跑通。实现是自己敲的（复制 can_receiver.c 后改），已通过定点 + 极限两档压测
- **M2.2 ringbuf 接入** —— 单线程版已跑通（本轮）。**双线程版本暂缓**：M1 的 ringbuf 目前不是线程安全的（`size` 被读写双方同时改），上双线程前必须先改成 SPSC 无锁，否则是数据竞争

下一步：**M3（DBC 解码 + 故障状态机）**，或按用户 2026.11.28 意向转战**项目二（6ULL 驱动）**。
canhub 主体（ringbuf / socketcan / 日志回放 / Qt 界面 / 实时流）**已完工**。
注意：canview 连的永远是**板子转发出来的流**，不是 CAN 总线 —— 电脑没有 CAN 接口，这条物理事实不变。

## 项目线（2026.11.25 定稿，不再改）

| | 是什么 | 状态 |
|---|---|---|
| **项目一** | canhub：ringbuf + socketcan + DBC + 日志回放 + Qt 界面 | **主体完工**（M1/M2.0/M2.1/M2.2/M4/canview V1/实时流）；只剩 M3 未做 |
| **项目二** | **字符设备驱动 + I2C 温度传感器**（方案 §8 候选 B） —— 不是 ISO-TP/UDS | **进行中：2026.11.28 起在 i.MX6ULL 上学驱动**（6ULL 11.27 已到手） |

> UDS 方向 2026.11.25 已否。理由：第二个项目要的是"我碰过内核"的证据，不是再叠一层协议。
> 驱动必须上板跑，WSL 里只能写和编译，不能加载 —— 6ULL 已于 2026.11.27 到手并跑通 CAN 闭环，项目二已在板子上开工。


## 踩坑清单（简历原料，每踩一个记一行）

> 格式：**现象 → 排查过程 → 根因 → 修法**。
> 这四段是面试时"你遇到过什么问题"的标准答案，临时编是编不出来的。
> 到 2027.4 投简历时，从这里挑 2-3 条写进 `简历\简历.md` 的 V2。

| # | 日期 | 现象 | 根因 | 修法 |
|---|---|---|---|---|
| 1 | 2026.11.23 | 代码改在 D 盘，`make test` 仍是 34 failures | 编译的是 WSL 里另一份副本 | 软链接 `~/work/ringbuf → D:\career_plan\项目\ringbuf` |
| 2 | 2026.11.25 | `-std=c11` 下报 `storage size of 'ifr' isn't known` / `IFNAMSIZ undeclared` | glibc 严格 C 模式隐藏 BSD/POSIX 扩展，`<net/if.h>` 不暴露 `struct ifreq` | 文件首行加 `#define _DEFAULT_SOURCE`，必须在所有 include 之前 |
| 3 | 2026.11.25 | 线格式包头字段加起来 10 字节，`_Static_assert(sizeof == 10)` 却失败 | 结构体按 4 字节对齐，末尾补了 2 字节，sizeof 变 12 | 线格式结构体加 `__attribute__((packed))`；内存格式反而要显式 `_pad` 钉死布局 |
| 4 | 2026.11.25 | 同一个对齐坑踩了第二次：`canlog_header_t` 字段和是 32，sizeof 却是 40 | `start_ns`（8 字节）前面只有 12 字节，编译器补 4 字节到 16 | 调整字段顺序：`magic(8)+version(2)+flags(2)+reserved(4)+start_ns(8)+count(8)`，每个字段落在自然对齐位，无需 packed |
| 5 | 2026.11.25 | `timeout 2 ./can_receiver -o run.log` 跑完得到一个 **0 字节**文件 | SIGTERM 直接终止进程，`canlog_close_write` 没执行；32 字节文件头还停在 FILE* 用户态缓冲区里 | ① 写头后立刻 `fflush`；② 注册 SIGINT/SIGTERM handler 设 `g_stop`，read 返回 `EINTR` 时 `continue` 回循环顶部优雅退出；③ 读侧容错：count=0 时按文件大小反推条数 |
| 6 | 2026.11.25 | `pkill -f cangen` 之后整个 shell 也死了，后面的命令一行没执行 | `-f` 匹配**完整命令行**，而执行这条命令的 shell 自己的命令行里就含 "cangen" | 用 `pkill -x cangen`（精确匹配进程名）。**教训：用 `-f` 杀进程之前，先想清楚自己会不会被匹配到** |
| 7 | 2026.11.26 | C++ 直接 `#include "canlog.h"` 后链接报 `undefined reference to canlog_open_read` | C++ 对函数名做名字修饰（`_Z17canlog_open_readPKc`），而 canlog.c 编译出的是裸符号 —— **C/C++ 混编的经典坑** | C++ 侧用 `extern "C" { #include "canlog.h" }` 包住；只包 C 的部分，自己的代码照常用 vector/string |
| 8 | 2026.11.26 | `make` 报 `warning: Clock skew detected. Your build may be incomplete.` | 源码在 `/mnt/d`（Windows 挂载），文件时间戳精度和 WSL 内部 ext4 不一致，make 误判新旧 | 遇到就 `make clean` 重来，**不要怀疑代码**。彻底解法是把源码放 WSL 内部（~/work 直接放文件，不走软链接） |
| 9 | 2026.11.26 | `canreplay` 打印出 `can0`，但日志明明是从 `vcan0` 收的 | 日志格式里**没有存接口名**（32B 头只存了 magic/version/start_ns/count），回放工具只能写死一个名字 | 待修：头里 `reserved` 那 4 字节改成 ifindex，或者下次改格式版本时加一个接口名字段。**格式设计的教训：调试信息要一起存进去** |
| 10 | 2026.11.26 | canview 画 `data[0]` 时，某些帧后面几个字节是上一帧的残留，曲线出现尖刺 | `-D i` 模式下 cangen 的 DLC 会变（3/2/8），`data[dlc..7]` 是**未定义内容** | 画图前判 `byteIdx < dlc`，超出就按 0 处理。这不是画图的问题，是**任何读 CAN 数据的地方都必须判 dlc** |
| 11 | 2026.11.26 | C++ 编译 `canlog.h` 报 `expected constructor, destructor, or type conversion before '(' token` | `_Static_assert` 是 **C11 关键字**，C++ 里没有这个词（只有 `static_assert`）。这是混编的第二个坑，紧跟在名字修饰后面 | 在 C++ 侧的 include 前临时 `#define _Static_assert static_assert`，包完 `#undef`，不改 `canlog.h`（它还要给 C 程序用） |
| 12 | 2026.11.26 | 曲线画出来了，但 X/Y 轴标签全是 **□□ 方块** | WSL 的 Ubuntu 没装中文字体，Qt 找不到字形就用豆腐块代替 | `sudo apt install fonts-wqy-microhei`，一行解决。**Linux 上跑任何带中文的 GUI，先装字体** |
| 13 | 2026.11.26 | 压测时 `rx_dropped` 一直是 0，差点据此下结论"一帧没丢" | CAN 的 `rx_dropped` **只在驱动异常时自增**（网卡类型不是 `ARPHRD_CAN`、命名空间不对）。而"没人接收""过滤器不匹配"这两种最常见的丢帧走 `if (!matches) { kfree_skb(skb); return; }`，**悄悄扔掉，不计数** | 只信 `rx_packets` 的**增量**：跑前跑后各 `cat` 一次做差，再和程序自己的 `count` 比。**任何计数器都有"不统计什么"的边界，先搞清语义再信它** |
| 14 | 2026.11.26 | `wsl.exe bash -lc 'DEV=vcan0; cat /sys/class/net/$DEV/statistics/rx_packets'` 报 `No such file or directory`，路径里网卡名是空的 | 命令从 Windows 侧传到 WSL，中间经过多层引号解析，`$DEV` 在到达 Linux 的 bash 之前就被某一层吃掉了 | 改用 **stdin + 带引号的 heredoc** 传脚本：`wsl.exe bash -s <<'WSL_EOF' ... WSL_EOF`。定界符的单引号保证内容原样送入，谁都不展开 |
| 15 | 2026.11.27 | 三路 cangen 满速灌时，程序只处理了 44 万帧、丢了 310 万，`max_q=4096/4096` 打满 | 单线程里「读到 EAGAIN」这个内层循环**在持续高速输入下永远返回不了 EAGAIN**，于是永不退出，下面的消费代码一次都轮不到执行 —— 消费端被生产者饿死 | 给内层读加**预算上限**（一轮最多 512 帧）就必须跳出转去消费。**单线程里读和处理必须交替，任何一方都不能独占循环** |
| 16 | 2026.11.27 | 压测脚本算出「内核进帧 709 万帧/秒」，2 秒内进 218 万帧，物理上不可能 | `bc` 做除法踩坑：`scale` 语义和长数字换行会让结果偏离，同样的表达式两处算出两个值 | 算速率一律用 `awk 'BEGIN{printf "%.0f", a/d}'`。**`bc` 只用来做整数加减，别用它做除法** |
| 17 | 2026.11.27 | 板上敲 `./can_epoll_arm -o run.canlog can0 > /dev/null 2>&1 &` 报 `ioctl SIOCGIFINDEX: No such device`，但 can0 明明是 up 的 | 终端把 `2>&1` 的 `&` 当成了后台符号，`1` 掉出去成了独立命令；`2` 则被当成**第二张网卡名**传给程序，板子上没有叫 `2` 的卡 | 板上敲长命令**别用 `2>&1`**，只留 `>/dev/null`（连写不加空格）。判断方法：`jobs` 会把它实际执行的命令原样打出来，`Done(127)` 就是「命令找不到」的标准退出码 |
| 18 | 2026.11.27 | 同一条采集命令敲了两次，两个 `can_epoll_arm` 同时往 `run.canlog` 写 | 两个进程各自维护文件偏移，交错写入必然覆盖，日志内容作废 | 起采集后**确认只有一个 job**（只回一行 `[1]`）；清理用 `killall can_epoll_arm` 而不是 `kill %1`，job 编号乱了也能杀干净 |

### 流程坑（不是技术坑，但对进度影响更大）

> 这些不进简历，进 `/d/.workbuddy/memory/MEMORY.md`。记在这里是因为它们真实拖慢过进度。

| # | 日期 | 发生了什么 | 后果 |
|---|---|---|---|
| P1 | 2026.11.25 | 擅自把「第二个项目」定成 ISO-TP/UDS，还提前实现了 §9 三个留口子 | 用户要求全部删除，白干一轮 |
| P2 | 2026.11.25 | 未经确认就加了 `canlog.c` / `canreplay.c` / 改 `can_receiver.c` | 用户质问"你是在干嘛啊"，Makefile 反复改 |
| P3 | 2026.11.25 | Makefile 一晚上被整份覆盖 5 次（4 次是 Write 而非 Edit） | 每次都要靠重新编译来验证没漏东西，**是运气不是方法** |
| P4 | 2026.11.25-26 | 连续两天大量回答概念问题（接口/驱动/I/O/协议/线程池…），代码零进展 | 用户自己发现"用问概念回避写代码"这个模式 |

**规矩（已写进 MEMORY.md）**：动手前先给「改哪几个文件 / 加什么 / 不改什么 / 怎么验收」，用户回"做"才执行。只读操作不需要问。


**判定标准**：能写成"现象 → 根因 → 修法"三段的，进简历；
"我忘了保存""路径写错"这类，只算流程问题，不写。

## 开工那天做什么

```bash
mkdir -p ~/work/canhub/{src,inc,test}
cp ~/work/ringbuf/src/ringbuf.c ~/work/canhub/src/     # M1 直接搬，不重写
```

第一个文件不是 socketcan，是把已经写好的 ringbuf 搬过来跑通测试。
**复用，不重写**——这是 canhub 存在的意义。

## 五个模块（只有 M1 是现在的事）

| 模块 | 内容 | 周期 | 开始时间 |
|---|---|---|---|
| **M1** | ringbuf（无锁环形缓冲） | 2 天 | **就是现在，在 ringbuf 项目里做** |
| M2 | socketcan 收帧 + epoll | 3 周 | 2027.3 |
| M3 | DBC 解码 + 故障状态机 | 4 周 | 2027.4 |
| M4 | 二进制日志 + 回放 | 2 周 | 2027.5 |
| M5 | Qt 界面（或 DDS 网关） | 3-5 周 | 2027.5-6 |

## 硬件

**已到手并跑通（2026.11.27）**：正点原子 ATK-DL6Y2C（i.MX6ULL，EMMC 版，8G），
Linux 4.1.15 + gcc 5.3.0 + glibc 2.23，CAN 真机闭环已验证。

`vcan + candump + cangen` 免费，WSL 里已验证可用，用于 x86 侧快速迭代。

## 别做的事

- 不要现在建 `src/` 塞一堆空文件——空文件不会让你更接近开工
- 不要为了 canhub 提前学 socketcan——W4 才学，现在学了会忘
- 不要把 canhub 的方案再改一版——方案已经定稿，改方案是最省力的假装努力
