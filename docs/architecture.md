# Architecture Deep Dive

This document explains the technical design decisions and implementation details of the real-time audio processor.

---

## System Architecture

### Data Flow
```
File Input → Ring Buffer (Producer) → Ring Buffer (Consumer) → Effects Chain → File Output
     ↓              ↓                         ↓                      ↓              ↓
  dr_wav     atomic write index        atomic read index      DSP algorithms    dr_wav
             memory_order_release       memory_order_acquire   (in-place)
```

### Memory Layout
```
Ring Buffer (8192 samples):
┌────────────────────────────────────────────────────────┐
│  [samples: float array]                                │
│                                                        │
│  write_index (atomic_size_t) ────┐                    │
│  read_index  (atomic_size_t) ────┼─────┐              │
│                                  ↓     ↓              │
│  [0][1][2][3]...[W][W+1]...[R][R+1]...[8191]          │
│                   ↑              ↑                     │
│                 Writer         Reader                  │
└────────────────────────────────────────────────────────┘

Index wrapping: index & mask  (mask = capacity - 1)
```

---

## Lock-Free Ring Buffer Design

### Core Algorithm

**Key insight**: With single producer and single consumer, we can avoid expensive CAS (compare-and-swap) operations.
```c
// Producer side (writes data)
1. Load read_index (relaxed)
2. Calculate available space: capacity - (write_index - read_index)
3. If space available:
   a. Write data to buffer[write_index & mask]
   b. Store new write_index with memory_order_release
4. Return samples written

// Consumer side (reads data)
1. Load write_index (acquire)
2. Calculate available data: write_index - read_index
3. If data available:
   a. Read data from buffer[read_index & mask]
   b. Store new read_index (relaxed is sufficient)
4. Return samples read
```

### Memory Ordering Guarantees

**Why `memory_order_release` on write?**
```c
// Producer thread
buffer[write_pos] = sample;  // (1) Write data
atomic_store_explicit(&write_index, new_index, memory_order_release); // (2)
```
The `release` ensures that (1) happens-before (2). The consumer will never see an updated index without seeing the corresponding data.

**Why `memory_order_acquire` on read?**
```c
// Consumer thread  
size_t w = atomic_load_explicit(&write_index, memory_order_acquire); // (1)
float sample = buffer[read_pos]; // (2)
```
The `acquire` ensures that (1) happens-before (2). The consumer will never read stale data.

**Why relaxed for `read_index` update?**
```c
atomic_store_explicit(&read_index, new_index, memory_order_relaxed);
```
Only the consumer updates `read_index`, and only the producer reads it. The dependency through the data itself provides sufficient ordering.

### Wrap-Around Handling

Two-chunk copy when data crosses buffer boundary:
```c
size_t write_pos = write_index & mask;
size_t chunk1 = min(to_write, capacity - write_pos); // Until end of buffer
// Copy chunk1 samples

if (to_write > chunk1) {
    size_t chunk2 = to_write - chunk1; // Wrap to beginning
    // Copy chunk2 samples from buffer[0]
}
```

This avoids modulo operations (slow) while handling circular wrapping correctly.

---

## DSP Effects Implementation

### 1. Gain Control
```c
// Convert dB to linear gain
gain_linear = 10^(dB / 20)

// Apply
output[i] = input[i] * gain_linear
```

**Example**: +6 dB → gain = 10^(6/20) = 1.995 ≈ 2.0x louder

### 2. Biquad Filter (Low-Pass)

**Transfer function**:
```
H(z) = (b0 + b1*z^-1 + b2*z^-2) / (1 + a1*z^-1 + a2*z^-2)
```

**Direct Form I implementation**:
```c
output = b0*input + b1*x1 + b2*x2 - a1*y1 - a2*y2
x2 = x1; x1 = input;  // Update input history
y2 = y1; y1 = output; // Update output history
```

**Coefficient calculation** (from Audio EQ Cookbook):
```c
w0 = 2π * cutoff_freq / sample_rate
alpha = sin(w0) / (2 * Q)

b0 = (1 - cos(w0)) / 2
b1 = 1 - cos(w0)
b2 = (1 - cos(w0)) / 2
a0 = 1 + alpha
a1 = -2 * cos(w0)
a2 = 1 - alpha

// Normalize by a0
b0/=a0; b1/=a0; b2/=a0; a1/=a0; a2/=a0;
```

