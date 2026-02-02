/**
 * Digital Signal Processing (DSP) Effects Implementation
 * 
 * EFFECTS INCLUDED:
 * 1. Gain Control - Simple amplitude scaling with dB conversion
 * 2. Biquad Filter - Second-order IIR filter (low-pass, high-pass)
 * 3. Dynamic Range Compressor - Reduces dynamic range with envelope follower
 * 
 * DSP THEORY REFERENCES:
 * - Biquad filters: "Audio EQ Cookbook" by Robert Bristow-Johnson
 * - Compressor: "Digital Dynamic Range Compressor Design" (DAFX book)
 * - All algorithms suitable for embedded real-time processing
 * 
 * PERFORMANCE CONSIDERATIONS:
 * - All effects process in-place (no additional memory allocation)
 * - Biquad uses Direct Form I (stable, well-understood)
 * - No branching in inner loops (except compressor threshold check)
 * - Single-precision float for embedded compatibility
 */

#include "effects.h"
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include <string.h>

// ============================================================================
// GAIN EFFECT
// ============================================================================

/**
 * Initialize gain effect with decibel value.
 * 
 * DECIBEL TO LINEAR CONVERSION:
 *   Linear gain = 10^(dB/20)
 * 
 * Examples:
 *   +6 dB  → gain = 1.995 ≈ 2x louder
 *   -6 dB  → gain = 0.501 ≈ 0.5x quieter
 *    0 dB  → gain = 1.0 (unity, no change)
 *   +20 dB → gain = 10.0 (10x louder)
 * 
 * Why use dB scale:
 * - Matches human perception (logarithmic)
 * - Standard in audio industry
 * - Easier to reason about large changes
 * 
 * @param effect Gain effect structure
 * @param gain_db Gain in decibels (typical range: -60 to +60 dB)
 */
void gain_init(gain_effect_t *effect, float gain_db) {
    // Convert dB to linear gain: gain = 10^(dB/20)
    effect->gain = powf(10.0f, gain_db / 20.0f);
}

/**
 * Apply gain to audio buffer.
 * 
 * IMPLEMENTATION:
 * - Simple scalar multiplication (most basic DSP operation)
 * - Processes in-place to avoid memory allocation
 * - Compiler typically auto-vectorizes this loop (SIMD)
 * 
 * OPTIMIZATION OPPORTUNITY:
 * - Manual SIMD: process 4 samples at once with SSE/NEON
 * - Current: ~1 cycle/sample
 * - SIMD:    ~0.25 cycles/sample
 * 
 * @param effect Gain effect structure (contains linear gain)
 * @param buffer Audio samples to process (modified in-place)
 * @param frames Number of samples
 */
void gain_process(gain_effect_t *effect, float *buffer, size_t frames) {
    for (size_t i = 0; i < frames; i++) {
        buffer[i] *= effect->gain;
    }
}

// ============================================================================
// BIQUAD FILTER
// ============================================================================

/**
 * Initialize biquad low-pass filter.
 * 
 * TRANSFER FUNCTION (z-domain):
 *   H(z) = (b0 + b1*z^-1 + b2*z^-2) / (1 + a1*z^-1 + a2*z^-2)
 * 
 * FREQUENCY RESPONSE:
 * - Passes frequencies below cutoff
 * - Attenuates frequencies above cutoff at -12dB/octave (2nd order)
 * - Q factor controls resonance at cutoff (0.707 = Butterworth, no peak)
 * 
 * COEFFICIENT CALCULATION:
 * Based on "Audio EQ Cookbook" by Robert Bristow-Johnson
 * - w0 = 2π * cutoff / sample_rate (normalized frequency)
 * - alpha = sin(w0) / (2*Q) (bandwidth parameter)
 * 
 * NUMERICAL STABILITY:
 * - Coefficients normalized by a0 to avoid division in processing loop
 * - Direct Form I chosen over Direct Form II for stability
 * 
 * @param filter Biquad filter structure
 * @param sample_rate Audio sample rate (e.g., 48000 Hz)
 * @param cutoff_freq Cutoff frequency in Hz (e.g., 3000 Hz)
 * @param q Quality factor (0.5 to 10, typically 0.707 for flat response)
 */
