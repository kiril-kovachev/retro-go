/*
 * IR Remote - a transmit-only universal remote for retro-go / mariunder-one.
 *
 * The board has an SFH4346 IR LED on GPIO18 (no receiver), so this plays back
 * codes - it does not learn them. It reads a Flipper Zero ".ir" remote file
 * (the Flipper-IRDB format) chosen from the launcher's file browser, lists its
 * buttons, and transmits the selected one over the RMT peripheral.
 *
 * Put .ir files on the SD card under /sd/roms/irblaster/ (the launcher lists
 * files with the "ir" extension for this app).
 *
 * WiFi is deliberately left off, so the ADC2 buttons (A/B/Select/Start) stay
 * usable while the app runs.
 */
#include <rg_system.h>
#include <rg_display.h>
#include <rg_surface.h>
#include <rg_gui.h>
#include <rg_input.h>

#include <string.h>

#include "ir.h"
#include "irfile.h"

static rg_surface_t *framebuffer;
static ir_file_t s_file;          // ~12 KB, kept off the stack
static bool s_loaded = false;
static int s_selected = 0;
static int s_scroll = 0;
static char s_last[28] = "";
static uint32_t s_prev_buttons = 0;

static void event_handler(int event, void *arg)
{
    if (event == RG_EVENT_REDRAW && framebuffer)
        rg_display_submit(framebuffer, 0);
}

static bool pressed(uint32_t buttons, uint32_t key)
{
    return ((s_prev_buttons ^ buttons) & key) && (buttons & key);
}

static void draw_no_file(void)
{
    rg_gui_set_surface(framebuffer);
    rg_surface_fill(framebuffer, NULL, C_BLACK);
    rg_gui_draw_text(RG_GUI_CENTER, 40, 0, "IR Remote", C_WHITE, C_BLACK, 0);
    rg_gui_draw_text(RG_GUI_CENTER, 90, 0, "No .ir file loaded.", C_RED, C_BLACK, 0);
    rg_gui_draw_text(RG_GUI_CENTER, 120, 0, "Pick a remote from the launcher.", C_GRAY, C_BLACK, 0);
    rg_gui_draw_text(RG_GUI_CENTER, 140, 0, "Copy Flipper-IRDB .ir files to", C_GRAY, C_BLACK, 0);
    rg_gui_draw_text(RG_GUI_CENTER, 156, 0, "/sd/roms/irblaster/", C_GRAY, C_BLACK, 0);
    rg_gui_draw_text(RG_GUI_CENTER, RG_GUI_BOTTOM, 0, "Menu: exit", C_GRAY, C_BLACK, 0);
    rg_display_submit(framebuffer, 0);
    rg_display_sync(true);
}

static void draw_list(void)
{
    const rg_display_t *d = rg_display_get_info();
    int H = d->screen.height;

    rg_gui_set_surface(framebuffer);
    rg_surface_fill(framebuffer, NULL, C_BLACK);

    rg_gui_draw_text(RG_GUI_CENTER, 6, 0, s_file.title, C_WHITE, C_BLACK, 0);
    char sub[48];
    snprintf(sub, sizeof(sub), "%d buttons", s_file.count);
    rg_gui_draw_text(RG_GUI_CENTER, 24, 0, sub, C_GRAY, C_BLACK, 0);

    int top = 48;
    int row_h = 16;
    int rows = (H - 24 - top) / row_h;   // leave room for the bottom hint
    if (rows < 1) rows = 1;

    if (s_selected < s_scroll) s_scroll = s_selected;
    if (s_selected >= s_scroll + rows) s_scroll = s_selected - rows + 1;

    for (int i = 0; i < rows; i++)
    {
        int idx = s_scroll + i;
        if (idx >= s_file.count) break;
        ir_button_t *b = &s_file.buttons[idx];
        int y = top + i * row_h;
        rg_color_t fg = (idx == s_selected) ? C_CYAN : (b->usable ? C_WHITE : C_GRAY);
        rg_gui_draw_text(16, y, 0, b->name, fg, C_BLACK, 0);
        rg_gui_draw_text(210, y, 0, ir_proto_name(b->proto), C_GRAY, C_BLACK, 0);
    }

    char hint[64];
    if (s_last[0])
        snprintf(hint, sizeof(hint), "Sent: %s   A: send  Menu: exit", s_last);
    else
        snprintf(hint, sizeof(hint), "A: send   Up/Down: select   Menu: exit");
    rg_gui_draw_text(RG_GUI_CENTER, RG_GUI_BOTTOM, 0, hint, C_GRAY, C_BLACK, 0);

    rg_display_submit(framebuffer, 0);
    rg_display_sync(true);
}

static void send_button(ir_button_t *b)
{
    if (!b->usable)
    {
        rg_gui_alert("IR", "This button's protocol is\nnot supported yet.");
        return;
    }

    if (b->proto == IR_RAW)
    {
        ir_tx_raw(&s_file.pool[b->raw_off], b->raw_len,
                  b->frequency ? b->frequency : 38000,
                  b->duty ? b->duty : 33, 1);
    }
    else
    {
        uint16_t us[300];
        uint32_t carrier = 38000;
        int reps = 1;
        int n = ir_encode(b->proto, b->address, b->command, us, 300, &carrier, &reps);
        if (n > 0)
            ir_tx_raw(us, n, carrier, 33, reps);
        else
        {
            rg_gui_alert("IR", "Could not encode this button.");
            return;
        }
    }

    snprintf(s_last, sizeof(s_last), "%s", b->name);
}

void app_main(void)
{
    const rg_handlers_t handlers = {.event = &event_handler};
    rg_app_t *app = rg_system_init(32000, &handlers, NULL);

    const rg_display_t *display = rg_display_get_info();
    framebuffer = rg_surface_create(display->screen.width, display->screen.height,
                                    RG_PIXEL_565_LE, MEM_FAST);
    rg_surface_fill(framebuffer, NULL, C_BLACK);

    ir_tx_init();

    if (app->romPath && app->romPath[0])
        s_loaded = ir_file_load(app->romPath, &s_file);

    while (1)
    {
        uint32_t buttons = rg_input_read_gamepad();

        if (pressed(buttons, RG_KEY_MENU))
            rg_system_exit();

        if (s_loaded)
        {
            if (pressed(buttons, RG_KEY_UP))
                s_selected = (s_selected - 1 + s_file.count) % s_file.count;
            if (pressed(buttons, RG_KEY_DOWN))
                s_selected = (s_selected + 1) % s_file.count;
            if (pressed(buttons, RG_KEY_A))
                send_button(&s_file.buttons[s_selected]);

            s_prev_buttons = buttons;
            draw_list();
        }
        else
        {
            s_prev_buttons = buttons;
            draw_no_file();
        }

        rg_task_delay(20);
    }
}
