#ifndef RINGBUF_H
#define RINGBUF_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * 单生产者 / 单消费者（SPSC）无锁字节环形缓冲区。
 *
 * 约束：同一时刻只能有一个线程写、一个线程读。满足这个条件时不需要任何
 * 锁，也不需要关中断；违反这个条件（两个生产者、或读写同一个指针）就是
 * 未定义行为，跟有没有原子操作无关。
 *
 * 设计要点（面试会问）：
 *  - 不动态分配内存，缓冲区由调用方提供，适合嵌入式；
 *  - head / tail 只增不减，容量必须是 2 的幂，索引用 head & mask 算，
 *    省掉除法；长度用 head - tail 得出，无符号自然回绕，不必单独维护
 *    size —— size 会被两端同时写，正是最该消除的竞争点；
 *  - 溢出时丢新数据（drop-newest）并计数，比覆盖旧数据更好排查问题。
 *
 * 为什么是 _Atomic 而不是 volatile：
 *   volatile 只阻止编译器把变量优化进寄存器，既挡不住 CPU 乱序执行，
 *   也不会生成 ARM 的 dmb。生产者必须「先写数据、再发布 head」（release），
 *   消费者必须「先读 head、再读数据」（acquire），否则消费者可能看到
 *   「指针已经前进、内容还是旧的」这种半成品。
 */

typedef struct {
    uint8_t        *buf;       /* 外部提供的内存块 */
    size_t          cap;       /* 容量（字节），必须是 2 的幂 */
    size_t          mask;      /* cap - 1，用来替代取模 */
    _Atomic size_t  head;      /* 写指针，只由生产者修改 */
    _Atomic size_t  tail;      /* 读指针，只由消费者修改 */
    _Atomic uint32_t overflow; /* 因空间不足被丢弃的字节数 */
} ringbuf_t;

/* 初始化。buf 为 NULL、cap 为 0 或 cap 不是 2 的幂时返回 false。 */
bool ringbuf_init(ringbuf_t *rb, uint8_t *buf, size_t cap);

/* 清空数据，保留溢出计数。只允许在没有并发读写时调用。 */
void ringbuf_reset(ringbuf_t *rb);

/* 写入单个字节。成功 true，空间不足返回 false 且 overflow++。 */
bool ringbuf_put(ringbuf_t *rb, uint8_t byte);

/* 读取单个字节。成功 true，缓冲为空返回 false。 */
bool ringbuf_get(ringbuf_t *rb, uint8_t *byte);

/* 批量写入，返回实际写入的字节数（最多写到缓冲区满，可能小于 len，
 * 写不进去的部分计入 overflow）。 */
size_t ringbuf_write(ringbuf_t *rb, const uint8_t *src, size_t len);

/* 批量读取，返回实际读出的字节数（可能小于 len）。 */
size_t ringbuf_read(ringbuf_t *rb, uint8_t *dst, size_t len);

/* 当前已存字节数。并发读写下拿到的是瞬时快照。 */
size_t ringbuf_size(const ringbuf_t *rb);

/* 还能写多少字节。 */
size_t ringbuf_free(const ringbuf_t *rb);

/* 总容量。 */
size_t ringbuf_capacity(const ringbuf_t *rb);

bool ringbuf_is_empty(const ringbuf_t *rb);
bool ringbuf_is_full(const ringbuf_t *rb);

uint32_t ringbuf_overflow_count(const ringbuf_t *rb);

#endif /* RINGBUF_H */
