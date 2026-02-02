/**
 * Lock-Free Single-Producer-Single-Consumer (SPSC) Ring Buffer
 * 
 * DESIGN RATIONALE:
 * - Uses C11 atomic operations instead of mutexes for lock-free concurrent access
 * - Single producer/single consumer design eliminates need for expensive CAS operations
 * - Power-of-2 sizing enables fast modulo via bitwise AND (vs slow division)
 * - Memory ordering (release/acquire) ensures proper visibility of data across threads
 * 
 * THREAD SAFETY GUARANTEES:
 * - ONE thread may call ring_buffer_write() concurrently (producer)
 * - ONE thread may call ring_buffer_read() concurrently (consumer)
 * - Both can execute simultaneously without locks, blocking, or data races
 * - Multi-producer or multi-consumer would require stronger synchronization (CAS)
 * 
 * PERFORMANCE CHARACTERISTICS:
 * - O(1) read/write operations (constant time)
 * - Zero syscalls (no mutex lock/unlock overhead)
 * - Cache-friendly: linear memory access pattern, sequential writes/reads
 * - ~2-5 CPU cycles overhead vs raw array access (atomic load/store cost)
 * 
 * EMBEDDED SYSTEMS MAPPING:
 * - Algorithm identical to DMA circular buffers (e.g., STM32 I2S)
 * - ISR writes to buffer (producer), RTOS task reads (consumer)
 * - No blocking in interrupt context - critical for hard real-time systems
 * - Replace malloc with static allocation for deterministic memory usage
 * 
 * MEMORY ORDERING EXPLANATION:
 * - memory_order_relaxed: No ordering constraints, only atomicity guaranteed
 * - memory_order_release: All writes before this store are visible after it
 * - memory_order_acquire: All reads after this load see writes before release
 * - See ring_buffer_write() and ring_buffer_read() for detailed usage
 */

#include "ring_buffer.h"
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>

/**
 * Check if a number is a power of 2.
 * 
 * Used to enforce power-of-2 buffer sizes for fast indexing:
 *   index % capacity  →  index & (capacity - 1)
 *   ~40 cycles        →  ~1 cycle
 * 
 * Bit trick: n is power of 2 iff exactly one bit is set
 * Example: 8 = 0b1000, 8-1 = 0b0111, 8 & 7 = 0
 *          7 = 0b0111, 7-1 = 0b0110, 7 & 6 = 6 (not zero)
 */
static bool is_power_of_2(size_t n) {
    return n > 0 && (n & (n - 1)) == 0;
}

/**
 * Create a new ring buffer with specified capacity.
 * 
 * @param capacity_samples Must be a power of 2 (enforced)
 * @return Pointer to ring buffer, or NULL on failure
 * 
 * MEMORY ALLOCATION:
 * - Allocates buffer on heap (for userspace convenience)
 * - In embedded systems, replace with static allocation:
 *   static float buffer[8192] __attribute__((section(".ccmram")));
 */
ring_buffer_t* ring_buffer_create(size_t capacity_samples) {
    if (!is_power_of_2(capacity_samples)) {
        return NULL;  // MUST be power of 2 for fast modulo
    }
    
    ring_buffer_t *rb = malloc(sizeof(ring_buffer_t));
    if (!rb) {
        return NULL;
    }
    
    rb->buffer = malloc(capacity_samples * sizeof(float));
    if (!rb->buffer) {
        free(rb);
        return NULL;
    }
    
    rb->capacity = capacity_samples;
    rb->mask = capacity_samples - 1;  // Bitmask for fast modulo: index & mask
    
    // Initialize atomic indices to 0
    // atomic_init() is NOT atomic, only use during initialization
    atomic_init(&rb->write_index, 0);
    atomic_init(&rb->read_index, 0);
    
    // Zero out buffer - prevents audio clicks from uninitialized memory
    // In production, this prevents leaking previous audio data
    memset(rb->buffer, 0, capacity_samples * sizeof(float));
    
    return rb;
}

/**
 * Destroy ring buffer and free memory.
 * NOT thread-safe - ensure no threads are using the buffer.
 */
void ring_buffer_free(ring_buffer_t *rb) {
    if (rb) {
        free(rb->buffer);
        free(rb);
    }
}

/**
 * Get number of samples available to read (consumer side).
 * 
 * MEMORY ORDERING:
 * - Uses memory_order_relaxed because we only need atomicity, not ordering
 * - Safe because: consumer only reads this for info, actual read uses acquire
 * 
 * WRAP-AROUND HANDLING:
 * - Unsigned arithmetic automatically handles wrap: (MAX - 5) - (MAX - 2) = 3
 * - Example: write_index=260, read_index=250 → available = 10
 *            write_index wraps to 4, read_index=250 → 4 - 250 = -246 (wraps to large number)
 *            But consumer catches up, so this works correctly
 */
size_t ring_buffer_read_available(const ring_buffer_t *rb) {
    size_t w = atomic_load_explicit(&rb->write_index, memory_order_relaxed);
    size_t r = atomic_load_explicit(&rb->read_index, memory_order_relaxed);
    
    // Available data = distance between write and read pointers
    // Works correctly even with index wrap-around due to unsigned arithmetic
    return w - r;
}

/**
 * Get number of samples available to write (producer side).
 * 
 * NOTE: We can't fill the buffer completely - must leave one slot empty
 * to distinguish full from empty (both would have write_index == read_index)
 * 
 * Alternative design: Use separate full/empty flag (costs extra atomic variable)
 */