void biquad_lowpass_init(biquad_t *filter, float sample_rate, float cutoff_freq, float q) {
    // Normalized angular frequency: 0 to π (maps 0 Hz to Nyquist)
    float w0 = 2.0f * M_PI * cutoff_freq / sample_rate;
    float cos_w0 = cosf(w0);
    float sin_w0 = sinf(w0);
    float alpha = sin_w0 / (2.0f * q);
    
    // Calculate raw coefficients (before normalization)
    float a0 = 1.0f + alpha;
    
    // Numerator coefficients (feedforward)
    filter->b0 = ((1.0f - cos_w0) / 2.0f) / a0;
    filter->b1 = (1.0f - cos_w0) / a0;
    filter->b2 = ((1.0f - cos_w0) / 2.0f) / a0;
    
    // Denominator coefficients (feedback) - normalized by a0
    filter->a1 = (-2.0f * cos_w0) / a0;
    filter->a2 = (1.0f - alpha) / a0;
    
    // Clear filter state (prevents clicks from previous audio)
    biquad_reset(filter);
}

/**
 * Initialize biquad high-pass filter.
 * 
 * FREQUENCY RESPONSE:
 * - Passes frequencies above cutoff
 * - Attenuates frequencies below cutoff at -12dB/octave
 * - Useful for removing rumble, DC offset, low-frequency noise
 * 
 * COEFFICIENT DIFFERENCES vs Low-Pass:
 * - Numerator: (1 + cos_w0)/2 instead of (1 - cos_w0)/2
 * - Sign flip on b1 coefficient
 * - Denominator identical to low-pass
 * 
 * @param filter Biquad filter structure
 * @param sample_rate Audio sample rate (e.g., 48000 Hz)
 * @param cutoff_freq Cutoff frequency in Hz (e.g., 80 Hz for rumble removal)
 * @param q Quality factor (typically 0.707)
 */
void biquad_highpass_init(biquad_t *filter, float sample_rate, float cutoff_freq, float q) {
    float w0 = 2.0f * M_PI * cutoff_freq / sample_rate;
    float cos_w0 = cosf(w0);
    float sin_w0 = sinf(w0);
    float alpha = sin_w0 / (2.0f * q);
    
    float a0 = 1.0f + alpha;
    
    // High-pass coefficients (note sign differences vs low-pass)
    filter->b0 = ((1.0f + cos_w0) / 2.0f) / a0;
    filter->b1 = -(1.0f + cos_w0) / a0;  // Negative sign here
    filter->b2 = ((1.0f + cos_w0) / 2.0f) / a0;
    filter->a1 = (-2.0f * cos_w0) / a0;
    filter->a2 = (1.0f - alpha) / a0;
    
    biquad_reset(filter);
}

/**
 * Process one sample through biquad filter (Direct Form I).
 * 
 * DIFFERENCE EQUATION:
 *   y[n] = b0*x[n] + b1*x[n-1] + b2*x[n-2] - a1*y[n-1] - a2*y[n-2]
 * 
 * STATE VARIABLES:
 *   x1, x2: Previous 2 input samples
 *   y1, y2: Previous 2 output samples
 * 
 * WHY DIRECT FORM I:
 * - More stable than Direct Form II for fixed-point (we use float, but habit)
 * - Easier to understand and debug
 * - Slightly more memory (4 state vars vs 2) but negligible
 * 
 * NUMERICAL CONSIDERATIONS:
 * - Float precision sufficient for audio (24-bit effective)
 * - For fixed-point embedded: scale to Q15 or Q31 format
 * - Watch for overflow if Q factor is very high (resonance)
 * 
 * @param filter Biquad filter structure with state
 * @param input Current input sample
 * @return Filtered output sample
 */
float biquad_process_sample(biquad_t *filter, float input) {
    // Compute output using difference equation
    // Feedforward (b coeffs) + feedback (a coeffs)
    float output = filter->b0 * input + 
                   filter->b1 * filter->x1 + 
                   filter->b2 * filter->x2 - 
                   filter->a1 * filter->y1 - 
                   filter->a2 * filter->y2;
    
    // Shift input history (x[n-1] ← x[n], x[n-2] ← x[n-1])
    filter->x2 = filter->x1;
    filter->x1 = input;
    
    // Shift output history
    filter->y2 = filter->y1;
    filter->y1 = output;
    
    return output;
}

