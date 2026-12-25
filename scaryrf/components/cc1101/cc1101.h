/*
 * Minimal TI CC1101 sub-GHz transceiver driver for retro-go (ESP-IDF).
 *
 * Target: mariunder-one (ESP32-S3). The CC1101 module plugs into the board's
 * "Conn_02x04_C1101" header and sits on its own SPI bus (SPI3_HOST), separate
 * from the display/SD bus (SPI2_HOST).
 *
 * Implements an async OOK/ASK receive + replay path:
 *   - cc1101_load_ook_config() programs the modem for transparent async OOK.
 *   - cc1101_ook_receive() captures the demodulated edge timings on GDO0.
 *   - cc1101_ook_transmit() bit-bangs those timings back out (carrier on/off).
 *   - cc1101_ook_transmit_bits() keys a raw bit stream (for brute force).
 * Higher-level features built on this driver (PWM decode, band analyser, RSSI
 * spectrum, De Bruijn brute force, Flipper .sub load/save) live in
 * main/subghz.c.
 *
 * Pin map is the authoritative copy for the app and matches the schematic
 * (also documented in components/retro-go/targets/mariunder-one/config.h).
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <esp_err.h>
#include <driver/spi_master.h>

// ---- Board wiring (mariunder-one schematic) --------------------------------
#define CC1101_SPI_HOST     SPI3_HOST
#define CC1101_PIN_SCK      38
#define CC1101_PIN_MISO     39
#define CC1101_PIN_MOSI     40
#define CC1101_PIN_CS       8
#define CC1101_PIN_GDO0     43   // async serial data: RX output / TX input (also UART0 TX - see config.h note)
#define CC1101_PIN_GDO2     44   // optional second status line (also UART0 RX)

#define CC1101_SPI_CLOCK_HZ 1000000   // conservative; CC1101 supports up to ~6.5 MHz
#define CC1101_XOSC_HZ      26000000  // crystal frequency (26 MHz on most modules)

// Max pulse edges captured/replayed in one frame.
#define CC1101_MAX_TIMINGS  512

// ---- Common ISM frequencies (Hz) -------------------------------------------
#define CC1101_FREQ_315MHZ  315000000UL
#define CC1101_FREQ_433MHZ  433920000UL
#define CC1101_FREQ_868MHZ  868300000UL
#define CC1101_FREQ_915MHZ  915000000UL

// ---- Register addresses (subset) -------------------------------------------
#define CC1101_REG_IOCFG2   0x00
#define CC1101_REG_IOCFG0   0x02
#define CC1101_REG_FIFOTHR  0x03
#define CC1101_REG_PKTCTRL0 0x08
#define CC1101_REG_FSCTRL1  0x0B
#define CC1101_REG_FSCTRL0  0x0C
#define CC1101_REG_FREQ2    0x0D
#define CC1101_REG_FREQ1    0x0E
#define CC1101_REG_FREQ0    0x0F
#define CC1101_REG_MDMCFG4  0x10
#define CC1101_REG_MDMCFG3  0x11
#define CC1101_REG_MDMCFG2  0x12
#define CC1101_REG_MDMCFG1  0x13
#define CC1101_REG_MDMCFG0  0x14
#define CC1101_REG_DEVIATN  0x15
#define CC1101_REG_MCSM0    0x18
#define CC1101_REG_FOCCFG   0x19
#define CC1101_REG_AGCCTRL2 0x1B
#define CC1101_REG_AGCCTRL1 0x1C
#define CC1101_REG_AGCCTRL0 0x1D
#define CC1101_REG_WORCTRL  0x20
#define CC1101_REG_FREND1   0x21
#define CC1101_REG_FREND0   0x22
#define CC1101_REG_FSCAL3   0x23
#define CC1101_REG_FSCAL2   0x24
#define CC1101_REG_FSCAL1   0x25
#define CC1101_REG_FSCAL0   0x26
#define CC1101_REG_TEST2    0x2C
#define CC1101_REG_TEST1    0x2D
#define CC1101_REG_TEST0    0x2E
#define CC1101_REG_PATABLE  0x3E
#define CC1101_REG_TXFIFO   0x3F

// Command strobes (write-only)
#define CC1101_STROBE_SRES  0x30  // reset chip
#define CC1101_STROBE_SRX   0x34  // enable RX
#define CC1101_STROBE_STX   0x35  // enable TX
#define CC1101_STROBE_SIDLE 0x36  // idle
#define CC1101_STROBE_SFRX  0x3A  // flush RX FIFO
#define CC1101_STROBE_SFTX  0x3B  // flush TX FIFO
#define CC1101_STROBE_SNOP  0x3D  // no-op (read status byte)

// Status registers (read with burst bit, see cc1101.c)
#define CC1101_STATUS_PARTNUM   0x30
#define CC1101_STATUS_VERSION   0x31
#define CC1101_STATUS_RSSI      0x34
#define CC1101_STATUS_MARCSTATE 0x35

// ---------------------------------------------------------------------------

/* Initialise SPI3 + GDO pins and reset the chip. Safe to call once. */
esp_err_t cc1101_init(void);

/* True if a CC1101 answered on the bus (VERSION/PARTNUM look sane). */
bool cc1101_present(void);

/* Low-level register access. */
void    cc1101_write_reg(uint8_t addr, uint8_t value);
void    cc1101_write_burst(uint8_t addr, const uint8_t *data, int len);
uint8_t cc1101_read_reg(uint8_t addr);
uint8_t cc1101_read_status(uint8_t addr);   // status regs need the burst bit
uint8_t cc1101_strobe(uint8_t strobe);       // returns the status byte

/* Soft reset (SRES strobe + settle). */
void cc1101_reset(void);

/* Program the carrier frequency (Hz). */
void cc1101_set_frequency(uint32_t freq_hz);

/* Load the transparent async OOK/ASK modem configuration at `freq_hz`. */
void cc1101_load_ook_config(uint32_t freq_hz);

/* Current RSSI in dBm (approx; uses the 433 MHz offset). */
int cc1101_get_rssi_dbm(void);

/* Modem state helpers. */
void cc1101_set_rx(void);
void cc1101_set_tx(void);
void cc1101_set_idle(void);

/* Raw level on GDO0 (demodulated OOK data in async RX mode). */
int cc1101_gdo0_read(void);

/*
 * Capture one OOK frame as signed pulse durations (microseconds): a positive
 * value is a "carrier on" interval, a negative value "carrier off". Capture
 * starts on the first edge and ends on an idle gap (or `timeout_ms`, or when
 * `max` is reached). Returns the number of durations written to `timings`.
 * Requires cc1101_load_ook_config() to have been called first.
 */
int cc1101_ook_receive(int32_t *timings, int max, int timeout_ms);

/*
 * Replay a captured frame `repeats` times, inserting `gap_us` of silence
 * between repeats. Drives GDO0 directly (carrier on for +durations).
 */
void cc1101_ook_transmit(const int32_t *timings, int count, int repeats, int gap_us);

/*
 * Transmit a raw OOK bit stream (one pass): each bit is keyed for `te_us`
 * (1 = carrier on, 0 = off). Used by the De Bruijn brute force.
 */
void cc1101_ook_transmit_bits(const uint8_t *bits, int nbits, int te_us);

/*
 * Note: the async OOK register set in cc1101_load_ook_config() is a sensible
 * default profile and will likely need SmartRF-Studio tuning for a given
 * module/antenna. The decode/analyser/spectrum/brute/.sub logic built on top
 * of this driver lives in main/subghz.c.
 */
