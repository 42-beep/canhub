// canhub_ros2 —— 把 SocketCAN 收帧桥接成 ROS 2 topic
//
// 设计要点（面试会问）：
//  - 消息用生态通用的 can_msgs/Frame（Autoware、ros2_socketcan、ros2_canopen 同款），
//    不自己造接口，订阅方不用额外装包。
//  - 收帧走 epoll 零超时轮询：本轮有多少读多少，读完立刻把控制权还给 executor。
//  - use_ringbuf=true 时收帧只写 ringbuf，等 socket 读空后统一出队发布，把"收"与"发"拆开；
//    缓冲区不够就直发并计数，绝不阻塞收帧路径。
//  - 直接复用 canhub/src/ringbuf.c，不复制第二份实现。
//  - 时间戳取收帧时刻，不是发布时刻，否则排队时间会被算成传感器延迟。

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>

#include <linux/can.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "rclcpp/rclcpp.hpp"
#include "can_msgs/msg/frame.hpp"

extern "C" {
#include "ringbuf.h"
}

namespace canhub_ros2
{

// 进 ringbuf 的紧凑记录：时间戳跟着记录一起排队，出队时不会退化成"发布时刻"
struct CanRecord
{
  uint32_t id;
  uint32_t bus_id;
  int64_t ts_ns;
  uint8_t dlc;
  uint8_t flags;      // bit0 = extended, bit1 = rtr, bit2 = error
  uint8_t data[8];
};

class CanhubNode : public rclcpp::Node
{
public:
  CanhubNode()
  : rclcpp::Node("canhub_node")
  {
    iface_ = this->declare_parameter<std::string>("interface", "vcan0");
    use_ringbuf_ = this->declare_parameter<bool>("use_ringbuf", true);
    bus_id_ = this->declare_parameter<int>("bus_id", 0);
    poll_period_us_ = this->declare_parameter<int>("poll_period_us", 1000);
    rcvbuf_bytes_ = this->declare_parameter<int>("rcvbuf_bytes", 4 * 1024 * 1024);

    // SensorDataQoS：best effort，跟传感器数据语义一致，避免发布端被慢订阅者拖住
    pub_ = this->create_publisher<can_msgs::msg::Frame>(
      "canhub/rx", rclcpp::SensorDataQoS());

    if (use_ringbuf_ && !ringbuf_init(&rb_, rb_mem_, sizeof(rb_mem_))) {
      throw std::runtime_error("ringbuf_init 失败");
    }

    open_socket();

    timer_ = this->create_wall_timer(
      std::chrono::microseconds(poll_period_us_),
      std::bind(&CanhubNode::poll_once, this));

    stats_timer_ = this->create_wall_timer(
      std::chrono::seconds(2), std::bind(&CanhubNode::report_stats, this));

    RCLCPP_INFO(
      this->get_logger(),
      "canhub_node 就绪: iface=%s ringbuf=%s bus_id=%d period=%dus",
      iface_.c_str(), use_ringbuf_ ? "on" : "off", bus_id_, poll_period_us_);
  }

  ~CanhubNode() override
  {
    if (sock_ >= 0) {::close(sock_);}
    if (epfd_ >= 0) {::close(epfd_);}
  }

private:
  void open_socket()
  {
    // SOCK_NONBLOCK：read 不会卡住回调；CAN_RAW 是原始帧模式，收发都不经过协议栈改写
    sock_ = ::socket(PF_CAN, SOCK_RAW | SOCK_NONBLOCK, CAN_RAW);
    if (sock_ < 0) {
      throw std::runtime_error(std::string("socket: ") + std::strerror(errno));
    }

    struct ifreq ifr {};
    std::strncpy(ifr.ifr_name, iface_.c_str(), IFNAMSIZ - 1);
    if (::ioctl(sock_, SIOCGIFINDEX, &ifr) < 0) {
      throw std::runtime_error(
              "ioctl(SIOCGIFINDEX " + iface_ + "): " + std::strerror(errno));
    }

    struct sockaddr_can addr {};
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;
    if (::bind(sock_, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0) {
      throw std::runtime_error(std::string("bind: ") + std::strerror(errno));
    }

    // 加大收帧缓冲：突发灌帧时内核队列会先满，SO_RCVBUF 太小会直接丢在 socket 层。
    // 注意内核会把设定值翻倍，且不会超过 net.core.rmem_max（可用 sysctl 调大）。
    if (rcvbuf_bytes_ > 0) {
      int want = rcvbuf_bytes_;
      if (::setsockopt(sock_, SOL_SOCKET, SO_RCVBUF, &want, sizeof(want)) < 0) {
        RCLCPP_WARN(this->get_logger(), "setsockopt(SO_RCVBUF): %s", std::strerror(errno));
      }
      int got = 0;
      socklen_t len = sizeof(got);
      ::getsockopt(sock_, SOL_SOCKET, SO_RCVBUF, &got, &len);
      RCLCPP_INFO(this->get_logger(), "SO_RCVBUF 实际生效 %d 字节", got);
    }

    epfd_ = ::epoll_create1(0);
    if (epfd_ < 0) {
      throw std::runtime_error(std::string("epoll_create1: ") + std::strerror(errno));
    }

    struct epoll_event ev {};
    ev.events = EPOLLIN;
    ev.data.fd = sock_;
    if (::epoll_ctl(epfd_, EPOLL_CTL_ADD, sock_, &ev) < 0) {
      throw std::runtime_error(std::string("epoll_ctl: ") + std::strerror(errno));
    }
  }

  void poll_once()
  {
    struct epoll_event events[8];
    // 超时 0：本轮有多少读多少，读完立刻返回，不占着 executor 的线程
    const int n = ::epoll_wait(epfd_, events, 8, 0);
    if (n <= 0) {
      return;
    }

    for (int i = 0; i < n; ++i) {
      if ((events[i].events & EPOLLIN) == 0) {
        continue;
      }
      while (true) {
        struct can_frame f {};
        const ssize_t r = ::read(sock_, &f, sizeof(f));
        if (r < 0) {
          if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;                        // 这一轮读空了
          }
          RCLCPP_WARN(this->get_logger(), "read: %s", std::strerror(errno));
          break;
        }
        if (r < static_cast<ssize_t>(sizeof(f))) {
          break;                          // 短读：内核返回半帧，丢掉
        }

        const rclcpp::Time stamp = this->now();
        if (use_ringbuf_) {
          stage(f, stamp);
        } else {
          publish_frame(f, stamp);
        }
      }
    }

    if (use_ringbuf_) {
      drain_and_publish();
    }
  }