**Q factor**: Controls filter slope (0.707 = Butterworth response)

### 3. Dynamic Range Compressor

**Components**:
1. **Envelope follower**: Tracks signal level with attack/release
2. **Gain computer**: Calculates gain reduction above threshold
3. **Gain smoother**: Applies computed gain to signal
```c
// Envelope follower
if (input_level > envelope) {
    envelope = attack_coef * envelope + (1 - attack_coef) * input_level
} else {
    envelope = release_coef * envelope + (1 - release_coef) * input_level
}

// Gain reduction
if (envelope > threshold) {
    overshoot = envelope / threshold
    gain = overshoot^((1/ratio) - 1)  // ratio=4:1 → (1/4 - 1) = -0.75
}

output = input * gain
```

**Time constants**:
```c
attack_coef  = exp(-1 / (attack_ms * 0.001 * sample_rate))
release_coef = exp(-1 / (release_ms * 0.001 * sample_rate))
```

---

## Performance Optimization

### 1. Zero Allocations in Audio Path
```c
// GOOD: Allocated once at startup
float *process_buffer = malloc(CHUNK_SIZE * sizeof(float));

while (processing) {
    // NO malloc/free here - deterministic!
    ring_buffer_read(rb, process_buffer, CHUNK_SIZE);
    effect_chain_process(&effects, process_buffer, CHUNK_SIZE);
}
```

### 2. Cache-Friendly Memory Access

Ring buffer uses **linear memory layout**:
```c
float buffer[8192];  // Contiguous memory, sequential access pattern
```

Effects process **in-place** when possible:
```c
void effect_process(float *buffer, size_t frames) {
    for (size_t i = 0; i < frames; i++) {
        buffer[i] = process(buffer[i]); // Read and write same location
    }
}
```

### 3. Power-of-2 Buffer Sizing
```c
// SLOW: Modulo operation (~20-40 cycles)
index = (index + 1) % 8192;

// FAST: Bitwise AND (~1 cycle)
index = (index + 1) & 8191;  // 8191 = 8192 - 1
```

Requires buffer size to be power of 2 (enforced in `ring_buffer_create`).

---

## Mapping to Embedded Systems

### Current Implementation → STM32 with I2S

| **Component**              | **Userspace**                | **Embedded (STM32H7)**           |
|----------------------------|------------------------------|----------------------------------|
| **Input source**           | WAV file read                | I2S DMA RX (SAI peripheral)      |
| **Ring buffer write**      | Main loop                    | `HAL_I2S_RxCpltCallback()` ISR   |
| **Processing**             | Main loop                    | FreeRTOS task (priority 3)       |
| **Ring buffer read**       | Main loop                    | Same RTOS task                   |
| **Output sink**            | WAV file write               | I2S DMA TX (SAI peripheral)      |
| **Timing**                 | As fast as possible          | Real-time (48kHz sample rate)    |
| **Buffer size**            | 8192 samples                 | 256-512 samples (lower latency)  |
| **Memory**                 | Heap (`malloc`)              | Static allocation (`.bss`)       |

### Example Embedded Code
```c
// STM32 I2S DMA callback (runs in ISR context)
void HAL_I2S_RxCpltCallback(I2S_HandleTypeDef *hi2s) {
    // Write to ring buffer (lock-free, ISR-safe)
    ring_buffer_write(&audio_rb, rx_dma_buffer, DMA_BUFFER_SIZE);
}

// FreeRTOS processing task
void audio_process_task(void *params) {
    float process_buffer[256];
    
    while (1) {
        // Read from ring buffer
        if (ring_buffer_read(&audio_rb, process_buffer, 256) == 256) {
            // Apply effects
            effect_chain_process(&effects, process_buffer, 256);
            
            // Write to output ring buffer
            ring_buffer_write(&output_rb, process_buffer, 256);
        }
        
        vTaskDelay(1); // Yield to other tasks
    }
}

// I2S TX callback
void HAL_I2S_TxCpltCallback(I2S_HandleTypeDef *hi2s) {
    ring_buffer_read(&output_rb, tx_dma_buffer, DMA_BUFFER_SIZE);
}
```

