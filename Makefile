CC      := gcc
CFLAGS  := -std=c11 -Wall -Wextra -g -O0

# 交叉编译用：板子是 32 位 ARM + glibc 2.23，工具链自带 2.35，
# 动态链接必然报 GLIBC_2.34 not found，所以必须 -static 把库塞进二进制。
CROSS    := arm-linux-gnueabihf-gcc
ARMFLAGS := -std=c11 -Wall -Wextra -O2 -static

all: can_receiver canreplay test_canlog can_epoll can_send test_ringbuf

can_receiver: src/can_receiver.c src/canlog.c src/canlog.h
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

canreplay: src/canreplay.c src/canlog.c src/canlog.h
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

test_canlog: src/test_canlog.c src/canlog.c src/canlog.h
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

# M2.2 epoll 多卡接收器（x86，跑 vcan）：加上了 ringbuf 暂存 + 批量输出
can_epoll: src/can_epoll.c src/canlog.c src/canlog.h src/ringbuf.c src/ringbuf.h
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

# 发送端（配合 can_epoll 验证收发，板子上没有 cangen 时的替代品）
can_send: src/can_send.c
	$(CC) $(CFLAGS) $^ -o $@

# 同一个源文件，交叉编译成板子上能跑的静态二进制
arm: can_epoll_arm can_send_arm

can_epoll_arm: src/can_epoll.c src/canlog.c src/canlog.h src/ringbuf.c src/ringbuf.h
	$(CROSS) $(ARMFLAGS) $(filter %.c,$^) -o $@

can_send_arm: src/can_send.c
	$(CROSS) $(ARMFLAGS) $^ -o $@

# 无锁 ringbuf 自测：单线程绕圈 + 溢出语义 + 双线程并发逐字节校验
test_ringbuf: src/test_ringbuf.c src/ringbuf.c src/ringbuf.h
	$(CC) $(CFLAGS) -pthread $(filter %.c,$^) -o $@

# 数据竞争检测：同一份测试用 ThreadSanitizer 再编一遍并直接跑。
# 普通压测跑通只说明这次没触发竞争，TSan 才检查是否真的不存在。
# 必须 setarch -R 关掉 ASLR：内核 6.x 的 mmap 随机化熵太高，TSan 启动时
# 会直接报 "unexpected memory mapping" 退出。
tsan: src/test_ringbuf.c src/ringbuf.c src/ringbuf.h
	$(CC) $(CFLAGS) -pthread -fsanitize=thread $(filter %.c,$^) -o test_ringbuf_tsan
	@setarch $$(uname -m) -R ./test_ringbuf_tsan 2000000

test: test_canlog test_ringbuf
	@./test_canlog
	@./test_ringbuf

clean:
	rm -f can_receiver canreplay test_canlog test_layout can_epoll can_epoll_arm \
	      can_send can_send_arm test_ringbuf test_ringbuf_tsan *.log

.PHONY: all test tsan clean arm