  // 收帧阶段只把记录塞进 ringbuf；塞不下就直发，并计一次 overflow
  void stage(const struct can_frame & f, const rclcpp::Time & stamp)
  {
    CanRecord rec {};
    rec.id = (f.can_id & CAN_EFF_FLAG) ? (f.can_id & CAN_EFF_MASK) : (f.can_id & CAN_SFF_MASK);
    rec.bus_id = static_cast<uint32_t>(bus_id_);
    rec.ts_ns = stamp.nanoseconds();
    rec.dlc = (f.can_dlc > 8) ? 8 : f.can_dlc;
    rec.flags = 0;
    if (f.can_id & CAN_EFF_FLAG) { rec.flags |= 0x01; }
    if (f.can_id & CAN_RTR_FLAG) { rec.flags |= 0x02; }
    if (f.can_id & CAN_ERR_FLAG) { rec.flags |= 0x04; }
    std::memcpy(rec.data, f.data, sizeof(rec.data));

    if (ringbuf_free(&rb_) < sizeof(rec)) {
      ++overflow_;
      publish_frame(f, stamp);
      return;
    }
    ringbuf_write(&rb_, reinterpret_cast<const uint8_t *>(&rec), sizeof(rec));
  }

  void drain_and_publish()
  {
    CanRecord rec {};
    while (ringbuf_read(&rb_, reinterpret_cast<uint8_t *>(&rec), sizeof(rec)) == sizeof(rec)) {
      struct can_frame f {};
      f.can_id = rec.id;
      if (rec.flags & 0x01) { f.can_id |= CAN_EFF_FLAG; }
      if (rec.flags & 0x02) { f.can_id |= CAN_RTR_FLAG; }
      if (rec.flags & 0x04) { f.can_id |= CAN_ERR_FLAG; }
      f.can_dlc = rec.dlc;
      std::memcpy(f.data, rec.data, sizeof(f.data));
      publish_frame(f, rclcpp::Time(rec.ts_ns));
    }
  }

  void publish_frame(const struct can_frame & f, const rclcpp::Time & stamp)
  {
    can_msgs::msg::Frame msg;
    msg.header.stamp = stamp;
    msg.header.frame_id = iface_;       // 用网卡名做 frame_id，多卡时可直接区分
    msg.id = (f.can_id & CAN_EFF_FLAG) ? (f.can_id & CAN_EFF_MASK) : (f.can_id & CAN_SFF_MASK);
    msg.dlc = (f.can_dlc > 8) ? 8 : f.can_dlc;
    msg.is_extended = (f.can_id & CAN_EFF_FLAG) != 0;
    msg.is_rtr = (f.can_id & CAN_RTR_FLAG) != 0;
    msg.is_error = (f.can_id & CAN_ERR_FLAG) != 0;
    for (size_t i = 0; i < msg.data.size(); ++i) {
      msg.data[i] = (i < msg.dlc) ? f.data[i] : 0;
    }
    pub_->publish(msg);
    ++frames_;
  }

  void report_stats()
  {
    const uint64_t now_frames = frames_;
    const double rate = static_cast<double>(now_frames - last_frames_) / 2.0;
    last_frames_ = now_frames;
    RCLCPP_INFO(
      this->get_logger(),
      "累计 %lu 帧, %.1f 帧/秒, ringbuf 溢出 %lu, 缓冲占用 %zu 字节",
      static_cast<unsigned long>(now_frames), rate,
      static_cast<unsigned long>(overflow_), ringbuf_size(&rb_));
  }

  std::string iface_;
  bool use_ringbuf_{true};
  int bus_id_{0};
  int poll_period_us_{1000};
  int rcvbuf_bytes_{4 * 1024 * 1024};
  int sock_{-1};
  int epfd_{-1};

  ringbuf_t rb_ {};
  uint8_t rb_mem_[256 * 1024] {};   // 256 KB，约可容纳 9000 条紧凑记录

  uint64_t frames_ {0};
  uint64_t last_frames_ {0};
  uint64_t overflow_ {0};

  rclcpp::Publisher<can_msgs::msg::Frame>::SharedPtr pub_;
  rclcpp::TimerBase::SharedPtr timer_;
  rclcpp::TimerBase::SharedPtr stats_timer_;
};

}  // namespace canhub_ros2

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  try {
    rclcpp::spin(std::make_shared<canhub_ros2::CanhubNode>());
  } catch (const std::exception & e) {
    RCLCPP_FATAL(rclcpp::get_logger("canhub_node"), "%s", e.what());
    rclcpp::shutdown();
    return 1;
  }
  rclcpp::shutdown();
  return 0;
}
