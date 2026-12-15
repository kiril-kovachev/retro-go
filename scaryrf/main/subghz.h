/*
 * Higher-level sub-GHz helpers for the ScaryRF app: OOK protocol decode,
 * De Bruijn sequence generation, RSSI analyser / spectrum sweeps and Flipper
 * .sub RAW file I/O. Built on top of the cc1101 driver primitives.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

typedef struct {
    int      protocol;  // 1 = PWM (PT2262/EV1527 family); 0 = not decoded
    int      bits;      // number of data bits recovered
    uint64_t code;      // decoded value (MSB first)
    int      te_us;     // base pulse width (us)
} subghz_decoded_t;

/*
 * Decode a captured OOK frame (signed pulse durations, + = carrier on) into a
 * PWM fixed-code value. Handles the common short/long PWM remotes. Returns true
 * if at least 8 clean bits were recovered.
 */
bool subghz_decode(const int32_t *timings, int count, subghz_decoded_t *out);

/*
 * Generate a binary De Bruijn B(2,n) sequence into seq_out (which must hold at
 * least 2^n bytes, one bit per byte). Returns the length (2^n), or 0 on error.
 * n must be 1..16.
 */
int subghz_make_debruijn(int n, uint8_t *seq_out);

/*
 * Sweep RSSI across `n` frequencies (chip must be initialised). Returns the
 * index of the strongest and writes its dBm to *best_rssi.
 */
int subghz_analyse(const uint32_t *freqs, int n, int *best_rssi);

/*
 * Sweep RSSI across [center - span/2, center + span/2] into rssi_out[bins].
 */
void subghz_spectrum(uint32_t center_hz, uint32_t span_hz, int bins, int *rssi_out);

/*
 * Flipper-compatible .sub RAW file save/load. Timings are signed microseconds
 * (+ carrier on). save returns true on success; load returns the number of
 * timings read (0 on failure) and sets *freq_hz.
 */
bool subghz_save_sub(const char *path, uint32_t freq_hz, const int32_t *timings, int count);
int  subghz_load_sub(const char *path, uint32_t *freq_hz, int32_t *timings, int max);
