/*
 * Higher-level sub-GHz helpers - see subghz.h.
 */
#include "subghz.h"
#include "cc1101.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rg_system.h>

// ---- OOK PWM decode --------------------------------------------------------

static inline int iabs32(int32_t v) { return v < 0 ? -v : v; }

bool subghz_decode(const int32_t *timings, int count, subghz_decoded_t *out)
{
    if (!timings || count < 16 || !out)
        return false;

    // Base pulse width = the shortest non-glitch pulse in the frame.
    int te = 1 << 30;
    for (int i = 0; i < count; i++)
    {
        int a = iabs32(timings[i]);
        if (a >= 50 && a < te) // ignore sub-50us glitches
            te = a;
    }
    if (te <= 0 || te == (1 << 30))
        return false;

    // Align to the first "carrier on" (high) pulse.
    int start = -1;
    for (int i = 0; i < count - 1; i++)
        if (timings[i] > 0) { start = i; break; }
    if (start < 0)
        return false;

    uint64_t code = 0;
    int bits = 0;

    for (int i = start; i + 1 < count; i += 2)
    {
        int32_t h = timings[i];
        int32_t l = timings[i + 1];
        if (h <= 0 || l >= 0) // expect high then low
            break;

        int hz = (iabs32(h) + te / 2) / te; // rounded multiples of te
        int lz = (iabs32(l) + te / 2) / te;

        int bit;
        if (hz == 1 && lz >= 2)
            bit = 0; // short high, long low
        else if (hz >= 2 && lz == 1)
            bit = 1; // long high, short low
        else
            break; // sync gap or unknown symbol -> end of frame

        code = (code << 1) | (uint64_t)bit;
        if (++bits >= 64)
            break;
    }

    if (bits < 8)
        return false;

    out->protocol = 1;
    out->bits = bits;
    out->code = code;
    out->te_us = te;
    RG_LOGI("Decoded PWM: %d bits, code=0x%llX, te=%dus", bits,
            (unsigned long long)code, te);
    return true;
}

// ---- De Bruijn B(2,n) ------------------------------------------------------

static void db_gen(int t, int p, int n, uint8_t *a, uint8_t *seq, int *len)
{
    if (t > n)
    {
        if (n % p == 0)
            for (int j = 1; j <= p; j++)
                seq[(*len)++] = a[j];
    }
    else
    {
        a[t] = a[t - p];
        db_gen(t + 1, p, n, a, seq, len);
        for (int j = a[t - p] + 1; j < 2; j++)
        {
            a[t] = (uint8_t)j;
            db_gen(t + 1, t, n, a, seq, len);
        }
    }
}

int subghz_make_debruijn(int n, uint8_t *seq_out)
{
    if (n < 1 || n > 16 || !seq_out)
        return 0;
    uint8_t a[17] = {0};
    int len = 0;
    db_gen(1, 1, n, a, seq_out, &len);
    return len; // == 2^n
}

// ---- RSSI sweeps -----------------------------------------------------------

static int read_rssi_at(uint32_t freq_hz)
{
    cc1101_set_idle();
    cc1101_set_frequency(freq_hz);
    cc1101_set_rx();             // MCSM0 auto-calibrates IDLE->RX
    rg_usleep(3000);             // let AGC/RSSI settle
    int best = -127;
    for (int i = 0; i < 4; i++)  // a few samples, keep the strongest
    {
        int r = cc1101_get_rssi_dbm();
        if (r > best)
            best = r;
        rg_usleep(1000);
    }
    return best;
}

int subghz_analyse(const uint32_t *freqs, int n, int *best_rssi)
{
    int best_idx = 0, best = -127;
    for (int i = 0; i < n; i++)
    {
        int r = read_rssi_at(freqs[i]);
        if (r > best) { best = r; best_idx = i; }
    }
    cc1101_set_idle();
    if (best_rssi)
        *best_rssi = best;
    return best_idx;
}

void subghz_spectrum(uint32_t center_hz, uint32_t span_hz, int bins, int *rssi_out)
{
    if (bins <= 0 || !rssi_out)
        return;
    uint32_t start = center_hz - span_hz / 2;
    uint32_t step = span_hz / (uint32_t)bins;
    for (int i = 0; i < bins; i++)
        rssi_out[i] = read_rssi_at(start + step * (uint32_t)i);
    cc1101_set_idle();
}

// ---- Flipper .sub RAW files ------------------------------------------------

bool subghz_save_sub(const char *path, uint32_t freq_hz, const int32_t *timings, int count)
{
    if (!path || !timings || count <= 0)
        return false;

    FILE *fp = fopen(path, "w");
    if (!fp)
    {
        RG_LOGE("Could not open %s for writing", path);
        return false;
    }

    fprintf(fp, "Filetype: Flipper SubGhz RAW File\n");
    fprintf(fp, "Version: 1\n");
    fprintf(fp, "Frequency: %lu\n", (unsigned long)freq_hz);
    fprintf(fp, "Preset: FuriHalSubGhzPresetOok650Async\n");
    fprintf(fp, "Protocol: RAW\n");

    // Flipper splits RAW_Data into chunks; ~512 values per line is plenty.
    for (int i = 0; i < count; i++)
    {
        if (i % 512 == 0)
            fprintf(fp, "%sRAW_Data:", i ? "\n" : "");
        fprintf(fp, " %ld", (long)timings[i]);
    }
    fprintf(fp, "\n");
    fclose(fp);
    RG_LOGI("Saved %d timings to %s", count, path);
    return true;
}

int subghz_load_sub(const char *path, uint32_t *freq_hz, int32_t *timings, int max)
{
    if (!path || !timings || max <= 0)
        return 0;

    FILE *fp = fopen(path, "r");
    if (!fp)
    {
        RG_LOGE("Could not open %s", path);
        return 0;
    }

    char line[1024];
    int count = 0;
    if (freq_hz)
        *freq_hz = CC1101_FREQ_433MHZ;

    while (fgets(line, sizeof(line), fp))
    {
        if (strncmp(line, "Frequency:", 10) == 0)
        {
            if (freq_hz)
                *freq_hz = (uint32_t)strtoul(line + 10, NULL, 10);
        }
        else if (strncmp(line, "RAW_Data:", 9) == 0)
        {
            char *p = line + 9;
            char *end;
            while (count < max)
            {
                long v = strtol(p, &end, 10);
                if (end == p) // no more numbers on this line
                    break;
                timings[count++] = (int32_t)v;
                p = end;
            }
        }
    }
    fclose(fp);
    RG_LOGI("Loaded %d timings from %s", count, path);
    return count;
}
