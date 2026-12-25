/*
 * ScaryRF - sub-GHz (CC1101) app for retro-go / mariunder-one
 *
 * Boots as a retro-go app, brings up the CC1101 on SPI3, and implements the
 * core sub-GHz features: OOK receive/replay with PWM decode, raw capture, a
 * band analyser and RSSI spectrum sweep, a De Bruijn brute force, and
 * Flipper-compatible .sub save/load on the SD card. Use Left/Right on the main
 * screen to pick the carrier frequency.
 *
 * Note: this app deliberately does NOT start WiFi, so the CC1101 work is not
 * disturbed and - importantly on mariunder-one - the A/B/Start/Select buttons
 * (wired to ADC2) stay readable, since ADC2 is only blocked while WiFi runs.
 *
 * Ported in spirit from https://github.com/FernandoHansen666/ScaryRF-315-433mhz
 * (GPLv3). Verify licence compatibility before shipping combined code.
 */
#include <rg_system.h>
#include <rg_display.h>
#include <rg_surface.h>
#include <rg_gui.h>
#include <rg_input.h>

#include "cc1101.h"
#include "subghz.h"

#include <rg_storage.h>
#include <stdlib.h>
#include <string.h>

#define SUB_DIR  RG_STORAGE_ROOT "/scaryrf"
#define SUB_FILE SUB_DIR "/capture.sub"

static rg_surface_t *framebuffer;

enum {
    MENU_RECEIVE = 0,
    MENU_RAW,
    MENU_ANALYSER,
    MENU_SPECTRUM,
    MENU_BRUTE,
    MENU_SUBFILE,
    MENU_SETTINGS,
    MENU_COUNT,
};

static const char *s_menu[MENU_COUNT] = {
    "Receive / Replay",
    "Raw Capture",
    "Band Analyser",
    "Spectrum",
    "Brute Force",
    "Load .sub (SD)",
    "Settings",
};

static const uint32_t s_freqs[] = {
    CC1101_FREQ_315MHZ, CC1101_FREQ_433MHZ, CC1101_FREQ_868MHZ, CC1101_FREQ_915MHZ,
};
static const char *s_freq_labels[] = {"315 MHz", "433.92 MHz", "868.3 MHz", "915 MHz"};
#define FREQ_COUNT (sizeof(s_freqs) / sizeof(s_freqs[0]))

static int s_selected = 0;
static int s_freq_idx = 1;      // default 433 MHz
static bool s_chip_ok = false;
static uint32_t s_prev_buttons = 0;

static void event_handler(int event, void *arg)
{
    if (event == RG_EVENT_REDRAW && framebuffer)
        rg_display_submit(framebuffer, 0);
}

static void draw_ui(void)
{
    rg_surface_t *fb = framebuffer;
    rg_gui_set_surface(fb);
    rg_surface_fill(fb, NULL, C_BLACK);

    rg_gui_draw_text(RG_GUI_CENTER, 8, 0, "ScaryRF - Sub-GHz (CC1101)", C_WHITE, C_BLACK, 0);

    char status[64];
    snprintf(status, sizeof(status), "Radio: %s   Freq: %s",
             s_chip_ok ? "detected" : "NOT FOUND", s_freq_labels[s_freq_idx]);
    rg_gui_draw_text(RG_GUI_CENTER, 26, 0, status, s_chip_ok ? C_GREEN : C_RED, C_BLACK, 0);

    if (s_chip_ok)
    {
        char rssi[32];
        snprintf(rssi, sizeof(rssi), "RSSI: %d dBm", cc1101_get_rssi_dbm());
        rg_gui_draw_text(RG_GUI_CENTER, 42, 0, rssi, C_GRAY, C_BLACK, 0);
    }

    int top = 72;
    for (int i = 0; i < MENU_COUNT; i++)
    {
        rg_color_t fg = (i == s_selected) ? C_CYAN : C_WHITE;
        rg_gui_draw_text(24, top + i * 18, 0, s_menu[i], fg, C_BLACK, 0);
    }

    rg_gui_draw_text(RG_GUI_CENTER, RG_GUI_BOTTOM, 0,
                     "A: open   Left/Right: freq   Menu: exit", C_GRAY, C_BLACK, 0);
}

// Returns true on a rising edge of `key`.
static bool pressed(uint32_t buttons, uint32_t key)
{
    return ((s_prev_buttons ^ buttons) & key) && (buttons & key);
}

// Captured OOK frame (signed pulse durations in microseconds).
static int32_t s_timings[CC1101_MAX_TIMINGS];
static int s_tim_count = 0;

