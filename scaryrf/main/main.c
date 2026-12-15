/*
 * ScaryRF - sub-GHz (CC1101) app for retro-go / mariunder-one  [SCAFFOLD]
 *
 * This is the app skeleton: it boots as a retro-go app, brings up the CC1101
 * on SPI3, shows a menu, and lets you pick the carrier frequency and watch the
 * live RSSI. The actual RF features (receive/replay, raw capture, analyser,
 * spectrum, brute force, .sub files) are stubbed - see the per-item TODOs and
 * scaryrf/components/cc1101/cc1101.h.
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

static void handle_action(int item)
{
    switch (item)
    {
    case MENU_SETTINGS:
        rg_gui_alert("Settings",
                     "Use Left/Right on the main screen to change frequency.\n"
                     "More options coming soon.");
        break;

    // TODO: implement each of these against the cc1101 driver.
    case MENU_RECEIVE:
    case MENU_RAW:
    case MENU_ANALYSER:
    case MENU_SPECTRUM:
    case MENU_BRUTE:
    case MENU_SUBFILE:
    default:
        rg_gui_alert(s_menu[item], "Not implemented yet (scaffold).");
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
            rg_system_switch_app(RG_APP_LAUNCHER, 0, 0, 0); // return to launcher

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
