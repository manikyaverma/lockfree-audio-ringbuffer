#ifndef RING_BUFFER_H
#define RING_BUFFER_H

#include <stddef.h>
#include <stdatomic.h>
#include <stdbool.h>

/**
 * Lock-Free Single-Producer-Single-Consumer (SPSC) Ring Buffer
 * 
 * USAGE MODEL:
 *   Producer thread:  ring_buffer_write()
 *   Consumer thread:  ring_buffer_read()
 *   Both can run concurrently without locks or blocking
 * 
 * THREAD SAFETY GUARANTEES:
 *   - ONE thread may call write functions (producer)
 *   - ONE thread may call read functions (consumer)
 *   - No locks required - uses C11 atomic operations
 *   - Safe for use in ISR context (producer) + RTOS task (consumer)
 * 
 * DESIGN PROPERTIES:
 *   - Power-of-2 size requirement for fast modulo via bitmask
 *   - Atomic indices with acquire/release memory ordering
 *   - Zero-copy design (data written/read directly to/from buffer)
 *   - O(1) time complexity for all operations
 * 
 * EMBEDDED SYSTEMS MAPPING:
 *   Userspace:           Embedded:
 *   ----------           ---------
 *   File read loop   →   I2S DMA RX interrupt (ISR)
 *   ring_buffer_write→   ISR writes to buffer
 *   ring_buffer_read →   RTOS task reads from buffer
 *   Processing loop  →   DSP task in RTOS
 * 
 * EXAMPLE USAGE:
 *   // Initialization (main thread)
 *   ring_buffer_t *rb = ring_buffer_create(8192);
 * 
 *   // Producer thread (e.g., ISR or input thread)
 *   float input[256];
 *   // ... fill input ...
 *   size_t written = ring_buffer_write(rb, input, 256);
 *   if (written < 256) {
 *       // Buffer overflow - handle backpressure
 *   }
 * 
 *   // Consumer thread (e.g., processing task)
 *   float output[256];
 *   size_t read = ring_buffer_read(rb, output, 256);
 *   if (read > 0) {
 *       // Process output samples
 *   }
 */

typedef struct {
    float *buffer;              // Audio samples (contiguous array)
    size_t capacity;            // Buffer size (MUST be power of 2)
    size_t mask;                // capacity - 1 (for fast modulo: index & mask)
    
    atomic_size_t write_index;  // Producer updates (only producer writes this)
    atomic_size_t read_index;   // Consumer updates (only consumer writes this)
} ring_buffer_t;

/**
 * Create a ring buffer.
 * 
 * @param capacity_samples Buffer size in samples (MUST be power of 2: 256, 512, 1024, etc.)
 * @return Pointer to ring buffer, or NULL if:
 *         - capacity is not power of 2
 *         - memory allocation fails
 * 
 * MEMORY ALLOCATION:
 * - Uses malloc for userspace convenience
 * - For embedded: replace with static allocation or memory pool
 * 
 * TYPICAL SIZES:
 * - Low latency:  256-1024 samples (5-20ms @ 48kHz)
 * - Normal:       2048-8192 samples (40-170ms @ 48kHz)
 * - High latency: 16384+ samples (>340ms @ 48kHz)
 */
ring_buffer_t* ring_buffer_create(size_t capacity_samples);

/**
 * Destroy ring buffer and free memory.
 * 
 * WARNING: NOT thread-safe!
 * Ensure no threads are accessing the buffer before calling.
 * 
 * @param rb Ring buffer to destroy (can be NULL)
 */
void ring_buffer_free(ring_buffer_t *rb);

/**
 * Write samples to ring buffer (PRODUCER SIDE ONLY).
 * 
 * @param rb Ring buffer
 * @param data Source samples to write
 * @param count Number of samples to write
 * @return Number of samples actually written (0 to count)
 * 
 * BEHAVIOR:
 * - Non-blocking: returns immediately
 * - Partial writes: returns < count if buffer is full
 * - Never overwrites unread data
 * 
 * BACKPRESSURE HANDLING:
 * If written < count, producer must either:
 * - Drop remaining samples (acceptable for real-time audio)
 * - Wait and retry (increases latency)
 * - Increase buffer size (more latency but fewer drops)
 * 
 * THREAD SAFETY:
 * - Only ONE thread may call this function
 * - Safe to call concurrently with ring_buffer_read() from different thread
 */
size_t ring_buffer_write(ring_buffer_t *rb, const float *data, size_t count);

/**
 * Read samples from ring buffer (CONSUMER SIDE ONLY).
 * 
 * @param rb Ring buffer
 * @param data Destination buffer for samples
 * @param count Number of samples to read
 * @return Number of samples actually read (0 to count)
 * 
 * BEHAVIOR:
 * - Non-blocking: returns immediately
 * - Partial reads: returns < count if buffer is empty
 * - Automatically handles wrap-around
 * 
 * UNDERRUN HANDLING:
 * If read < count, consumer should either:
 * - Output silence for missing samples
 * - Repeat last sample (simple interpolation)
 * - Wait for more data (increases latency)
 * 
 * THREAD SAFETY:
 * - Only ONE thread may call this function
 * - Safe to call concurrently with ring_buffer_write() from different thread
 */
size_t ring_buffer_read(ring_buffer_t *rb, float *data, size_t count);

/**
 * Get number of samples available to read (CONSUMER SIDE).
 * 
 * @param rb Ring buffer
 * @return Number of samples that can be read without blocking
 * 
 * USE CASES:
 * - Check if enough data available before processing
 * - Implement jitter buffer logic
 * - Detect buffer underruns
 * 
 * NOTE: Value may change between calling this and ring_buffer_read()
 * if producer is writing concurrently (this is expected and safe).
 */
size_t ring_buffer_read_available(const ring_buffer_t *rb);

/**
 * Get number of samples available to write (PRODUCER SIDE).
 * 
 * @param rb Ring buffer
 * @return Number of samples that can be written without overflow
 * 
 * USE CASES:
 * - Check if enough space before writing
 * - Detect buffer overflows
 * - Implement flow control
 * 
 * NOTE: Value may change between calling this and ring_buffer_write()
 * if consumer is reading concurrently (this is expected and safe).
 */
size_t ring_buffer_write_available(const ring_buffer_t *rb);

/**
 * Reset buffer to empty state.
 * 
 * WARNING: NOT thread-safe!
 * Call only when no producer or consumer is accessing the buffer.
 * 
 * @param rb Ring buffer to reset
 * 
 * TYPICAL USAGE:
 * - After initialization (done automatically by create)
 * - When switching audio sources
 * - On error recovery after stopping all I/O
 */
void ring_buffer_reset(ring_buffer_t *rb);

#endif // RING_BUFFER_H