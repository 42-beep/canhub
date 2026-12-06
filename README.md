# canhub

Linux 下的 CAN 数据中枢：从 SocketCAN 收帧、写定长二进制日志、回放并定位问题。

目标是把「总线上的原始帧」变成「可重现、可回放、能定位故障现场的数据流」，
而不是只会跑一个 `candump`。

![canview 读真机采集的日志画曲线](docs/canview-真机采集.png)

## 能做什么

| 能力 | 实现 |
|---|---|
| 双路 CAN 并发收帧 | `epoll` 单线程多路复用，一次事件把内核 rcvbuf 抽干到 `EAGAIN` |
| 收帧与消费解耦 | 自研无锁 SPSC 环形缓冲（C11 原子 + acquire/release），溢出计数 drop-newest |
| 事件定序 | 两路共用同一单调时钟，每帧在 `read()` 返回处打到达时间戳 |
| 落盘 | 定长二进制 `.canlog`，文件头 32B + 记录 24B，可 `mmap` 当数组索引 |
| 回放 | `canreplay` 输出格式对齐 `candump`，按 ID 过滤 |
| 可视化 | Qt 上位机，离线读日志画曲线，或 `--listen` 接板子实时推流 |
| 上车到 ROS 2 | `canhub_ros2` 桥接节点，一帧 CAN → 一个 `canhub/rx` topic |

## 里程碑

| 阶段 | 内容 | 状态 |
|---|---|---|
| M1 | `.canlog` 定长二进制格式 + 自测 | 已完成 |
| M2.0 | SocketCAN 阻塞 `read` 收帧 | 已完成 |
| M2.1 | `epoll` 多路复用（多网卡） | 已完成，[压测记录](docs/M2.1-epoll压测记录.md) |
| M2.2 | 接入 ringbuf（SPSC 环形缓冲） | 已完成 |
| M3 | DBC 解码（字节 → 物理量） | 未开始 |
| M4 | 日志格式与回放 | 已完成 |
| M5 | canview（Qt 上位机） | 已完成，离线 + 实时流 |
| M6 | ROS 2 桥接节点 | 已完成 |
| — | 交叉编译上真机（i.MX6ULL） | 已完成，[全过程](docs/真机调试全过程-2026.11.27.md) |

详见 [STATUS.md](STATUS.md)（里程碑、踩坑清单、每个决定的理由）。

## 目录

```
Makefile
STATUS.md                       里程碑与踩坑清单
src/canlog.h|c                  .canlog 二进制日志格式与读写
src/can_receiver.c              阻塞 read 收帧，可同时写日志
src/can_epoll.c                 epoll 多路复用收帧 + 接 ringbuf
src/ringbuf.h|c                 SPSC 字节环形缓冲（溢出计数）
src/can_send.c                  周期发帧，验证对端
src/canreplay.c                 回放日志，输出对齐 candump
src/test_canlog.c               日志格式自测（写 1000 条 → 读回 → 校验 → 随机跳转）
src/canview/                    Qt 上位机（C++，QCustomPlot）
docs/                           压测记录、真机调试全过程、截图、示例日志
ros2_ws/                         ROS 2 桥接节点（colcon 工作区）
```

## 依赖

- Linux（SocketCAN 内核模块）
- gcc、make
- 测试用 `can-utils`（`cangen` 造帧、`candump` 对照）
- canview 需要 Qt5 + QCustomPlot；ROS 2 节点需要 ROS 2 Humble

**本机开发用原生 gcc 编译，不是交叉编译。** 移植到 ARM 板时改 Makefile 里的
`CC := arm-linux-gnueabihf-gcc`，并补 `-static`——板子的 glibc 是 2.23，
动态链接会报 `GLIBC_2.34 not found`。

## 准备虚拟 CAN 环境

没有硬件也能跑。虚拟网卡重启后会丢，需要重建：

```bash
sudo modprobe vcan
sudo ip link add dev vcan0 type vcan
sudo ip link set up vcan0
```

## 编译与运行

```bash
make                                      # can_receiver / can_epoll / can_send / canreplay / test_canlog
make test                                 # 日志格式自测
```

造帧 + 收帧 + 写日志：

```bash
cangen vcan0 -g 20 -I 123 -L 8 &          # 每 20ms 一帧，ID=0x123
./can_epoll -o run.canlog vcan0           # epoll 版；省略 -o 只打印
./canreplay run.canlog                    # 回放，输出对齐 candump
```

`can_receiver` 与 `can_epoll` 的区别：前者只能盯一个网卡、每个事件一次 `read`；
后者单线程管多路、一次事件把缓冲区读空，收帧率上限高一个数量级。

收到 Ctrl-C / SIGTERM 时会优雅退出并回填记录条数，日志不会丢。

## canview（Qt 上位机）

