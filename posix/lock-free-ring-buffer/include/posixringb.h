#ifndef POSIX_RINGB_H
#define POSIX_RINGB_H

//! Complete POSIX version of [NTRINGB](https://github.com/sadhbh-c0d3/lock-free)
//! All 14 public functions from the original Windows header are now present and correct.

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#if defined(__x86_64__) || defined(__i386__)
#define RINGB_CPU_PAUSE() __builtin_ia32_pause()
#elif defined(__aarch64__) || defined(__arm__)
#define RINGB_CPU_PAUSE() __asm__ __volatile__("yield" ::: "memory")
#else
#define RINGB_CPU_PAUSE() ((void)0)
#endif

#define RINGB_CACHELINE_SIZE 64

typedef struct
{
    _Alignas(RINGB_CACHELINE_SIZE) _Atomic long next_write_pos;
    _Atomic long last_write_pos;

    _Alignas(RINGB_CACHELINE_SIZE) _Atomic long next_read_pos;
    _Atomic long last_read_pos;

    _Alignas(RINGB_CACHELINE_SIZE) long pow2_buffer_count;
    long mask;
} posix_ringb;

typedef struct
{
    posix_ringb *p_ringb;
    long current_pos;
    long cached_last_read;
    long cached_last_write;
    long pow2_buffer_count;
    long mask;
} posix_ringb_pos;

// --- Initialization ---

static inline void ringb_init(posix_ringb *p_ringb, long pow2_count)
{
    atomic_init(&p_ringb->next_write_pos, -1);
    atomic_init(&p_ringb->last_write_pos, -1);
    atomic_init(&p_ringb->next_read_pos, -1);
    atomic_init(&p_ringb->last_read_pos, -1);
    p_ringb->pow2_buffer_count = pow2_count;
    p_ringb->mask = pow2_count - 1;
}

static inline void ringb_pos_init(posix_ringb *p_ringb, posix_ringb_pos *p_pos)
{
    p_pos->p_ringb = p_ringb;
    p_pos->current_pos = -1;
    p_pos->cached_last_read = -1;
    p_pos->cached_last_write = -1;
    p_pos->pow2_buffer_count = p_ringb->pow2_buffer_count;
    p_pos->mask = p_ringb->mask;
}

// --- Availability Logic ---

static inline long ringb_available_write(posix_ringb_pos *p_pos)
{
    // Acquire ensures we see the latest read commits from other threads
    long last_read = atomic_load_explicit(&p_pos->p_ringb->last_read_pos, memory_order_acquire);
    p_pos->cached_last_read = last_read;
    return p_pos->pow2_buffer_count + last_read - p_pos->current_pos + 1;
}

static inline long ringb_available_read(posix_ringb_pos *p_pos)
{
    // Acquire ensures we see the latest write commits from other threads
    long last_write = atomic_load_explicit(&p_pos->p_ringb->last_write_pos, memory_order_acquire);
    p_pos->cached_last_write = last_write;
    return last_write - p_pos->current_pos + 1;
}

// --- Blocking Operations ---

static inline long ringb_begin_write(posix_ringb_pos *p_pos)
{
    posix_ringb *p_ringb = p_pos->p_ringb;
    long pos = atomic_fetch_add_explicit(&p_ringb->next_write_pos, 1, memory_order_relaxed) + 1;
    p_pos->current_pos = pos;

    long count = p_pos->pow2_buffer_count;
    if (count + p_pos->cached_last_read - pos + 1 < 1)
    {
        long last_read;
        for (;;)
        {
            last_read = atomic_load_explicit(&p_ringb->last_read_pos, memory_order_acquire);
            if (count + last_read - pos + 1 >= 1)
                break;
            RINGB_CPU_PAUSE();
        }
        p_pos->cached_last_read = last_read;
    }
    return pos & p_pos->mask;
}

