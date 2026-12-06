#include "ringbuf.h"
#include <string.h>

bool ringbuf_init(ringbuf_t *rb, uint8_t *buf, size_t cap)
{
    if (!rb || !buf || cap == 0)
        return false;

    rb->buf = buf;
    rb->cap = cap;
    rb->head = 0;
    rb->tail = 0;
    rb->size = 0;
    rb->overflow = 0;
    return true;
}

void ringbuf_reset(ringbuf_t *rb)
{
    if (!rb)
        return;
    rb->head = 0;
    rb->tail = 0;
    rb->size = 0;
    // 一般 reset 不清 overflow，看测试要求；要清就加上
    // rb->overflow = 0;
}

bool ringbuf_put(ringbuf_t *rb, uint8_t byte)
{
    if (!rb || ringbuf_is_full(rb)) {
        if (rb)
            rb->overflow++;
        return false;
    }

    size_t idx = rb->head % rb->cap;
    rb->buf[idx] = byte;
    rb->head++;
    rb->size++;
    return true;
}

bool ringbuf_get(ringbuf_t *rb, uint8_t *byte)
{
    if (!rb || !byte || ringbuf_is_empty(rb))
        return false;

    size_t idx = rb->tail % rb->cap;
    *byte = rb->buf[idx];
    rb->tail++;
    rb->size--;
    return true;
}

size_t ringbuf_write(ringbuf_t *rb, const uint8_t *src, size_t len)
{
    if (!rb || !src || len == 0)
        return 0;

    size_t written = 0;
    while (written < len && !ringbuf_is_full(rb)) {
        size_t idx = rb->head % rb->cap;
        rb->buf[idx] = src[written];
        rb->head++;
        rb->size++;
        written++;
    }

    // 剩下写不进去的算溢出
    if (written < len) {
        rb->overflow += (len - written);
    }
    return written;
}

// 进阶版本可以 memcpy 分段拷贝（提示说的分段 memcpy）：
// 因为环形缓冲区可能分成两段：从 head 到缓冲区末尾、再从开头继续。
// 一次 memcpy 不行，因为内存不是连续的，要分两段复制。

size_t ringbuf_read(ringbuf_t *rb, uint8_t *dst, size_t len)
{
    if (!rb || !dst || len == 0)
        return 0;

    size_t readed = 0;
    while (readed < len && !ringbuf_is_empty(rb)) {
        size_t idx = rb->tail % rb->cap;
        dst[readed] = rb->buf[idx];
        rb->tail++;
        rb->size--;
        readed++;
    }
    return readed;
}

size_t ringbuf_size(const ringbuf_t *rb)
{
    if (!rb) return 0;
    return rb->size;
}

size_t ringbuf_free(const ringbuf_t *rb)
{
    if (!rb) return 0;
    return rb->cap - rb->size;
}

bool ringbuf_is_empty(const ringbuf_t *rb)
{
    if (!rb) return true;
    return rb->size == 0;
}

bool ringbuf_is_full(const ringbuf_t *rb)
{
    if (!rb) return false;
    return rb->size == rb->cap;
}

uint32_t ringbuf_overflow_count(const ringbuf_t *rb)
{
    if (!rb) return 0;
    return rb->overflow;
}
