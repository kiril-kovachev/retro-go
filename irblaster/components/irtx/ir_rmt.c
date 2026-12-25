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
// Each appends a pulse-distance frame (LSB first) to buf and returns the count.

static int enc_pulse_distance(uint16_t *buf, int cap, int n,
                              uint16_t hdr_mark, uint16_t hdr_space,
                              uint16_t bit_mark, uint16_t one_space, uint16_t zero_space,
                              uint32_t data, int bits, bool stop_mark)
{
    if (n + 2 + bits * 2 + 1 > cap)
        return -1;
    buf[n++] = hdr_mark;
    buf[n++] = hdr_space;
    for (int i = 0; i < bits; i++)
    {
        buf[n++] = bit_mark;
        buf[n++] = (data & (1u << i)) ? one_space : zero_space;
    }
    if (stop_mark)
        buf[n++] = bit_mark;
    return n;
}

int ir_encode(ir_proto_t p, uint32_t address, uint32_t command,
              uint16_t *us, int cap, uint32_t *carrier_hz, int *repeats)
{
    uint32_t a = address & 0xFF;
    uint32_t c = command & 0xFF;
    int n = -1;

    switch (p)
    {
    case IR_NEC:
    {
        uint32_t frame = a | ((~a & 0xFF) << 8) | (c << 16) | ((~c & 0xFF) << 24);
        n = enc_pulse_distance(us, cap, 0, 9000, 4500, 560, 1690, 560, frame, 32, true);
        *carrier_hz = 38000;
        *repeats = 1;
        break;
    }
    case IR_NECEXT:
    {
        uint32_t frame = (address & 0xFFFF) | ((command & 0xFFFF) << 16);
        n = enc_pulse_distance(us, cap, 0, 9000, 4500, 560, 1690, 560, frame, 32, true);
        *carrier_hz = 38000;
        *repeats = 1;
        break;
    }
    case IR_SAMSUNG32:
    {
        uint32_t frame = a | (a << 8) | (c << 16) | ((~c & 0xFF) << 24);
        n = enc_pulse_distance(us, cap, 0, 4500, 4500, 560, 1690, 560, frame, 32, true);
        *carrier_hz = 38000;
        *repeats = 1;
        break;
    }
    case IR_SIRC:
    {
        // 7 command bits + 5 address bits, LSB first; bit = (1200|600) mark + 600 space
        uint32_t v = (command & 0x7F) | ((address & 0x1F) << 7);
        if (2 + 12 * 2 > cap) { n = -1; break; }
        int k = 0;
        us[k++] = 2400; us[k++] = 600;              // header
        for (int i = 0; i < 12; i++)
        {
            us[k++] = (v & (1u << i)) ? 1200 : 600;
            us[k++] = 600;
        }
        n = k;
        *carrier_hz = 40000;
        *repeats = 3;                                // Sony wants >= 3 frames
        break;
    }
    default:
        n = -1;                                      // RAW / RC5 / unknown
        break;
    }
    return n;
}

ir_proto_t ir_proto_from_string(const char *s)
{
    if (!s) return IR_PROTO_UNKNOWN;
    if (strncmp(s, "NECext", 6) == 0) return IR_NECEXT;
    if (strncmp(s, "NEC", 3) == 0)    return IR_NEC;       // NEC, NEC42 -> treat as NEC
    if (strncmp(s, "Samsung", 7) == 0) return IR_SAMSUNG32;
    if (strncmp(s, "SIRC", 4) == 0)   return IR_SIRC;      // SIRC, SIRC15, SIRC20
    if (strncmp(s, "RC5", 3) == 0)    return IR_RC5;
    return IR_PROTO_UNKNOWN;
}

const char *ir_proto_name(ir_proto_t p)
{
    switch (p)
    {
    case IR_RAW:        return "RAW";
    case IR_NEC:        return "NEC";
    case IR_NECEXT:     return "NECext";
    case IR_SAMSUNG32:  return "Samsung32";
    case IR_SIRC:       return "SIRC";
    case IR_RC5:        return "RC5";
    default:            return "unknown";
    }
}