/**
 * Process buffer through biquad filter.
 * 
 * OPTIMIZATION NOTE:
 * - Processes in-place (no extra buffer allocation)
 * - Could be SIMD-optimized but needs careful handling of state vars
 * - Current implementation: ~5-10 cycles/sample (depends on CPU)
 * 
 * @param filter Biquad filter structure
 * @param buffer Audio samples (modified in-place)
 * @param frames Number of samples
 */
void biquad_process(biquad_t *filter, float *buffer, size_t frames) {
    for (size_t i = 0; i < frames; i++) {
        buffer[i] = biquad_process_sample(filter, buffer[i]);
    }
}

/**
 * Reset filter state to zero.
 * 
 * WHEN TO USE:
 * - After initialization (done automatically)
 * - When switching audio sources (prevents clicks)
 * - On error recovery
 * 
 * NOT thread-safe - call only when filter is not processing.
 */
void biquad_reset(biquad_t *filter) {
    filter->x1 = filter->x2 = 0.0f;
    filter->y1 = filter->y2 = 0.0f;
}

// ============================================================================
// DYNAMIC RANGE COMPRESSOR
// ============================================================================

/**
 * Initialize dynamic range compressor.
 * 
 * PURPOSE:
 * - Reduces dynamic range (difference between loud and quiet parts)
 * - Makes audio more "even" and consistent in volume
 * - Prevents clipping while maximizing perceived loudness
 * 
 * HOW IT WORKS:
 * 1. Envelope follower tracks signal level (with attack/release)
 * 2. When level exceeds threshold, apply gain reduction
 * 3. Gain reduction amount determined by ratio
 * 
 * PARAMETERS EXPLAINED:
 * - Threshold: Level above which compression starts (-20 dB typical)
 * - Ratio: Amount of compression (4:1 = for every 4dB over threshold, only 1dB increase)
 * - Attack: How fast compressor reacts to loud signals (5-10ms typical)
 * - Release: How fast compressor recovers (50-500ms typical)
 * 
 * TIME CONSTANT CALCULATION:
 *   coef = exp(-1 / (time_ms * 0.001 * sample_rate))
 * 
 * This creates exponential decay:
 *   envelope = coef * envelope + (1-coef) * input
 * 
 * @param comp Compressor structure
 * @param threshold_db Compression threshold in dB (e.g., -20)
 * @param ratio Compression ratio (e.g., 4.0 for 4:1)
 * @param attack_ms Attack time in milliseconds (e.g., 10)
 * @param release_ms Release time in milliseconds (e.g., 100)
 * @param sample_rate Audio sample rate (e.g., 48000)
 */
void compressor_init(compressor_t *comp, float threshold_db, float ratio,
                     float attack_ms, float release_ms, float sample_rate) {
    // Convert threshold from dB to linear
    comp->threshold = powf(10.0f, threshold_db / 20.0f);
    comp->ratio = ratio;
    
    // Calculate time constant coefficients (exponential smoothing)
    // Smaller time = faster response = smaller coefficient
    comp->attack_coef = expf(-1.0f / (attack_ms * 0.001f * sample_rate));
    comp->release_coef = expf(-1.0f / (release_ms * 0.001f * sample_rate));
    
    // Initialize envelope follower to zero
    comp->envelope = 0.0f;
}

/**
 * Process buffer through compressor.
 * 
 * ALGORITHM STEPS (per sample):
 * 1. Rectify input (take absolute value)
 * 2. Update envelope follower:
 *    - Fast attack if input > envelope (react quickly to loud sounds)
 *    - Slow release if input < envelope (fade smoothly)
 * 3. Calculate gain reduction:
 *    - If envelope > threshold: reduce gain
 *    - Otherwise: unity gain (no compression)
 * 4. Apply gain to signal
 * 
 * GAIN REDUCTION FORMULA:
 *   overshoot = envelope / threshold (how much over threshold)
 *   gain = overshoot^((1/ratio) - 1)
 * 
 * Example (4:1 ratio, threshold = 0.1, envelope = 0.4):
 *   overshoot = 0.4 / 0.1 = 4.0 (4x over threshold)
 *   gain = 4.0^(0.25 - 1) = 4.0^(-0.75) = 0.5
 *   Result: 4x over threshold becomes 2x (reduced by 6dB)
 * 
 * IMPROVEMENTS FOR PRODUCTION:
 * - Add makeup gain (boost after compression)
 * - Add knee (smooth transition at threshold)
 * - Add look-ahead (peek at future samples for better attack)
 * 
 * @param comp Compressor structure with state
 * @param buffer Audio samples (modified in-place)
 * @param frames Number of samples
 */