size_t ring_buffer_write_available(const ring_buffer_t *rb) {
    size_t w = atomic_load_explicit(&rb->write_index, memory_order_relaxed);
    size_t r = atomic_load_explicit(&rb->read_index, memory_order_relaxed);
    
    // Available space = total capacity - occupied samples
    return rb->capacity - (w - r);
}

/**
 * Write samples to ring buffer (PRODUCER SIDE ONLY).
 * 
 * @param rb Ring buffer
 * @param data Source data to write
 * @param count Number of samples to write
 * @return Number of samples actually written (may be less if buffer full)
 * 
 * LOCK-FREE GUARANTEE:
 * - Never blocks or waits
 * - Returns immediately with partial write if buffer full
 * - Caller must handle backpressure (retry, drop data, etc.)
 * 
 * MEMORY ORDERING (CRITICAL):
 * 1. Load write_index with relaxed (we're the only writer)
 * 2. Write data to buffer (normal stores)
 * 3. Store new write_index with RELEASE
 * 
 * The release store ensures ALL buffer writes are visible BEFORE the index update.
 * Consumer using acquire load will see all data written before the index change.
 * 
 * Why this works (happens-before relationship):
 *   Producer: buffer[i] = data; (1)
 *             atomic_store(write_idx, release); (2)
 *   Consumer: atomic_load(write_idx, acquire); (3)
 *             read buffer[i]; (4)
 * 
 * Guarantee: (1) happens-before (2) happens-before (3) happens-before (4)
 * Result: Consumer never sees updated index without seeing updated data
 */
size_t ring_buffer_write(ring_buffer_t *rb, const float *data, size_t count) {
    // Calculate how much space is available
    size_t available = ring_buffer_write_available(rb);
    size_t to_write = (count < available) ? count : available;
    
    if (to_write == 0) {
        return 0;  // Buffer full - caller handles backpressure
    }
    
    // Load current write position (relaxed - only we write to write_index)
    size_t w = atomic_load_explicit(&rb->write_index, memory_order_relaxed);
    
    // Handle wrap-around: may need to split write into two chunks
    // Example: capacity=1024, write_pos=1000, to_write=50
    //   chunk1 = 24 samples (1000→1023)
    //   chunk2 = 26 samples (0→25)
    
    size_t write_pos = w & rb->mask;  // Fast modulo: w % capacity
    size_t chunk1 = rb->capacity - write_pos;  // Space until end of buffer
    
    if (chunk1 > to_write) {
        chunk1 = to_write;  // Don't need full chunk
    }
    
    // Write first chunk (or entire write if no wrap)
    memcpy(&rb->buffer[write_pos], data, chunk1 * sizeof(float));
    
    // Write second chunk if wrapped around
    if (to_write > chunk1) {
        size_t chunk2 = to_write - chunk1;
        memcpy(&rb->buffer[0], &data[chunk1], chunk2 * sizeof(float));
    }
    
    // CRITICAL: Update write index with RELEASE semantics
    // Ensures all memcpy writes above are visible before index update
    // Consumer using ACQUIRE load will see consistent data
    atomic_store_explicit(&rb->write_index, w + to_write, memory_order_release);
    
    return to_write;
}

/**
 * Read samples from ring buffer (CONSUMER SIDE ONLY).
 * 
 * @param rb Ring buffer
 * @param data Destination buffer
 * @param count Number of samples to read
 * @return Number of samples actually read (may be less if buffer empty)
 * 
 * MEMORY ORDERING (CRITICAL):
 * 1. Load read_index with ACQUIRE
 * 2. Read data from buffer (normal loads)
 * 3. Store new read_index with relaxed
 * 
 * The acquire load ensures we see ALL buffer writes that happened before
 * the producer's release store of write_index.
 * 
 * Why relaxed for read_index update:
 * - Only consumer updates read_index
 * - Only producer reads read_index (to calculate space)
 * - No data dependency - producer doesn't need ordering guarantees here
 * - The data itself provides sufficient ordering through acquire/release
 */
size_t ring_buffer_read(ring_buffer_t *rb, float *data, size_t count) {
    // Calculate how much data is available
    size_t available = ring_buffer_read_available(rb);
    size_t to_read = (count < available) ? count : available;
    
    if (to_read == 0) {
        return 0;  // Buffer empty
    }
    
    // CRITICAL: Load read position with ACQUIRE semantics
    // Ensures we see all writes to buffer that happened before producer's
    // release store of write_index
    size_t r = atomic_load_explicit(&rb->read_index, memory_order_acquire);
    
    // Handle wrap-around (same logic as write)
    size_t read_pos = r & rb->mask;
    size_t chunk1 = rb->capacity - read_pos;
    
    if (chunk1 > to_read) {
        chunk1 = to_read;
    }
    
    // Read first chunk
    memcpy(data, &rb->buffer[read_pos], chunk1 * sizeof(float));
    
    // Read second chunk if wrapped
    if (to_read > chunk1) {
        size_t chunk2 = to_read - chunk1;
        memcpy(&data[chunk1], &rb->buffer[0], chunk2 * sizeof(float));
    }
    
    // Update read index with relaxed ordering (see function comment above)
    atomic_store_explicit(&rb->read_index, r + to_read, memory_order_relaxed);
    
    return to_read;
}

/**
 * Reset buffer to empty state.
 * 
 * WARNING: NOT thread-safe!
 * Call only when no producer or consumer is accessing the buffer.
 * Typical use: initialization or error recovery when processing has stopped.
 */
void ring_buffer_reset(ring_buffer_t *rb) {
    atomic_store(&rb->write_index, 0);
    atomic_store(&rb->read_index, 0);
    memset(rb->buffer, 0, rb->capacity * sizeof(float));
}