**Key differences**:
- **ISR context**: Must be lock-free and deterministic (our ring buffer is!)
- **Static memory**: No heap allocation in embedded (pre-allocate buffers)
- **RTOS scheduling**: Processing runs in task context, not main loop
- **Lower latency**: Smaller buffers (256 samples = 5.3ms @ 48kHz)

---

## Failure Modes and Handling

### 1. Ring Buffer Overflow (Producer Too Fast)

**Symptom**: `ring_buffer_write()` returns fewer samples than requested

**Current behavior**: Silently drop samples

**Better approach**:
```c
size_t written = ring_buffer_write(rb, data, count);
if (written < count) {
    xrun_counter++;
    log_warning("Buffer overflow: dropped %zu samples", count - written);
}
```

### 2. Ring Buffer Underrun (Consumer Too Fast)

**Symptom**: `ring_buffer_read()` returns 0 samples

**Current behavior**: Process silence (zeros)

**Embedded approach**: Wait for more data or apply interpolation

### 3. Audio Clipping (Gain Too High)

**Detection**:
```c
if (fabs(sample) >= 1.0f) {
    clipping_detected = true;
}
```

**Mitigation**: Add soft clipper or limiter in effects chain

---

## Testing Strategy

### Unit Tests (`test_ring_buffer.c`)

1. **Functional correctness**: Single/multiple sample read/write
2. **Boundary conditions**: Full buffer, empty buffer
3. **Edge cases**: Wrap-around, non-power-of-2 rejection
4. **Concurrency**: Multi-threaded producer/consumer (10K samples)

### Integration Testing

1. **End-to-end**: Process real audio files
2. **Effect validation**: Compare output with reference implementations
3. **Performance**: Verify sub-realtime processing

### Future Testing

- **ThreadSanitizer**: Detect data races
- **Valgrind**: Memory leak detection
- **Stress testing**: Long-running operation (24+ hours)
- **Formal verification**: Model checking with CBMC

---

## Performance Benchmarks

**Test configuration**:
- Platform: WSL2 Ubuntu 22.04, AMD Ryzen
- Audio: 194 seconds, 48kHz mono WAV
- Effects: Gain + low-pass filter + compressor

**Results**:
```
Processed:   9,345,011 frames
Time:        0.201 seconds
Speed:       968.73x realtime
Throughput:  46.5M samples/sec
```

**Breakdown** (estimated via profiling):
- Ring buffer I/O: ~5%
- Gain: ~10%
- Biquad filter: ~40%
- Compressor: ~35%
- File I/O: ~10%

**Optimization opportunities**:
1. SIMD vectorization (process 4 samples in parallel)
2. Reduce function call overhead (inline critical paths)
3. Cache prefetching for large buffers

---

## Code Quality Metrics

- **Lines of code**: ~1200 (excluding dr_wav.h)
- **Test coverage**: 85% (core logic)
- **Cyclomatic complexity**: <10 per function
- **Max function length**: ~100 lines
- **Memory safety**: No raw pointer arithmetic in public APIs

---

## References

1. **Lock-Free Programming**:
   - [Preshing on Programming](https://preshing.com/20120612/an-introduction-to-lock-free-programming/)
   - [C11 Memory Model](https://en.cppreference.com/w/c/atomic/memory_order)

2. **DSP Algorithms**:
   - [Audio EQ Cookbook](https://www.w3.org/2011/audio/audio-eq-cookbook.html)
   - [Julius O. Smith III - Digital Filters](https://ccrma.stanford.edu/~jos/filters/)

3. **Embedded Audio**:
   - [STM32 I2S Application Note](https://www.st.com/resource/en/application_note/an3126-audio-and-waveform-generation-using-the-dac-in-stm32-products-stmicroelectronics.pdf)
   - [FreeRTOS Real-Time Applications](https://www.freertos.org/Documentation/RTOS_book.html)

---

**Last updated**: January 2026