/*
 * IR transmit driver - see ir.h.
 */
#include "ir.h"

#include <stdlib.h>
#include <string.h>
#include <driver/rmt.h>
#include <rg_system.h>

#define IR_RMT_CHANNEL   RMT_CHANNEL_0
#define IR_TICK_US       1          // clk_div chosen so 1 RMT tick == 1 us
#define IR_RMT_MAX_DUR   32767      // 15-bit duration field

static bool s_inited = false;

void ir_tx_init(void)
{
    if (s_inited)
        return;

    rmt_config_t cfg = {
        .rmt_mode = RMT_MODE_TX,
        .channel = IR_RMT_CHANNEL,
        .gpio_num = IR_GPIO_TX,
        .clk_div = 80,              // 80 MHz / 80 = 1 MHz -> 1 us per tick
        .mem_block_num = 1,
        .flags = 0,
        .tx_config = {
            .carrier_freq_hz = 38000,
            .carrier_level = RMT_CARRIER_LEVEL_HIGH,
            .idle_level = RMT_IDLE_LEVEL_LOW,
            .carrier_duty_percent = 33,
            .carrier_en = true,
            .loop_en = false,
            .idle_output_en = true,
        },
    };

    ESP_ERROR_CHECK(rmt_config(&cfg));
    ESP_ERROR_CHECK(rmt_driver_install(IR_RMT_CHANNEL, 0, 0));
    s_inited = true;
    RG_LOGI("IR RMT ready on GPIO%d", IR_GPIO_TX);
}

// Set the carrier frequency/duty directly (APB clock is 80 MHz, undivided).
static void set_carrier(uint32_t hz, int duty)
{
    if (hz == 0)
    {
        rmt_set_tx_carrier(IR_RMT_CHANNEL, false, 0, 0, RMT_CARRIER_LEVEL_HIGH);
        return;
    }
    if (duty <= 0 || duty >= 100)
        duty = 33;
    uint32_t div = 80000000UL / hz;         // APB ticks per carrier period
    uint32_t high = div * (uint32_t)duty / 100;
    uint32_t low = div - high;
    if (high < 1) high = 1;
    if (low < 1) low = 1;
    rmt_set_tx_carrier(IR_RMT_CHANNEL, true, (uint16_t)high, (uint16_t)low,
                       RMT_CARRIER_LEVEL_HIGH);
}

void ir_tx_raw(const uint16_t *us, int count, uint32_t carrier_hz, int duty_percent, int repeats)
{
    if (!us || count <= 0)
        return;

    ir_tx_init();
    set_carrier(carrier_hz, duty_percent);

    int n_items = (count + 1) / 2;
    rmt_item32_t *items = calloc(n_items, sizeof(rmt_item32_t));
    if (!items)
    {
        RG_LOGE("IR: out of memory for %d items", n_items);
        return;
    }

    for (int i = 0; i < count; i += 2)
    {
        uint32_t d0 = us[i];
        if (d0 > IR_RMT_MAX_DUR) d0 = IR_RMT_MAX_DUR;
        items[i / 2].duration0 = d0;        // mark (carrier on)
        items[i / 2].level0 = 1;
        if (i + 1 < count)
        {
            uint32_t d1 = us[i + 1];
            if (d1 > IR_RMT_MAX_DUR) d1 = IR_RMT_MAX_DUR;
            items[i / 2].duration1 = d1;    // space (carrier off)
            items[i / 2].level1 = 0;
        }
    }

    if (repeats < 1) repeats = 1;
    for (int r = 0; r < repeats; r++)
    {
        rmt_write_items(IR_RMT_CHANNEL, items, n_items, true); // blocks until done
        if (r + 1 < repeats)
            rg_usleep(40000);               // ~40 ms between frames
    }

    free(items);
}

// --- protocol encoders ------------------------------------------------------
// Each builds a mark/space list (us[], alternating mark first) for one frame.
// Bit layouts/timings follow the Flipper Zero firmware so Flipper-IRDB .ir
// files replay identically; all values are sent the way Flipper's common codec
// does (data[0] / bit 0 first, i.e. LSB first) unless noted.

