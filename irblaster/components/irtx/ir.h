/*
 * IR transmit driver for retro-go / mariunder-one.
 *
 * Transmit only: the board has an SFH4346 IR LED on GPIO18 (no receiver), so
 * this plays back codes - it does not learn them. Uses the ESP32-S3 RMT
 * peripheral (legacy ESP-IDF 4.4 driver) to generate the 38 kHz carrier and
 * microsecond-accurate mark/space timing in hardware.
 *
 * ir_tx_raw() sends a raw timing list (alternating mark/space, starting with a
 * mark). ir_encode() turns a parsed protocol + address/command into such a
 * list for the common TV protocols. Higher-level Flipper .ir file parsing is
 * in main/irfile.c.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#define IR_GPIO_TX      18          // SFH4346 emitter (also ADC2_CH7, unused here)

typedef enum {
    IR_RAW = 0,
    IR_NEC,         // NEC (8-bit address + command, with inverse bytes)
    IR_NECEXT,      // NEC extended (16-bit address + 16-bit command)
    IR_NEC42,       // NEC42 (13-bit address + 8-bit command, with inverses)
    IR_NEC42EXT,    // NEC42 extended (26-bit address + 16-bit command)
    IR_SAMSUNG32,   // Samsung 32-bit
    IR_SIRC,        // Sony SIRC 12-bit
    IR_SIRC15,      // Sony SIRC 15-bit
    IR_SIRC20,      // Sony SIRC 20-bit
    IR_KASEIKYO,    // Kaseikyo / Panasonic 48-bit
    IR_RC5,         // Philips RC5
    IR_RC5X,        // Philips RC5 extended (7-bit command)
    IR_RC6,         // Philips RC6 mode 0
    IR_RCA,         // RCA 24-bit
    IR_PROTO_UNKNOWN,
} ir_proto_t;

// Bring up the RMT channel on GPIO18. Safe to call more than once.
void ir_tx_init(void);

/*
 * Send a raw OOK/IR timing list. `us` alternates mark, space, mark, ... in
 * microseconds, starting with a mark (carrier on). `carrier_hz` is the carrier
 * (e.g. 38000; 0 = no carrier), `duty_percent` its duty (~33). The whole list
 * is sent `repeats` times.
 */
void ir_tx_raw(const uint16_t *us, int count, uint32_t carrier_hz, int duty_percent, int repeats);

/*
 * Encode a parsed protocol into a mark/space list in us[cap]. Returns the
 * number of entries written, and sets *carrier_hz and *repeats; returns -1 if
 * the protocol is not supported by the encoder (RAW/unknown).
 */
int ir_encode(ir_proto_t p, uint32_t address, uint32_t command,
              uint16_t *us, int cap, uint32_t *carrier_hz, int *repeats);

ir_proto_t  ir_proto_from_string(const char *s);
const char *ir_proto_name(ir_proto_t p);