static inline long ringb_begin_read(posix_ringb_pos *p_pos)
{
    posix_ringb *p_ringb = p_pos->p_ringb;
    long pos = atomic_fetch_add_explicit(&p_ringb->next_read_pos, 1, memory_order_relaxed) + 1;
    p_pos->current_pos = pos;

    if (p_pos->cached_last_write - pos + 1 < 1)
    {
        long last_write;
        for (;;)
        {
            last_write = atomic_load_explicit(&p_ringb->last_write_pos, memory_order_acquire);
            if (last_write - pos + 1 >= 1)
                break;
            RINGB_CPU_PAUSE();
        }
        p_pos->cached_last_write = last_write;
    }
    return pos & p_pos->mask;
}

// --- Commit Operations ---

static inline void ringb_commit_write(posix_ringb_pos *p_pos)
{
    posix_ringb *p_ringb = p_pos->p_ringb;
    long pos = p_pos->current_pos;
    long expected = pos - 1;
    // Each writer holds a unique monotonic ticket; once last_write_pos reaches
    // expected, only this writer may advance it to pos. Acquire chains earlier
    // commits so readers observing pos see all prior slot writes.
    while (atomic_load_explicit(&p_ringb->last_write_pos, memory_order_acquire) != expected)
    {
        RINGB_CPU_PAUSE();
    }
    atomic_store_explicit(&p_ringb->last_write_pos, pos, memory_order_release);
}

static inline void ringb_commit_read(posix_ringb_pos *p_pos)
{
    posix_ringb *p_ringb = p_pos->p_ringb;
    long pos = p_pos->current_pos;
    long expected = pos - 1;
    while (atomic_load_explicit(&p_ringb->last_read_pos, memory_order_acquire) != expected)
    {
        RINGB_CPU_PAUSE();
    }
    atomic_store_explicit(&p_ringb->last_read_pos, pos, memory_order_release);
}

// --- Poll / Async Operations ---
// (exact equivalents of the ntringb_poll_* functions)

static inline long ringb_poll_begin_write(posix_ringb_pos *p_pos)
{
    long pos = atomic_fetch_add_explicit(&p_pos->p_ringb->next_write_pos, 1, memory_order_relaxed) + 1;
    p_pos->current_pos = pos;
    return pos & p_pos->mask;
}

static inline long ringb_poll_begin_read(posix_ringb_pos *p_pos)
{
    long pos = atomic_fetch_add_explicit(&p_pos->p_ringb->next_read_pos, 1, memory_order_relaxed) + 1;
    p_pos->current_pos = pos;
    return pos & p_pos->mask;
}

static inline bool ringb_poll_write_ready(posix_ringb_pos *p_pos)
{
    if (p_pos->pow2_buffer_count + p_pos->cached_last_read - p_pos->current_pos + 1 > 0)
        return true;
    return (0 < ringb_available_write(p_pos));
}

static inline bool ringb_poll_read_ready(posix_ringb_pos *p_pos)
{
    if (p_pos->cached_last_write - p_pos->current_pos + 1 > 0)
        return true;
    return (0 < ringb_available_read(p_pos));
}

static inline bool ringb_poll_commit_write(posix_ringb_pos *p_pos)
{
    posix_ringb *p_ringb = p_pos->p_ringb;
    long pos = p_pos->current_pos;
    if (atomic_load_explicit(&p_ringb->last_write_pos, memory_order_acquire) != pos - 1)
        return false;
    atomic_store_explicit(&p_ringb->last_write_pos, pos, memory_order_release);
    return true;
}

static inline bool ringb_poll_commit_read(posix_ringb_pos *p_pos)
{
    posix_ringb *p_ringb = p_pos->p_ringb;
    long pos = p_pos->current_pos;
    if (atomic_load_explicit(&p_ringb->last_read_pos, memory_order_acquire) != pos - 1)
        return false;
    atomic_store_explicit(&p_ringb->last_read_pos, pos, memory_order_release);
    return true;
}

#endif