// Pulse-distance: constant mark, the space encodes the bit (NEC family,
// Samsung, Kaseikyo, RCA). `data` is sent over `bits` bits, LSB- or MSB-first,
// with an optional trailing stop mark.
static int enc_pdist(uint16_t *buf, int cap,
                     uint16_t hdr_mark, uint16_t hdr_space,
                     uint16_t bit_mark, uint16_t one_space, uint16_t zero_space,
                     uint64_t data, int bits, bool msb_first, bool stop_mark)
{
    if (2 + bits * 2 + (stop_mark ? 1 : 0) > cap)
        return -1;
    int n = 0;
    buf[n++] = hdr_mark;
    buf[n++] = hdr_space;
    for (int i = 0; i < bits; i++)
    {
        int b = msb_first ? (int)((data >> (bits - 1 - i)) & 1)
                          : (int)((data >> i) & 1);
        buf[n++] = bit_mark;
        buf[n++] = b ? one_space : zero_space;
    }
    if (stop_mark)
        buf[n++] = bit_mark;
    return n;
}

// Pulse-width: constant space, the mark encodes the bit (Sony SIRC). LSB first.
static int enc_pwidth(uint16_t *buf, int cap,
                      uint16_t hdr_mark, uint16_t hdr_space,
                      uint16_t one_mark, uint16_t zero_mark, uint16_t space,
                      uint32_t data, int bits)
{
    if (2 + bits * 2 > cap)
        return -1;
    int n = 0;
    buf[n++] = hdr_mark;
    buf[n++] = hdr_space;
    for (int i = 0; i < bits; i++)
    {
        buf[n++] = ((data >> i) & 1) ? one_mark : zero_mark;
        buf[n++] = space;
    }
    return n;
}

// Coalesce a list of (level, duration) half-symbols into a mark-first
// alternating list, merging adjacent equal levels and dropping a leading space
// (idle before the first carrier burst). Used by the Manchester protocols.
static int emit_manchester(uint16_t *buf, int cap,
                           const uint8_t *lvl, const uint16_t *dur, int nseg)
{
    int n = 0;
    uint8_t cur_lvl = 0;
    uint32_t cur_dur = 0;
    bool have = false;

    for (int i = 0; i <= nseg; i++)
    {
        if (i < nseg && have && lvl[i] == cur_lvl)
        {
            cur_dur += dur[i];                 // merge same-level halves
            continue;
        }
        if (have && !(n == 0 && cur_lvl == 0)) // skip a leading space
        {
            if (n >= cap) return -1;
            buf[n++] = (uint16_t)(cur_dur > 60000 ? 60000 : cur_dur);
        }
        if (i < nseg)
        {
            cur_lvl = lvl[i];
            cur_dur = dur[i];
            have = true;
        }
    }
    return n;
}

// RC5/RC5X: 14 Manchester bits, MSB first, half-bit 889 us. '1' = space,mark
// (off then on); '0' = mark,space.
static int enc_rc5(uint16_t *buf, int cap, uint32_t value14)
{
    uint8_t lvl[64];
    uint16_t dur[64];
    int s = 0;
    const uint16_t U = 889;

    for (int i = 13; i >= 0; i--)
    {
        if ((value14 >> i) & 1) { lvl[s] = 0; dur[s++] = U; lvl[s] = 1; dur[s++] = U; }
        else                    { lvl[s] = 1; dur[s++] = U; lvl[s] = 0; dur[s++] = U; }
    }
    return emit_manchester(buf, cap, lvl, dur, s);
}