static void screen_msg(const char *line1, const char *line2)
{
    rg_gui_set_surface(framebuffer);
    rg_surface_fill(framebuffer, NULL, C_BLACK);
    rg_gui_draw_text(RG_GUI_CENTER, 96, 0, line1, C_WHITE, C_BLACK, 0);
    if (line2)
        rg_gui_draw_text(RG_GUI_CENTER, 120, 0, line2, C_GRAY, C_BLACK, 0);
    rg_display_submit(framebuffer, 0);
    rg_display_sync(true);
}

// Format a frequency in Hz as "433.920 MHz" (integer only; newlib-nano safe).
static void fmt_freq(uint32_t hz, char *out, int n)
{
    snprintf(out, n, "%lu.%03lu MHz",
             (unsigned long)(hz / 1000000u),
             (unsigned long)((hz % 1000000u) / 1000u));
}

// Capture an OOK frame at the selected frequency, then let the user replay it.
static void do_receive_replay(void)
{
    if (!s_chip_ok)
    {
        rg_gui_alert("Receive", "No CC1101 detected.");
        return;
    }

    cc1101_load_ook_config(s_freqs[s_freq_idx]);
    screen_msg("Listening for a signal...", s_freq_labels[s_freq_idx]);

    s_tim_count = cc1101_ook_receive(s_timings, CC1101_MAX_TIMINGS, 10000);
    if (s_tim_count <= 0)
    {
        rg_gui_alert("Receive", "No signal captured.\nMove closer to the remote and retry.");
        return;
    }

    subghz_decoded_t dec;
    bool decoded = subghz_decode(s_timings, s_tim_count, &dec);

    char l_code[48];
    if (decoded)
        snprintf(l_code, sizeof(l_code), "Code 0x%llX  (%d bits)",
                 (unsigned long long)dec.code, dec.bits);
    else
        snprintf(l_code, sizeof(l_code), "Raw frame (no known protocol)");

    uint32_t prev = rg_input_read_gamepad();
    while (1)
    {
        uint32_t b = rg_input_read_gamepad();
        uint32_t rising = (prev ^ b) & b;

        rg_gui_set_surface(framebuffer);
        rg_surface_fill(framebuffer, NULL, C_BLACK);
        rg_gui_draw_text(RG_GUI_CENTER, 24, 0, "Capture", C_WHITE, C_BLACK, 0);
        char hdr[64];
        snprintf(hdr, sizeof(hdr), "%d pulses @ %s", s_tim_count, s_freq_labels[s_freq_idx]);
        rg_gui_draw_text(RG_GUI_CENTER, 72, 0, hdr, C_GREEN, C_BLACK, 0);
        rg_gui_draw_text(RG_GUI_CENTER, 92, 0, l_code, decoded ? C_YELLOW : C_GRAY, C_BLACK, 0);
        rg_gui_draw_text(RG_GUI_CENTER, 132, 0, "A: Replay   Sel: Save", C_CYAN, C_BLACK, 0);
        rg_gui_draw_text(RG_GUI_CENTER, 150, 0, "B: Back", C_CYAN, C_BLACK, 0);
        rg_display_submit(framebuffer, 0);
        rg_display_sync(true);

        if (rising & RG_KEY_A)
        {
            screen_msg("Transmitting...", s_freq_labels[s_freq_idx]);
            cc1101_ook_transmit(s_timings, s_tim_count, 5, 15000);
            rg_gui_alert("Transmit", "Sent.");
            prev = rg_input_read_gamepad();
            continue;
        }
        if (rising & RG_KEY_SELECT)
        {
            rg_storage_mkdir(SUB_DIR);
            bool ok = subghz_save_sub(SUB_FILE, s_freqs[s_freq_idx], s_timings, s_tim_count);
            rg_gui_alert("Save", ok ? "Saved to\n" SUB_FILE : "Save failed (SD card?).");
            prev = rg_input_read_gamepad();
            continue;
        }
        if (rising & RG_KEY_B)
            break;

        prev = b;
        rg_task_delay(20);
    }

    cc1101_set_idle(); // leave the radio quiet on the way back to the menu
}

// ---- Band analyser: sweep common sub-GHz frequencies, report the strongest --

static const uint32_t s_scan_freqs[] = {
    300000000u, 303875000u, 304250000u, 310000000u, 315000000u, 318000000u,
    330000000u, 390000000u, 418000000u, 433075000u, 433420000u, 433920000u,
    434420000u, 438900000u, 868300000u, 868950000u, 915000000u, 925000000u,
};
#define SCAN_COUNT (sizeof(s_scan_freqs) / sizeof(s_scan_freqs[0]))

