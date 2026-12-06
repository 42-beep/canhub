#include "ringbuf.h"

#include <string.h>

bool ringbuf_init(ringbuf_t *rb, uint8_t *buf, size_t cap)
{
    if (!rb || !buf || cap == 0)
        return false;

    /* 容量必须是 2 的幂：索引用 mask 算、长度靠无符号回绕，
     * 这两条都建立在 cap 是 2 的幂这个前提上。 */
    if ((cap & (cap - 1)) != 0)
        return false;

    rb->buf  = buf;
    rb->cap  = cap;
    rb->mask = cap - 1;

    /* 原子变量必须显式初始化，否则是未定义值 */
    atomic_init(&rb->head, 0);
    atomic_init(&rb->tail, 0);
    atomic_init(&rb->overflow, 0);
    return true;
}

void ringbuf_reset(ringbuf_t *rb)
{
    if (!rb)
        return;

    atomic_store_explicit(&rb->head, 0, memory_order_relaxed);
    atomic_store_explicit(&rb->tail, 0, memory_order_relaxed);
    /* 一般 reset 不清 overflow，要清就显式加：
     * atomic_store_explicit(&rb->overflow, 0, memory_order_relaxed); */
}

bool ringbuf_put(ringbuf_t *rb, uint8_t byte)
{
    return ringbuf_write(rb, &byte, 1) == 1;
}

bool ringbuf_get(ringbuf_t *rb, uint8_t *byte)
{
    return ringbuf_read(rb, byte, 1) == 1;
}

size_t ringbuf_write(ringbuf_t *rb, const uint8_t *src, size_t len)
{
    if (!rb || !src || len == 0)
        return 0;

    /* relaxed 读 head：只有本线程会改它。
     * acquire 读 tail：要看见消费者已经释放出来的空间。 */
    size_t head = atomic_load_explicit(&rb->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&rb->tail, memory_order_acquire);

    size_t used = head - tail;              /* 无符号回绕，不用处理 0 点 */
    size_t have = rb->cap - used;           /* 还能写多少 */
    if (have == 0) {
        atomic_fetch_add_explicit(&rb->overflow, 1, memory_order_relaxed);
        return 0;
    }

    size_t n = (len < have) ? len : have;

    /* 环形缓冲最多被拆成两段：head 到缓冲区末尾、以及从开头接着写。
     * 一次 memcpy 只能覆盖其中一段，所以要分两次。 */
    size_t pos   = head & rb->mask;
    size_t first = rb->cap - pos;
    if (first > n)
        first = n;

    memcpy(rb->buf + pos, src, first);
    if (n > first)
        memcpy(rb->buf, src + first, n - first);

    /* release：保证上面 memcpy 的内容先于 head 对消费者可见 */
    atomic_store_explicit(&rb->head, head + n, memory_order_release);

    if (n < len)
        atomic_fetch_add_explicit(&rb->overflow, (uint32_t)(len - n),
                                  memory_order_relaxed);
    return n;
}

size_t ringbuf_read(ringbuf_t *rb, uint8_t *dst, size_t len)
{
    if (!rb || !dst || len == 0)
        return 0;

    /* acquire 读 head：要看见生产者已经 release 出去的数据 */
    size_t head = atomic_load_explicit(&rb->head, memory_order_acquire);
    size_t tail = atomic_load_explicit(&rb->tail, memory_order_relaxed);

    size_t used = head - tail;
    if (used == 0)
        return 0;

    size_t n = (len < used) ? len : used;

    size_t pos   = tail & rb->mask;
    size_t first = rb->cap - pos;
    if (first > n)
        first = n;

    memcpy(dst, rb->buf + pos, first);
    if (n > first)
        memcpy(dst + first, rb->buf, n - first);

    /* release：数据已经被读走，这块空间可以还给生产者复用 */
    atomic_store_explicit(&rb->tail, tail + n, memory_order_release);
    return n;
}

size_t ringbuf_size(const ringbuf_t *rb)
{
    if (!rb)
        return 0;
    size_t head = atomic_load_explicit(&rb->head, memory_order_acquire);
    size_t tail = atomic_load_explicit(&rb->tail, memory_order_acquire);
    return head - tail;
}

size_t ringbuf_free(const ringbuf_t *rb)
{
    if (!rb)
        return 0;
    return rb->cap - ringbuf_size(rb);
}

size_t ringbuf_capacity(const ringbuf_t *rb)
{
    return rb ? rb->cap : 0;
}

bool ringbuf_is_empty(const ringbuf_t *rb)
{
    return ringbuf_size(rb) == 0;
}

bool ringbuf_is_full(const ringbuf_t *rb)
{
    return ringbuf_free(rb) == 0;
}

uint32_t ringbuf_overflow_count(const ringbuf_t *rb)
{
    if (!rb)
        return 0;
    return atomic_load_explicit(&rb->overflow, memory_order_relaxed);
}