void compressor_process(compressor_t *comp, float *buffer, size_t frames) {
    for (size_t i = 0; i < frames; i++) {
        // Rectify input (full-wave rectification)
        float input = fabsf(buffer[i]);
        
        // Envelope follower (asymmetric - fast attack, slow release)
        if (input > comp->envelope) {
            // Attack: quickly respond to louder signals
            comp->envelope = comp->attack_coef * comp->envelope + 
                            (1.0f - comp->attack_coef) * input;
        } else {
            // Release: slowly decay when signal gets quieter
            comp->envelope = comp->release_coef * comp->envelope + 
                            (1.0f - comp->release_coef) * input;
        }
        
        // Compute gain reduction
        float gain = 1.0f;  // Default: no reduction
        
        if (comp->envelope > comp->threshold) {
            // Signal is above threshold - apply compression
            float overshoot = comp->envelope / comp->threshold;
            
            // Gain reduction formula: overshoot^((1/ratio) - 1)
            // ratio=1 → no compression (gain=1)
            // ratio=∞ → limiting (gain→0)
            gain = powf(overshoot, (1.0f / comp->ratio) - 1.0f);
        }
        
        // Apply gain reduction to signal
        buffer[i] *= gain;
    }
}

// ============================================================================
// EFFECT CHAIN
// ============================================================================

/**
 * Initialize effect chain with default settings.
 * 
 * CHAIN ORDER:
 * 1. Gain (if enabled)
 * 2. Filter (if enabled)
 * 3. Compressor (if enabled)
 * 
 * WHY THIS ORDER:
 * - Gain first: adjust input level before processing
 * - Filter before compressor: shape tone before dynamics
 * - Compressor last: control final output level
 * 
 * Alternative orders exist depending on use case (e.g., compressor before EQ)
 * 
 * @param chain Effect chain structure
 * @param sample_rate Audio sample rate (needed for filter/compressor init)
 */
void effect_chain_init(effect_chain_t *chain, float sample_rate) {
    // Initialize all effects with reasonable defaults
    gain_init(&chain->gain, 0.0f);  // 0 dB = unity gain (no change)
    biquad_lowpass_init(&chain->filter, sample_rate, 2000.0f, 0.707f);  // Gentle 2kHz low-pass
    compressor_init(&chain->compressor, -20.0f, 4.0f, 10.0f, 100.0f, sample_rate);
    
    // All effects disabled by default (user must enable explicitly)
    chain->gain_enabled = false;
    chain->filter_enabled = false;
    chain->compressor_enabled = false;
}

/**
 * Process buffer through enabled effects in chain.
 * 
 * DESIGN:
 * - Effects process sequentially (series configuration)
 * - Each effect modifies buffer in-place (no extra allocation)
 * - Disabled effects are skipped (zero overhead)
 * 
 * PERFORMANCE:
 * - Branch prediction friendly (enabled flags rarely change)
 * - Cache-friendly (all effects work on same buffer)
 * - Could parallelize with careful buffer management (not done here)
 * 
 * @param chain Effect chain structure
 * @param buffer Audio samples (modified in-place by each effect)
 * @param frames Number of samples
 */
void effect_chain_process(effect_chain_t *chain, float *buffer, size_t frames) {
    if (chain->gain_enabled) {
        gain_process(&chain->gain, buffer, frames);
    }
    
    if (chain->filter_enabled) {
        biquad_process(&chain->filter, buffer, frames);
    }
    
    if (chain->compressor_enabled) {
        compressor_process(&chain->compressor, buffer, frames);
    }
}