/*
 * Minimal TI CC1101 sub-GHz transceiver driver for retro-go (ESP-IDF).
 *
 * Target: mariunder-one (ESP32-S3). The CC1101 module plugs into the board's
 * "Conn_02x04_C1101" header and sits on its own SPI bus (SPI3_HOST), separate
 * from the display/SD bus (SPI2_HOST).
 *
 * This is a SCAFFOLD: it implements chip detection, register access, frequency
 * programming and RSSI reads. The OOK/ASK modem configuration and the
 * receive/transmit paths (interrupt capture on GDO0, bit-banged replay) are
 * stubbed with TODOs - see the notes on each function.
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
#define CC1101_PIN_GDO0     43   // RX data / interrupt line (also UART0 TX - see config.h note)
#define CC1101_PIN_GDO2     44   // optional second status line (also UART0 RX)

#define CC1101_SPI_CLOCK_HZ 1000000   // conservative; CC1101 supports up to ~6.5 MHz
#define CC1101_XOSC_HZ      26000000  // crystal frequency (26 MHz on most modules)

// ---- Common ISM frequencies (Hz) -------------------------------------------
#define CC1101_FREQ_315MHZ  315000000UL
#define CC1101_FREQ_433MHZ  433920000UL
#define CC1101_FREQ_868MHZ  868300000UL
#define CC1101_FREQ_915MHZ  915000000UL

// ---- Register / strobe addresses (subset) ----------------------------------
// Config registers
#define CC1101_REG_IOCFG2   0x00
#define CC1101_REG_IOCFG0   0x02
#define CC1101_REG_FIFOTHR  0x03
#define CC1101_REG_PKTCTRL0 0x08
#define CC1101_REG_FREQ2    0x0D
#define CC1101_REG_FREQ1    0x0E
#define CC1101_REG_FREQ0    0x0F
#define CC1101_REG_MDMCFG4  0x10
#define CC1101_REG_MDMCFG2  0x12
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
uint8_t cc1101_read_reg(uint8_t addr);
uint8_t cc1101_read_status(uint8_t addr);   // status regs need the burst bit
uint8_t cc1101_strobe(uint8_t strobe);       // returns the status byte

/* Soft reset (SRES strobe + settle). */
void cc1101_reset(void);

/* Program the carrier frequency (Hz). */
void cc1101_set_frequency(uint32_t freq_hz);

/* Current RSSI in dBm (approx; uses the 433 MHz offset). */
int cc1101_get_rssi_dbm(void);

/* Modem state helpers. */
void cc1101_set_rx(void);
void cc1101_set_tx(void);
void cc1101_set_idle(void);

/* Raw level on GDO0 (demodulated OOK data in async mode). */
int cc1101_gdo0_read(void);

/*
 * TODO (not yet implemented - the real work):
 *  - cc1101_load_ook_config(): full register set for async OOK/ASK RX+TX.
 *  - RX capture: attach a GPIO ISR to GDO0, timestamp edges, decode
 *    (RCSwitch-style) or store raw timings.
 *  - TX replay: bit-bang GDO0 (or feed the FIFO) with microsecond timing
 *    (esp_rom_delay_us) inside a critical section pinned to one core.
 *  - De Bruijn brute force, Flipper .sub load/save via rg_storage.
 */