static void do_analyser(void)
{
    if (!s_chip_ok) { rg_gui_alert("Analyser", "No CC1101 detected."); return; }

    screen_msg("Scanning bands...", "Measuring RSSI");
    int best_rssi = -127;
    int idx = subghz_analyse(s_scan_freqs, SCAN_COUNT, &best_rssi);

    char f[32], msg[96];
    fmt_freq(s_scan_freqs[idx], f, sizeof(f));
    snprintf(msg, sizeof(msg), "Strongest band:\n%s\nRSSI %d dBm", f, best_rssi);
    rg_gui_alert("Band Analyser", msg);
}

// ---- RSSI spectrum: sweep a window around the current frequency -------------

static void do_spectrum(void)
{
    if (!s_chip_ok) { rg_gui_alert("Spectrum", "No CC1101 detected."); return; }

    const rg_display_t *d = rg_display_get_info();
    int W = d->screen.width, H = d->screen.height;
    const int bins = 64;
    static int rssi[64];
    uint32_t center = s_freqs[s_freq_idx];
    uint32_t span = 4000000u; // +/- 2 MHz

    uint32_t prev = rg_input_read_gamepad();
    while (1)
    {
        subghz_spectrum(center, span, bins, rssi);

        rg_gui_set_surface(framebuffer);
        rg_surface_fill(framebuffer, NULL, C_BLACK);

        char f[32], hdr[64];
        fmt_freq(center, f, sizeof(f));
        snprintf(hdr, sizeof(hdr), "Center %s  +/-2 MHz", f);
        rg_gui_draw_text(RG_GUI_CENTER, 6, 0, hdr, C_WHITE, C_BLACK, 0);

        int base_y = H - 24;
        int graph_h = base_y - 40;
        int bw = W / bins;
        if (bw < 1) bw = 1;
        for (int i = 0; i < bins; i++)
        {
            int v = rssi[i] + 110;          // map ~ -110..-30 dBm
            if (v < 0) v = 0;
            if (v > 80) v = 80;
            int h = v * graph_h / 80;
            rg_color_t col = (rssi[i] > -60) ? C_RED : (rssi[i] > -80) ? C_YELLOW : C_GREEN;
            rg_gui_draw_rect(i * bw, base_y - h, bw > 1 ? bw - 1 : 1, h, 0, 0, col);
        }

        rg_gui_draw_text(RG_GUI_CENTER, H - 16, 0, "Left/Right: tune   B: back", C_GRAY, C_BLACK, 0);
        rg_display_submit(framebuffer, 0);
        rg_display_sync(true);

        uint32_t b = rg_input_read_gamepad();
        uint32_t rising = (prev ^ b) & b;
        if (rising & RG_KEY_B) break;
        if (rising & RG_KEY_LEFT)  center -= span / 4;
        if (rising & RG_KEY_RIGHT) center += span / 4;
        prev = b;
    }
    cc1101_set_idle();
}

// ---- De Bruijn brute force of all 12-bit OOK codes --------------------------

static void do_brute(void)
{
    if (!s_chip_ok) { rg_gui_alert("Brute Force", "No CC1101 detected."); return; }

    if (!rg_gui_confirm("Brute Force",
            "Transmit a De Bruijn sweep of all 12-bit\n"
            "OOK codes at the current frequency?\n"
            "This keys the transmitter.", false))
        return;

    const int bits = 12;
    const int te = 350;                      // us per chip
    int seqlen = 1 << bits;                  // 4096
    uint8_t *seq = malloc((size_t)seqlen + bits);
    if (!seq) { rg_gui_alert("Brute Force", "Out of memory."); return; }

    int n = subghz_make_debruijn(bits, seq);
    for (int i = 0; i < bits - 1; i++)       // wrap to cover the cyclic window
        seq[n + i] = seq[i];
    int total = n + bits - 1;

    cc1101_load_ook_config(s_freqs[s_freq_idx]);

    char f[32];
    fmt_freq(s_freqs[s_freq_idx], f, sizeof(f));

    int pass = 0;
    while (1)
    {
        char l2[80];
        snprintf(l2, sizeof(l2), "%s  pass %d  (B: stop)", f, pass + 1);
        screen_msg("Brute forcing...", l2);

        cc1101_ook_transmit_bits(seq, total, te);
        pass++;

        if ((rg_input_read_gamepad() & RG_KEY_B) || pass >= 10)
            break;
    }

    free(seq);
    cc1101_set_idle();
    rg_gui_alert("Brute Force", "Done.");
}

// ---- Load a saved .sub capture from the SD card and optionally replay it -----