// RC6 mode 0: leader 2666/889, start bit, 3 mode bits (000), a double-width
// toggle bit, then 8-bit address + 8-bit command (MSB first). Manchester unit
// 444 us, '1' = mark,space (on then off); '0' = space,mark (opposite of RC5).
static int enc_rc6(uint16_t *buf, int cap, uint32_t addr, uint32_t cmd, int toggle)
{
    uint8_t lvl[96];
    uint16_t dur[96];
    int s = 0;
    const uint16_t U = 444;

    lvl[s] = 1; dur[s++] = 2666;                       // leader mark
    lvl[s] = 0; dur[s++] = 889;                        // leader space
    lvl[s] = 1; dur[s++] = U; lvl[s] = 0; dur[s++] = U; // start bit '1'
    for (int i = 0; i < 3; i++)                        // mode 000 ('0' = space,mark)
    {
        lvl[s] = 0; dur[s++] = U; lvl[s] = 1; dur[s++] = U;
    }
    if (toggle) { lvl[s] = 1; dur[s++] = 2 * U; lvl[s] = 0; dur[s++] = 2 * U; }
    else        { lvl[s] = 0; dur[s++] = 2 * U; lvl[s] = 1; dur[s++] = 2 * U; }

    uint32_t v = ((addr & 0xFF) << 8) | (cmd & 0xFF);
    for (int i = 15; i >= 0; i--)
    {
        if ((v >> i) & 1) { lvl[s] = 1; dur[s++] = U; lvl[s] = 0; dur[s++] = U; }
        else              { lvl[s] = 0; dur[s++] = U; lvl[s] = 1; dur[s++] = U; }
    }
    return emit_manchester(buf, cap, lvl, dur, s);
}

int ir_encode(ir_proto_t p, uint32_t address, uint32_t command,
              uint16_t *us, int cap, uint32_t *carrier_hz, int *repeats)
{
    uint32_t a = address & 0xFF;
    uint32_t c = command & 0xFF;
    int n = -1;

    *carrier_hz = 38000;        // common-codec carrier; overridden per protocol
    *repeats = 1;

    switch (p)
    {
    case IR_NEC:
    {
        uint64_t f = a | ((~a & 0xFF) << 8) | (c << 16) | ((uint64_t)(~c & 0xFF) << 24);
        n = enc_pdist(us, cap, 9000, 4500, 560, 1690, 560, f, 32, false, true);
        break;
    }
    case IR_NECEXT:
    {
        uint64_t f = (address & 0xFFFF) | ((uint64_t)(command & 0xFFFF) << 16);
        n = enc_pdist(us, cap, 9000, 4500, 560, 1690, 560, f, 32, false, true);
        break;
    }
    case IR_NEC42:
    {
        uint32_t a13 = address & 0x1FFF;
        uint64_t f = (uint64_t)a13
                   | ((uint64_t)((~a13) & 0x1FFF) << 13)
                   | ((uint64_t)c << 26)
                   | ((uint64_t)(~c & 0xFF) << 34);
        n = enc_pdist(us, cap, 9000, 4500, 560, 1690, 560, f, 42, false, true);
        break;
    }
    case IR_NEC42EXT:
    {
        uint64_t f = (uint64_t)(address & 0x3FFFFFF)
                   | ((uint64_t)(command & 0xFFFF) << 26);
        n = enc_pdist(us, cap, 9000, 4500, 560, 1690, 560, f, 42, false, true);
        break;
    }
    case IR_SAMSUNG32:
    {
        uint64_t f = a | (a << 8) | (c << 16) | ((uint64_t)(~c & 0xFF) << 24);
        n = enc_pdist(us, cap, 4500, 4500, 560, 1690, 560, f, 32, false, true);
        break;
    }
    case IR_KASEIKYO:
    {
        // Field extraction and parity match the Flipper Kaseikyo codec exactly.
        uint8_t  id = (address >> 24) & 3;
        uint16_t vendor = (address >> 8) & 0xFFFF;
        uint8_t  g1 = (address >> 4) & 0xF;
        uint8_t  g2 = address & 0xF;
        uint8_t  d0 = vendor & 0xFF;
        uint8_t  d1 = vendor >> 8;
        uint8_t  vp = d0 ^ d1; vp = (vp & 0xF) ^ (vp >> 4);
        uint8_t  d2 = (vp & 0xF) | (g1 << 4);
        uint8_t  d3 = (g2 & 0xF) | ((command & 0xF) << 4);
        uint8_t  d4 = ((id & 3) << 6) | ((command >> 4) & 0x3F);
        uint8_t  d5 = d2 ^ d3 ^ d4;
        uint64_t f = (uint64_t)d0 | ((uint64_t)d1 << 8) | ((uint64_t)d2 << 16)
                   | ((uint64_t)d3 << 24) | ((uint64_t)d4 << 32) | ((uint64_t)d5 << 40);
        n = enc_pdist(us, cap, 3456, 1728, 432, 1296, 432, f, 48, false, true);
        break;
    }
    case IR_SIRC:
        n = enc_pwidth(us, cap, 2400, 600, 1200, 600, 600,
                       (command & 0x7F) | ((address & 0x1F) << 7), 12);
        *carrier_hz = 40000; *repeats = 3;          // Sony wants >= 3 frames
        break;
    case IR_SIRC15:
        n = enc_pwidth(us, cap, 2400, 600, 1200, 600, 600,
                       (command & 0x7F) | ((address & 0xFF) << 7), 15);
        *carrier_hz = 40000; *repeats = 3;
        break;
    case IR_SIRC20:
        n = enc_pwidth(us, cap, 2400, 600, 1200, 600, 600,
                       (command & 0x7F) | ((address & 0x1FFF) << 7), 20);
        *carrier_hz = 40000; *repeats = 3;
        break;
    case IR_RC5:
    {
        uint32_t v = (1u << 13) | (1u << 12) | ((address & 0x1F) << 6) | (command & 0x3F);
        n = enc_rc5(us, cap, v);
        *carrier_hz = 36000;
        break;
    }
    case IR_RC5X:
    {
        uint32_t s2 = (~(command >> 6)) & 1;        // field bit = inverted cmd bit 6
        uint32_t v = (1u << 13) | (s2 << 12) | ((address & 0x1F) << 6) | (command & 0x3F);
        n = enc_rc5(us, cap, v);
        *carrier_hz = 36000;
        break;
    }
    case IR_RC6:
        n = enc_rc6(us, cap, address, command, 0);
        *carrier_hz = 36000;
        break;
    case IR_RCA:
    {
        uint32_t ad = address & 0xF, cm = command & 0xFF;
        uint64_t f = ((uint64_t)ad << 20) | ((uint64_t)cm << 12)
                   | (((uint64_t)(~ad) & 0xF) << 8) | ((uint64_t)(~cm) & 0xFF);
        n = enc_pdist(us, cap, 4000, 4000, 500, 2000, 1000, f, 24, true, true);
        break;
    }
    default:
        n = -1;                                      // RAW / unknown
        break;
    }
    return n;
}

