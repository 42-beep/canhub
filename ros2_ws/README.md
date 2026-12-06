# canhub_ros2 —— CAN 到 ROS 2 的桥接节点

把 canhub 的 SocketCAN 收帧能力接到 ROS 2 上：一帧 CAN 报文发成一个 `canhub/rx` topic，
供导航、感知、标定等节点直接订阅，不再需要各自再写一套解析。

消息用生态通用的 `can_msgs/Frame`（Autoware、ros2_socketcan、ros2_canopen 同款），
订阅方不用额外装自定义接口包。

## 1. 环境

- Ubuntu 22.04（WSL2 或物理机）
- ROS 2 Humble
- 内核带 `vcan` 模块，或有真实 SocketCAN 网卡

装 ROS 2（清华源，**必须强制 IPv4**：WSL 里 DNS 常先返回 IPv6，而 WSL 没有 IPv6 出口，会一直卡住）：

```bash
sudo curl -4 -fsSL https://raw.githubusercontent.com/ros/rosdistro/master/ros.key \
  -o /usr/share/keyrings/ros-archive-keyring.gpg
echo "deb [arch=amd64 signed-by=/usr/share/keyrings/ros-archive-keyring.gpg] \
https://mirrors.tuna.tsinghua.edu.cn/ros2/ubuntu jammy main" \
  | sudo tee /etc/apt/sources.list.d/ros2.list
sudo apt-get update -o Acquire::ForceIPv4=true
sudo apt-get install -y ros-humble-desktop ros-humble-can-msgs -o Acquire::ForceIPv4=true
sudo apt-get install -y python3-colcon-common-extensions
```

## 2. 建虚拟 CAN 口

```bash
sudo modprobe vcan
sudo ip link add dev vcan0 type vcan 2>/dev/null || true
sudo ip link set up vcan0
```

## 3. 编译

```bash
cd ~/work/canhub/ros2_ws
source /opt/ros/humble/setup.bash
colcon build --packages-select canhub_ros2
source install/setup.bash
```

> ⚠️ 如果构建报 `rosidl_generate_interfaces ... list index: 1 out of range`，
> 检查工作空间路径里有没有中文（例如 `D:\career_plan\项目\...`）。
> rosidl 处理含非 ASCII 字符的路径会解析失败，与本包无关。本包改用 `can_msgs`
> 后不再生成自定义消息，绕开了这个坑。

## 4. 跑

三个终端：

```bash
# 终端 A：造帧（用 canhub 自带的发送端，不依赖 can-utils）
#   -n 帧数  -g 间隔ms  -i 报文ID(hex)  -L DLC  -d 数据(空格分隔的hex)
cd ~/work/canhub && ./can_send vcan0 -n 20000 -g 1 -i 100 -L 8 -d "11 22 33 44 55 66 77 88"

# 终端 B：起节点
source /opt/ros/humble/setup.bash
source ~/work/canhub/ros2_ws/install/setup.bash
ros2 run canhub_ros2 canhub_node --ros-args -p interface:=vcan0

# 终端 C：验数据
ros2 topic hz /canhub/rx
ros2 topic echo /canhub/rx --once
```

或直接 launch：

```bash
ros2 launch canhub_ros2 canhub.launch.py interface:=vcan0 use_ringbuf:=false
```

## 5. 参数

| 参数 | 默认 | 说明 |
|---|---|---|
| `interface` | `vcan0` | 监听的 SocketCAN 网卡名 |
| `use_ringbuf` | `true` | true：收帧只写 ringbuf，本轮读空后统一出队发布；false：收到即发 |
| `bus_id` | `0` | 多卡采集时给每条总线编号（当前写入日志，未进消息体，因为 `can_msgs` 无该字段） |
| `poll_period_us` | `1000` | 轮询周期（微秒），低速率时可调大降 CPU |
| `rcvbuf_bytes` | `4194304` | 内核 socket 接收缓冲。突发灌帧时队列先满，太小会丢在 socket 层 |

## 6. 话题

`canhub/rx`，类型 `can_msgs/msg/Frame`：

```
std_msgs/Header header     # stamp = 收帧时刻（不是发布时刻）；frame_id = 网卡名
uint32 id
uint8  dlc
bool   is_error
bool   is_rtr
bool   is_extended
uint8[8] data
```

QoS 用 `SensorDataQoS`（best effort），避免发布端被慢订阅者拖住。

## 7. 实测结果（WSL2 / vcan0）

| 场景 | 结果 |
|---|---|
| 稳态 1 kHz（gap=1ms，跑 8 s） | 约 910 帧/秒，与发送端一致，ringbuf 溢出 0 |
| 突发灌帧（gap=0，5000 帧） | 收 5000/5000，ringbuf 溢出 0 |
| 突发灌帧（未加 `SO_RCVBUF`，5000 帧） | 只收 2181 帧，丢在 socket 层 —— 这是加缓冲参数的原因 |
| `use_ringbuf` true / false | 两种模式吞吐一致，无显著差异 |

稳态只跑到 910 而不是 1000，是发送端 `nanosleep(1ms)` 的实际间隔偏大，不是接收侧瓶颈。

## 8. 已知限制

- 板子（i.MX6ULL，armv7 + glibc 2.23）上没有 ROS 2 二进制包，节点跑在 x86 / aarch64 侧，
  板子作为总线上的一个节点存在。这与机器人常见的「上位机跑 ROS 2、MCU 跑固件」架构一致。
- 当前单网卡；多网卡要按 `can_epoll.c` 的思路扩成 fd 数组 + 每卡一路 ringbuf。
- `bus_id` 目前只进日志，因为 `can_msgs/Frame` 没有这个字段；要区分多卡只能用 `frame_id`。