static void do_subfile(void)
{
    if (!s_chip_ok) { rg_gui_alert("Load .sub", "No CC1101 detected."); return; }
    if (!rg_storage_ready()) { rg_gui_alert("Load .sub", "No SD card."); return; }

    uint32_t freq = CC1101_FREQ_433MHZ;
    s_tim_count = subghz_load_sub(SUB_FILE, &freq, s_timings, CC1101_MAX_TIMINGS);
    if (s_tim_count <= 0)
    {
        rg_gui_alert("Load .sub", "No capture found:\n" SUB_FILE);
        return;
    }

    char f[32], hdr[64];
    fmt_freq(freq, f, sizeof(f));
    snprintf(hdr, sizeof(hdr), "%d pulses @ %s", s_tim_count, f);

    cc1101_load_ook_config(freq);

    uint32_t prev = rg_input_read_gamepad();
    while (1)
    {
        rg_gui_set_surface(framebuffer);
        rg_surface_fill(framebuffer, NULL, C_BLACK);
        rg_gui_draw_text(RG_GUI_CENTER, 24, 0, "Loaded .sub", C_WHITE, C_BLACK, 0);
        rg_gui_draw_text(RG_GUI_CENTER, 80, 0, hdr, C_GREEN, C_BLACK, 0);
        rg_gui_draw_text(RG_GUI_CENTER, 120, 0, "A: Replay   B: Back", C_CYAN, C_BLACK, 0);
        rg_display_submit(framebuffer, 0);
        rg_display_sync(true);

        uint32_t b = rg_input_read_gamepad();
        uint32_t rising = (prev ^ b) & b;
        if (rising & RG_KEY_A)
        {
            screen_msg("Transmitting...", f);
            cc1101_ook_transmit(s_timings, s_tim_count, 5, 15000);
            rg_gui_alert("Transmit", "Sent.");
            prev = rg_input_read_gamepad();
            continue;
        }
        if (rising & RG_KEY_B) break;
        prev = b;
        rg_task_delay(20);
    }
    cc1101_set_idle();
}

static void handle_action(int item)
{
    switch (item)
    {
    case MENU_RECEIVE:
    case MENU_RAW:
        do_receive_replay();
        break;
    case MENU_ANALYSER:
        do_analyser();
        break;
    case MENU_SPECTRUM:
        do_spectrum();
        break;
    case MENU_BRUTE:
        do_brute();
        break;
    case MENU_SUBFILE:
        do_subfile();
        break;

    case MENU_SETTINGS:
        rg_gui_alert("Settings",
                     "Use Left/Right on the main screen to change frequency.\n"
                     "Captures save to " SUB_FILE);
        break;

    default:
        break;
    }
}

void app_main(void)
{
    const rg_handlers_t handlers = {
        .event = &event_handler,
    };

    rg_app_t *app = rg_system_init(32000, &handlers, NULL);
    (void)app;

    const rg_display_t *display = rg_display_get_info();
    framebuffer = rg_surface_create(display->screen.width, display->screen.height,
                                    RG_PIXEL_565_LE, MEM_FAST);
    rg_surface_fill(framebuffer, NULL, C_BLACK);

    if (cc1101_init() == ESP_OK)
    {
        s_chip_ok = cc1101_present();
        cc1101_set_frequency(s_freqs[s_freq_idx]);
    }

    while (1)
    {
        uint32_t buttons = rg_input_read_gamepad();

        if (pressed(buttons, RG_KEY_MENU))
            rg_system_exit(); // return to launcher (switches to the launcher partition)

        if (pressed(buttons, RG_KEY_UP))
            s_selected = (s_selected - 1 + MENU_COUNT) % MENU_COUNT;
        if (pressed(buttons, RG_KEY_DOWN))
            s_selected = (s_selected + 1) % MENU_COUNT;

        if (pressed(buttons, RG_KEY_LEFT) || pressed(buttons, RG_KEY_RIGHT))
        {
            int dir = pressed(buttons, RG_KEY_RIGHT) ? 1 : -1;
            s_freq_idx = (s_freq_idx + dir + FREQ_COUNT) % FREQ_COUNT;
            if (s_chip_ok)
                cc1101_set_frequency(s_freqs[s_freq_idx]);
        }

        if (pressed(buttons, RG_KEY_A))
            handle_action(s_selected);

        s_prev_buttons = buttons;

        draw_ui();
        rg_display_submit(framebuffer, 0);
        rg_display_sync(true);
        rg_task_delay(20); // ~50 Hz, keeps the watchdog happy and debounces input
    }
}