ir_proto_t ir_proto_from_string(const char *s)
{
    if (!s) return IR_PROTO_UNKNOWN;
    if (strncmp(s, "NEC42ext", 8) == 0) return IR_NEC42EXT;
    if (strncmp(s, "NEC42", 5) == 0)    return IR_NEC42;
    if (strncmp(s, "NECext", 6) == 0)   return IR_NECEXT;
    if (strncmp(s, "NEC", 3) == 0)      return IR_NEC;
    if (strncmp(s, "Samsung", 7) == 0)  return IR_SAMSUNG32;
    if (strncmp(s, "SIRC20", 6) == 0)   return IR_SIRC20;
    if (strncmp(s, "SIRC15", 6) == 0)   return IR_SIRC15;
    if (strncmp(s, "SIRC", 4) == 0)     return IR_SIRC;
    if (strncmp(s, "Kaseikyo", 8) == 0) return IR_KASEIKYO;
    if (strncmp(s, "RC5X", 4) == 0)     return IR_RC5X;
    if (strncmp(s, "RC5", 3) == 0)      return IR_RC5;
    if (strncmp(s, "RC6", 3) == 0)      return IR_RC6;
    if (strncmp(s, "RCA", 3) == 0)      return IR_RCA;
    return IR_PROTO_UNKNOWN;
}

const char *ir_proto_name(ir_proto_t p)
{
    switch (p)
    {
    case IR_RAW:        return "RAW";
    case IR_NEC:        return "NEC";
    case IR_NECEXT:     return "NECext";
    case IR_NEC42:      return "NEC42";
    case IR_NEC42EXT:   return "NEC42ext";
    case IR_SAMSUNG32:  return "Samsung32";
    case IR_SIRC:       return "SIRC";
    case IR_SIRC15:     return "SIRC15";
    case IR_SIRC20:     return "SIRC20";
    case IR_KASEIKYO:   return "Kaseikyo";
    case IR_RC5:        return "RC5";
    case IR_RC5X:       return "RC5X";
    case IR_RC6:        return "RC6";
    case IR_RCA:        return "RCA";
    default:            return "unknown";
    }
}
