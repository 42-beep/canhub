CC      := gcc
CFLAGS  := -std=c11 -Wall -Wextra -g -O0

# 交叉编译用：板子是 32 位 ARM + glibc 2.23，工具链自带 2.35，
# 动态链接必然报 GLIBC_2.34 not found，所以必须 -static 把库塞进二进制。
CROSS    := arm-linux-gnueabihf-gcc
ARMFLAGS := -std=c11 -Wall -Wextra -O2 -static

all: can_receiver canreplay test_canlog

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

test: test_canlog
	@./test_canlog

clean:
	rm -f can_receiver canreplay test_canlog test_layout can_epoll can_epoll_arm \
	      can_send can_send_arm *.log

.PHONY: all test clean arm