```bash
sudo apt install qtbase5-dev qtbase5-dev-tools fonts-wqy-microhei
cd src/canview && qmake && make -j4
```

三种用法：

```bash
./canview run.canlog                      # 交互：选 ID、选字节、拖拽缩放
./canview --png out.png run.canlog        # 无界面渲染一张图
./canview --listen 9000                   # 实时：监听端口，等板子推流
./canview --listen 9000 --after 5 --png out.png   # 收 5 秒后自动出图
```

板子侧推流（板上有 busybox 的 `nc` 就够，不需要 scp）：

```bash
cat /mnt/udisk/run.canlog | nc 192.168.5.100 9000
```

![实时流曲线](docs/canview-stream-无header.png)

混编说明：`canlog.c` 保持 C（`canreplay` / `test_canlog` 共用同一份实现），
C++ 侧用 `extern "C"` 桥接。两个必须处理的差异写在 `canlog_reader.h` 里：
名字修饰、以及 `_Static_assert`（C11）vs `static_assert`（C++）。

## ROS 2 桥接

见 [ros2_ws/README.md](ros2_ws/README.md)。消息用生态通用的 `can_msgs/Frame`，
订阅方不用额外装自定义接口包。

## 无锁环形缓冲

`src/ringbuf.*` 是单生产者 / 单消费者队列：收帧线程写、落盘线程读，中间不加锁也不关中断。三条关键设计：

- **只让一方写一个指针**：生产者只改 `head`、消费者只改 `tail`，都是 `_Atomic size_t`。
  当前长度直接由 `head - tail` 得出，不维护 `size` 字段——那个字段会被两端同时写，是最大的竞争点。
- **acquire / release，而不是 `volatile`**：生产者先 `memcpy` 数据、再以 `release` 发布 `head`；
  消费者以 `acquire` 读到 `head` 之后才去读数据。`volatile` 既挡不住 CPU 乱序，也不会生成 ARM 的 `dmb`。
- **容量取 2 的幂**：索引用 `head & mask` 而不是 `% cap`，长度靠无符号回绕，省掉取模与分支。

搬运按「head 到缓冲区末尾」和「回到开头的剩余部分」分两段 `memcpy`，一次最多碰两次内存。

```bash
make test     # 单线程绕圈 + 溢出语义 + 双线程 1000 万字节逐字节校验
make tsan     # 同一份测试用 ThreadSanitizer 再跑一遍，检查数据竞争
```

实测（本机 x86_64，`-O0`）：1000 万字节、环容量 64 KB、双线程，逐字节校验一致，
`overflow = 0`，吞吐 500 MB/s 以上；同代码 TSan 编译运行无竞争报告。
交叉编译到 i.MX6ULL 的产物里能看到 `ldrex/strex` 和 `dmb`，没有链接 `libatomic`。

## 日志格式

定长二进制，为的是能 `mmap` 当数组直接索引。

```
[文件头 32B] [记录 24B] × N

文件头: magic(8) version(2) flags(2) reserved(4) start_ns(8) count(8)
记录:   ts_ns(8) can_id(4) dlc(1) flags(1) reserved(2) data(8)
```

`can_id` 只存 11/29 位原始值，扩展帧标志放在 `flags` 里，不混进 ID。

## 实测数据

**epoll 零丢失（vcan0，`cangen -g 1` 跑 5 秒）**

```
kernel_rx_delta = 4440     ← 内核这次实际进来的帧数
app_count       = 4440     ← 程序读到的帧数
lost            = 0
```

不用理论值，取 `rx_packets` 前后差值和应用层计数直接对账。详细脚本与
三个容易测错的地方见 [docs/M2.1-epoll压测记录.md](docs/M2.1-epoll压测记录.md)。

**突发灌帧（5000 帧）**

未调 `SO_RCVBUF` 时只收到 2181 帧，丢在 socket 接收队列；
调到 4 MB 后 5000/5000，参数固化为节点默认值。

**真机（i.MX6ULL，Linux 4.1.15，静态交叉编译）**

200 帧 `sent=failed=0`、`dropped=0`，日志 4832 字节，曲线为直线。
示例日志 [docs/run-board.canlog](docs/run-board.canlog)，可直接
`./canview docs/run-board.canlog` 打开。

## 已知问题

- `ringbuf` 只保证单生产者单消费者；多写者需要换队列结构，不是加把锁的事
- `ringbuf_reset` 只能在无并发时调用，否则会把两端指针拉到不一致的中间状态
- 日志文件 `count` 只在正常关闭时回填；异常掉电时靠读侧按文件大小反推
- 日志格式里**没有存接口名**，所以 `canreplay` 只能硬编码打印 `can0`（哪怕数据来自 `vcan0`）
- Qt 画图前要判 `dlc`：`data[dlc..7]` 是上一帧的残留，不判就会画出假尖刺
