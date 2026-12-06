#ifndef RINGBUF_H
#define RINGBUF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * 单生产者-单消费者的字节环形缓冲区。
 *
 * 设计要点（面试会问）：
 *  - 不动态分配内存，缓冲区由调用方提供，适合嵌入式；
 *  - head/tail 只增不减，取模时用 cap，避免回绕时的大量判断；
 *  - 溢出时丢新数据（drop-newest）并计数，比覆盖旧数据更好排查问题。
 *
 * 注意：本实现不是线程安全的。多线程/中断场景要么关中断，要么加锁，
 * 这部分留给 W2 用 volatile + 原子操作做实。
 */

typedef struct {
    uint8_t *buf;     /* 外部提供的内存块 */
    size_t   cap;     /* 容量（字节） */
    size_t   head;    /* 写指针，只增 */
    size_t   tail;    /* 读指针，只增 */
    size_t   size;    /* 当前已存字节数 */
    uint32_t overflow;/* 因缓冲区满而丢弃的字节数 */
} ringbuf_t;

/* 初始化。buf 为 NULL 或 cap 为 0 时返回 false。 */
bool ringbuf_init(ringbuf_t *rb, uint8_t *buf, size_t cap);

/* 清空数据，保留溢出计数。 */
void ringbuf_reset(ringbuf_t *rb);

/* 写入单个字节。成功 true，缓冲区满返回 false 且 overflow++。 */
bool ringbuf_put(ringbuf_t *rb, uint8_t byte);

/* 读取单个字节。成功 true，空返回 false。 */
bool ringbuf_get(ringbuf_t *rb, uint8_t *byte);

/* 批量写入，返回实际写入的字节数（可能小于 len）。 */
size_t ringbuf_write(ringbuf_t *rb, const uint8_t *src, size_t len);

/* 批量读取，返回实际读出的字节数（可能小于 len）。 */
size_t ringbuf_read(ringbuf_t *rb, uint8_t *dst, size_t len);

size_t   ringbuf_size(const ringbuf_t *rb);
size_t   ringbuf_free(const ringbuf_t *rb);
bool     ringbuf_is_empty(const ringbuf_t *rb);
bool     ringbuf_is_full(const ringbuf_t *rb);
uint32_t ringbuf_overflow_count(const ringbuf_t *rb);

#endif /* RINGBUF_H */
