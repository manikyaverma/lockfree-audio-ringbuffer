# Real-Time Audio Processor

A lock-free audio processing pipeline demonstrating embedded systems concepts in userspace. Built to showcase real-time constraints, zero-copy buffer design, and DSP algorithm implementation.

[![Build Status](https://img.shields.io/badge/build-passing-brightgreen)]()
[![License](https://img.shields.io/badge/license-MIT-blue)]()

## 🎯 Project Goals

This project demonstrates:
- **Lock-free concurrency** using atomic operations (SPSC ring buffer)
- **Real-time audio processing** with deterministic latency
- **DSP algorithms** (biquad filters, dynamic range compression)
- **Zero-allocation design** in the audio processing path
- **Clean embedded-style C** architecture

Built as a portfolio project to demonstrate firmware/embedded systems expertise for US-based engineering roles.

---

## 🔧 Features

### Core System
- **Lock-free SPSC ring buffer** with atomic operations (`memory_order_acquire`/`release`)
- **File-based audio processing** (WAV input/output via dr_wav)
- **~1000x realtime processing speed** on typical hardware
- **Zero heap allocations** in audio processing loop
- **Comprehensive unit tests** (9 tests including multi-threaded validation)

### DSP Effects Chain
- **Gain control**: ±60 dB range with dB-to-linear conversion
- **Biquad filters**: Configurable low-pass/high-pass (parametric Q control)
- **Dynamic range compressor**: Threshold, ratio, attack/release envelope follower
- **Chainable effects**: Combine multiple effects in series

---

## 🏗️ Architecture
```
┌─────────────┐      ┌──────────────────┐      ┌─────────────┐
│  Input WAV  │──────▶│  Ring Buffer     │──────▶│  Effects    │
│  (File I/O) │      │  (Lock-Free SPSC)│      │  Chain      │
└─────────────┘      └──────────────────┘      └─────────────┘
                              │                        │
                              │                        │
                              ▼                        ▼
                     ┌──────────────────┐      ┌─────────────┐
                     │  Atomic Indices  │      │ Output WAV  │
                     │  (No Locks!)     │      │ (File I/O)  │
                     └──────────────────┘      └─────────────┘
```

### Threading Model (Conceptual)
This project processes files synchronously, but the architecture maps directly to real-time embedded systems:

| **Userspace (This Project)**   | **Embedded Equivalent**      |
|--------------------------------|------------------------------|
| File read loop                 | I2S DMA RX interrupt         |
| Ring buffer write              | ISR writes to circular buffer|
| Processing loop                | RTOS task (e.g., FreeRTOS)   |
| Ring buffer read               | Task reads from circular buf |
| File write loop                | I2S DMA TX interrupt         |

**Key insight**: The ring buffer decouples the producer (input) from consumer (processing), allowing them to run at different rates without blocking.

---

## 🧠 Design Decisions

### Why Lock-Free?
Mutexes cause priority inversion and non-deterministic blocking in real-time systems. A lock-free SPSC ring buffer:
- **No blocking**: Producer and consumer never wait for each other
- **Cache-friendly**: Linear memory access pattern
- **Predictable latency**: O(1) operations, no syscalls
- **Maps to hardware**: Identical to DMA circular buffers

### Memory Ordering
```c
// Producer (write side)
atomic_store_explicit(&rb->write_index, new_write, memory_order_release);

// Consumer (read side)
size_t read_idx = atomic_load_explicit(&rb->read_index, memory_order_acquire);
```

- **`memory_order_release`**: Ensures all writes to buffer happen-before updating write index
- **`memory_order_acquire`**: Ensures read index is loaded before reading buffer data
- **Relaxed for available()**: Data dependencies provide ordering guarantees

### Power-of-2 Buffer Size
```c
size_t index = (atomic_index & buffer_mask);  // Fast modulo via bitmask
```
Avoids expensive modulo operation (`%`) by using bitwise AND.

---

## 🚀 Build & Run

### Prerequisites
```bash
# Ubuntu/Debian
sudo apt install build-essential libasound2-dev

# Verify
gcc --version
```

### Build
```bash
make
```

### Run Unit Tests
```bash
make test
```

Expected output:
```
Running: create_destroy... PASSED
Running: write_read_single... PASSED
Running: threading... PASSED
...
✓ All tests passed!
```

### Process Audio
```bash
# Basic usage (uses default test_audio/input.wav)
./audio_processor

# Custom files
./audio_processor input.wav output/result.wav

# With effects
./audio_processor input.wav output/boosted.wav --gain 6.0
./audio_processor input.wav output/filtered.wav --lowpass 3000
./audio_processor input.wav output/compressed.wav --compress

# Combined effects
./audio_processor input.wav output/processed.wav \
    --gain 3.0 \
    --lowpass 4000 \
    --compress
```

### Available Options
```
  --gain <dB>          Apply gain in decibels (±60 dB range)
  --lowpass <Hz>       Low-pass filter cutoff frequency
  --highpass <Hz>      High-pass filter cutoff frequency
  --compress           Enable dynamic range compressor (4:1 ratio, -20dB threshold)
  --no-effects         Bypass all effects (measure baseline performance)
  --help               Show usage information
```

---

## 📊 Performance

Measured on WSL2 (Ubuntu 22.04, AMD Ryzen):
```
Audio Info:
  Frames:      9,345,011
  Sample Rate: 48000 Hz
  Duration:    194.69 seconds

Performance:
  Processed:   9,345,011 frames
  Time:        0.201 seconds
  Speed:       968.73x realtime
  Latency:     170.67 ms (ring buffer size: 8192 samples)
```

**Key metrics**:
- **~1000x realtime**: Can process 3+ minutes of audio per second
- **Sub-millisecond processing time per chunk**: 256 samples @ 48kHz = 5.3ms of audio processed in ~0.005ms
- **Zero xruns**: No buffer overflows/underflows in testing

---

## 🎓 Interview Talking Points

### "Walk me through your ring buffer implementation"
> "It's a single-producer-single-consumer lock-free buffer using C11 atomics. The producer updates the write index with `memory_order_release`, ensuring all buffer writes are visible before the index update. The consumer reads with `memory_order_acquire`, ensuring it sees the latest data. Since there's only one writer and one reader, we don't need CAS operations or stronger memory ordering. The buffer size is a power of 2, so indexing uses a bitmask instead of modulo for performance."

### "Why not use mutexes?"
> "Mutexes cause priority inversion in real-time systems. If a high-priority audio thread blocks on a mutex held by a low-priority thread, you get unbounded latency and potential audio glitches (xruns). Lock-free algorithms provide deterministic O(1) operations with no blocking."

### "How would you port this to an embedded system?"
> "Replace file I/O with I2S DMA interrupts. The ring buffer stays identical—it's already designed like a hardware circular buffer. Use an RTOS task for processing instead of the main loop. On an STM32, I'd use HAL_I2S_RxCpltCallback to write to the ring buffer, and a FreeRTOS task to read and process. The lock-free design means the ISR and task can run concurrently without issues."

### "What happens if the buffer overflows?"
> "Currently, writes fail silently if the buffer is full—`ring_buffer_write()` returns the number of samples actually written. In production, I'd add overflow detection and either: (a) drop frames and log an xrun, (b) dynamically increase buffer size, or (c) apply backpressure to the input. The choice depends on whether you prioritize latency or avoiding dropouts."

### "How did you test the lock-free properties?"
> "The unit tests include a multi-threaded test where a producer and consumer thread run concurrently, passing 10,000 samples through the buffer. The test verifies data integrity (each sample matches its expected value) and that no race conditions occur. For more rigorous testing, I'd use ThreadSanitizer or formal verification tools like CBMC."

---

## 📁 Project Structure
```
realtime-audio-processor/
├── src/
│   ├── ring_buffer.c/h      # Lock-free SPSC ring buffer
│   ├── effects.c/h          # DSP effects (gain, filters, compressor)
│   ├── audio_io.c/h         # ALSA wrapper (for future live audio)
│   ├── main.c               # CLI and processing pipeline
│   └── dr_wav.h             # WAV file I/O library (single-header)
├── tests/
│   └── test_ring_buffer.c   # Unit tests (9 tests)
├── docs/
│   └── architecture.md      # Detailed design documentation
├── test_audio/              # Input audio files
├── output/                  # Processed audio output
├── Makefile                 # Build system
└── README.md                # This file
```

---

## 🧪 Testing

### Unit Tests
```bash
make test
```

Tests cover:
- Buffer creation/destruction
- Single and multiple sample read/write
- Boundary conditions (full/empty)
- Wrap-around behavior
- Multi-threaded producer/consumer
- Non-power-of-2 rejection

### Manual Testing
```bash
# Generate test files with different effects
./audio_processor test_audio/input.wav output/gain_test.wav --gain 12.0
./audio_processor test_audio/input.wav output/filter_test.wav --lowpass 2000

# Compare waveforms (requires sox)
play output/gain_test.wav
```

---

## 🔮 Future Enhancements

**If I had more time, I'd add:**

1. **Live audio I/O**: Use the existing ALSA code to process microphone input in real-time
2. **SIMD optimizations**: Vectorize DSP loops using SSE/AVX or ARM NEON
3. **More effects**: Reverb, delay, EQ, distortion
4. **Multi-threading**: Separate producer/processor/consumer threads (triple-buffering)
5. **Embedded port**: Deploy to STM32 or ESP32 with I2S audio codec
6. **Visualization**: Real-time spectrogram or waveform display
7. **JUCE integration**: Turn it into a VST/AU plugin

---

## 🎤 Why This Project?

I built this to demonstrate:
1. **Systems thinking**: Understanding the full stack from hardware DMA to application code
2. **Real-time constraints**: Designing for deterministic latency and zero blocking
3. **Low-level C expertise**: Atomics, memory ordering, cache-friendly data structures
4. **DSP fundamentals**: Implementing textbook algorithms (biquad, envelope follower)
5. **Clean architecture**: Modular design, testability, clear abstractions

This is the kind of code I'd write for a firmware position working on audio devices, sensor processing, or any real-time embedded system.

---

## 📚 References

- [Lock-Free Ring Buffer Design](https://www.boost.org/doc/libs/1_82_0/doc/html/lockfree.html)
- [C11 Atomic Operations](https://en.cppreference.com/w/c/atomic)
- [Audio EQ Cookbook](https://www.w3.org/2011/audio/audio-eq-cookbook.html) (Biquad filter design)
- [Julius O. Smith III - DSP Resources](https://ccrma.stanford.edu/~jos/)

---

## 📄 License

MIT License - see LICENSE file for details.

---

## 👤 Author

**Manikya Verma**  
Firmware / Embedded Systems Engineer  
[GitHub](https://github.com/manikyaverma) | [LinkedIn](https://linkedin.com/in/yourprofile)
