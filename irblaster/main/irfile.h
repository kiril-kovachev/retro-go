/*
 * Minimal parser for Flipper Zero ".ir" remote files (the format used by
 * Flipper-IRDB). Each button is a block separated by '#' lines, either:
 *   type: parsed  -> protocol + address + command
 *   type: raw     -> frequency + duty_cycle + data (us timings)
 * See https://developer.flipper.net/flipperzero/doxygen/infrared_file_format.html
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "ir.h"

#define IR_MAX_BUTTONS  64
#define IR_RAW_POOL     4096        // shared pool of raw timings across buttons

typedef struct {
    char       name[28];
    ir_proto_t proto;
    uint32_t   address;             // parsed
    uint32_t   command;             // parsed
    uint32_t   frequency;           // raw carrier (Hz)
    int        duty;                // raw duty (%)
    int        raw_off;             // raw: start index into pool
    int        raw_len;             // raw: number of timings (0 => parsed)
    bool       usable;              // false if unsupported/too big
} ir_button_t;

typedef struct {
    char        title[40];
    ir_button_t buttons[IR_MAX_BUTTONS];
    int         count;
    uint16_t    pool[IR_RAW_POOL];
    int         pool_used;
} ir_file_t;

// Parse `path` into `f`. Returns true if at least one button was read.
bool ir_file_load(const char *path, ir_file_t *f);
