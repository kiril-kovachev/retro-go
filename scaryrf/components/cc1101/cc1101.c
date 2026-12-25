/*
 * CC1101 driver - async OOK receive + replay (bit-bang). See cc1101.h for the API.
 */
#include "cc1101.h"

#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <driver/gpio.h>
#include <esp_rom_sys.h>
#include <esp_timer.h>
#include <esp_attr.h>
#include <rg_system.h>

// CC1101 SPI header byte bits
#define CC1101_WRITE   0x00
#define CC1101_READ    0x80
#define CC1101_BURST   0x40

static spi_device_handle_t s_spi;
static bool s_initialized = false;

// --- low level SPI ---------------------------------------------------------

// One header byte + one data byte, full-duplex. Returns the data byte read.
static uint8_t cc1101_xfer(uint8_t header, uint8_t data)
{
    uint8_t tx[2] = {header, data};
    uint8_t rx[2] = {0, 0};
    spi_transaction_t t = {
        .length = 16,       // bits
        .tx_buffer = tx,
        .rx_buffer = rx,
    };
    esp_err_t err = spi_device_polling_transmit(s_spi, &t);
    if (err != ESP_OK)
        RG_LOGE("CC1101 SPI xfer failed: %s", esp_err_to_name(err));
    return rx[1];
}

void cc1101_write_reg(uint8_t addr, uint8_t value)
{
    cc1101_xfer((addr & 0x3F) | CC1101_WRITE, value);
}

void cc1101_write_burst(uint8_t addr, const uint8_t *data, int len)
{
    if (len <= 0 || len > 63)
        return;
    uint8_t tx[64];
    tx[0] = (addr & 0x3F) | CC1101_WRITE | CC1101_BURST;
    memcpy(&tx[1], data, len);
    spi_transaction_t t = {
        .length = (size_t)(len + 1) * 8,
        .tx_buffer = tx,
        .rx_buffer = NULL,
    };
    if (spi_device_polling_transmit(s_spi, &t) != ESP_OK)
        RG_LOGE("CC1101 burst write failed");
}

uint8_t cc1101_read_reg(uint8_t addr)
{
    return cc1101_xfer((addr & 0x3F) | CC1101_READ, 0x00);
}

// Status registers (0x30-0x3D) alias the command strobes, so they must be read
// with the burst bit set (CC1101 silicon erratum).
uint8_t cc1101_read_status(uint8_t addr)
{
    return cc1101_xfer((addr & 0x3F) | CC1101_READ | CC1101_BURST, 0x00);
}

uint8_t cc1101_strobe(uint8_t strobe)
{
    uint8_t tx = strobe & 0x3F;
    uint8_t rx = 0;
    spi_transaction_t t = {
        .length = 8,
        .tx_buffer = &tx,
        .rx_buffer = &rx,
    };
    if (spi_device_polling_transmit(s_spi, &t) != ESP_OK)
        RG_LOGE("CC1101 strobe failed");
    return rx; // status byte
}

// --- chip control ----------------------------------------------------------

void cc1101_reset(void)
{
    cc1101_strobe(CC1101_STROBE_SRES);
    // Datasheet: allow the chip to settle after a reset.
    esp_rom_delay_us(1000);
}

bool cc1101_present(void)
{
    uint8_t version = cc1101_read_status(CC1101_STATUS_VERSION);
    uint8_t partnum = cc1101_read_status(CC1101_STATUS_PARTNUM);
    RG_LOGI("CC1101 PARTNUM=0x%02X VERSION=0x%02X", partnum, version);
    // PARTNUM is 0x00 on a CC1101; VERSION is typically 0x14 (also seen: 0x04/0x17).
    // Treat 0x00/0xFF version as "no chip / bus floating".
    return (version != 0x00 && version != 0xFF);
}

void cc1101_set_frequency(uint32_t freq_hz)
{
    // FREQ = freq * 2^16 / Fxosc
    uint64_t freq_word = ((uint64_t)freq_hz << 16) / CC1101_XOSC_HZ;
    cc1101_write_reg(CC1101_REG_FREQ2, (uint8_t)((freq_word >> 16) & 0xFF));
    cc1101_write_reg(CC1101_REG_FREQ1, (uint8_t)((freq_word >> 8) & 0xFF));
    cc1101_write_reg(CC1101_REG_FREQ0, (uint8_t)(freq_word & 0xFF));
    RG_LOGI("CC1101 freq set to %lu Hz (word=0x%06X)", (unsigned long)freq_hz,
            (unsigned)(freq_word & 0xFFFFFF));
}

// Transparent asynchronous OOK/ASK profile. These are a widely-used ASK/OOK
// baseline (SmartRF-Studio style); expect to fine-tune RX bandwidth / AGC /
// data rate for a specific module and antenna.
void cc1101_load_ook_config(uint32_t freq_hz)
{
    cc1101_set_idle();

    cc1101_write_reg(CC1101_REG_IOCFG2,   0x2E);  // GDO2 tri-state (unused)
    cc1101_write_reg(CC1101_REG_IOCFG0,   0x0D);  // GDO0 = async serial data (RX out / TX in)
    cc1101_write_reg(CC1101_REG_FIFOTHR,  0x47);
    cc1101_write_reg(CC1101_REG_PKTCTRL0, 0x30);  // async serial, no CRC, no packet handling
    cc1101_write_reg(CC1101_REG_FSCTRL1,  0x06);
    cc1101_write_reg(CC1101_REG_FSCTRL0,  0x00);

    cc1101_write_reg(CC1101_REG_MDMCFG4,  0xF5);  // RX filter BW + data-rate exponent
    cc1101_write_reg(CC1101_REG_MDMCFG3,  0x83);  // data-rate mantissa (~4.8 kBaud)
    cc1101_write_reg(CC1101_REG_MDMCFG2,  0x30);  // ASK/OOK, no manchester, no sync
    cc1101_write_reg(CC1101_REG_MDMCFG1,  0x22);
    cc1101_write_reg(CC1101_REG_MDMCFG0,  0xF8);
    cc1101_write_reg(CC1101_REG_DEVIATN,  0x15);  // unused for OOK

    cc1101_write_reg(CC1101_REG_MCSM0,    0x18);  // auto-calibrate IDLE->RX/TX
    cc1101_write_reg(CC1101_REG_FOCCFG,   0x16);

    // AGC tuned for OOK so "off" periods read as a clean low.
    cc1101_write_reg(CC1101_REG_AGCCTRL2, 0x07);
    cc1101_write_reg(CC1101_REG_AGCCTRL1, 0x00);
    cc1101_write_reg(CC1101_REG_AGCCTRL0, 0x91);

    cc1101_write_reg(CC1101_REG_WORCTRL,  0xFB);
    cc1101_write_reg(CC1101_REG_FREND1,   0x56);
    cc1101_write_reg(CC1101_REG_FREND0,   0x11);  // PA_POWER index 1 -> use PATABLE[0/1]

    cc1101_write_reg(CC1101_REG_FSCAL3,   0xE9);
    cc1101_write_reg(CC1101_REG_FSCAL2,   0x2A);
    cc1101_write_reg(CC1101_REG_FSCAL1,   0x00);
    cc1101_write_reg(CC1101_REG_FSCAL0,   0x1F);

    cc1101_write_reg(CC1101_REG_TEST2,    0x81);
    cc1101_write_reg(CC1101_REG_TEST1,    0x35);
    cc1101_write_reg(CC1101_REG_TEST0,    0x09);

    // OOK power table: index 0 = carrier off, index 1 = carrier on.
    uint8_t patable[2] = {0x00, 0xC0};
    cc1101_write_burst(CC1101_REG_PATABLE, patable, 2);

    cc1101_set_frequency(freq_hz);
    cc1101_set_idle();
}

int cc1101_get_rssi_dbm(void)
{
    uint8_t raw = cc1101_read_status(CC1101_STATUS_RSSI);
    int rssi = (raw >= 128) ? (raw - 256) : raw;
    // RSSI_offset is ~74 dB at 433 MHz for the default settings.
    return (rssi / 2) - 74;
}

void cc1101_set_rx(void)   { cc1101_strobe(CC1101_STROBE_SRX); }
void cc1101_set_tx(void)   { cc1101_strobe(CC1101_STROBE_STX); }
void cc1101_set_idle(void) { cc1101_strobe(CC1101_STROBE_SIDLE); }

int cc1101_gdo0_read(void)
{
    return gpio_get_level(CC1101_PIN_GDO0);
}

// --- OOK receive (edge timing capture on GDO0) -----------------------------

static volatile int32_t s_cap_buf[CC1101_MAX_TIMINGS];
static volatile int      s_cap_count;
static volatile int64_t  s_cap_last_us;
static volatile bool     s_cap_started;
static bool              s_isr_service_installed = false;

static void IRAM_ATTR gdo0_isr(void *arg)
{
    int64_t now = esp_timer_get_time();
    int level = gpio_get_level(CC1101_PIN_GDO0); // level AFTER this edge

    if (!s_cap_started)
    {
        s_cap_started = true;
        s_cap_last_us = now;
        return; // skip the first edge; its prior duration is unknown
    }

    int32_t dur = (int32_t)(now - s_cap_last_us);
    s_cap_last_us = now;

    if (s_cap_count < CC1101_MAX_TIMINGS)
    {
        // The interval that just ended was held at !level.
        // Encode carrier-on (high) as +dur, carrier-off (low) as -dur.
        s_cap_buf[s_cap_count++] = level ? -dur : dur;
    }
}

int cc1101_ook_receive(int32_t *timings, int max, int timeout_ms)
{
    if (!timings || max <= 0)
        return 0;

    // GDO0 is an input driven by the CC1101 in RX (demodulated data).
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT);
    gpio_set_intr_type(CC1101_PIN_GDO0, GPIO_INTR_ANYEDGE);

    s_cap_count = 0;
    s_cap_started = false;
    s_cap_last_us = 0;

    cc1101_set_idle();
    cc1101_strobe(CC1101_STROBE_SFRX);
    cc1101_set_rx();

    if (!s_isr_service_installed)
    {
        // Returns ESP_ERR_INVALID_STATE if retro-go already installed it - fine.
        gpio_install_isr_service(0);
        s_isr_service_installed = true;
    }
    gpio_isr_handler_add(CC1101_PIN_GDO0, gdo0_isr, NULL);

    const int64_t GAP_US = 8000; // idle gap (us) that terminates a frame
    const int MIN_EDGES = 16;    // ignore short noise bursts
    int64_t start = esp_timer_get_time();

    while (1)
    {
        int64_t now = esp_timer_get_time();
        if ((now - start) > (int64_t)timeout_ms * 1000)
            break; // overall timeout (no / partial signal)
        if (s_cap_started && (now - s_cap_last_us) > GAP_US && s_cap_count >= MIN_EDGES)
            break; // a full frame followed by silence
        if (s_cap_count >= CC1101_MAX_TIMINGS)
            break;
        rg_task_delay(2);
    }

    gpio_isr_handler_remove(CC1101_PIN_GDO0);
    gpio_set_intr_type(CC1101_PIN_GDO0, GPIO_INTR_DISABLE);
    cc1101_set_idle();

    int n = s_cap_count;
    if (n > max)
        n = max;
    for (int i = 0; i < n; i++)
        timings[i] = s_cap_buf[i];

    RG_LOGI("CC1101 captured %d edges", n);
    return n;
}

// --- OOK transmit (bit-bang replay on GDO0) --------------------------------

void cc1101_ook_transmit(const int32_t *timings, int count, int repeats, int gap_us)
{
    if (!timings || count <= 0)
        return;
    if (repeats < 1)
        repeats = 1;

    // In async TX the MCU drives GDO0 and the CC1101 keys the carrier on/off.
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_OUTPUT);
    gpio_set_level(CC1101_PIN_GDO0, 0);

    cc1101_set_idle();
    cc1101_strobe(CC1101_STROBE_SFTX);
    cc1101_set_tx();
    esp_rom_delay_us(500); // let the PLL/PA settle before keying

    // Interrupts stay enabled (matching the reference firmware). esp_rom_delay_us
    // busy-waits; the occasional scheduler tick adds small jitter that OOK
    // fixed-code receivers tolerate.
    for (int r = 0; r < repeats; r++)
    {
        for (int i = 0; i < count; i++)
        {
            int32_t t = timings[i];
            gpio_set_level(CC1101_PIN_GDO0, t > 0 ? 1 : 0);
            esp_rom_delay_us((uint32_t)(t > 0 ? t : -t));
        }
        gpio_set_level(CC1101_PIN_GDO0, 0);
        if (gap_us > 0)
            esp_rom_delay_us((uint32_t)gap_us);
    }

    cc1101_set_idle();
    // Hand GDO0 back to the chip for the next RX.
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT);
}

void cc1101_ook_transmit_bits(const uint8_t *bits, int nbits, int te_us)
{
    if (!bits || nbits <= 0 || te_us <= 0)
        return;

    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_OUTPUT);
    gpio_set_level(CC1101_PIN_GDO0, 0);

    cc1101_set_idle();
    cc1101_strobe(CC1101_STROBE_SFTX);
    cc1101_set_tx();
    esp_rom_delay_us(500);

    for (int i = 0; i < nbits; i++)
    {
        gpio_set_level(CC1101_PIN_GDO0, bits[i] ? 1 : 0);
        esp_rom_delay_us((uint32_t)te_us);
    }
    gpio_set_level(CC1101_PIN_GDO0, 0);

    cc1101_set_idle();
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT);
}

// --- init ------------------------------------------------------------------

esp_err_t cc1101_init(void)
{
    if (s_initialized)
        return ESP_OK;

    // GDO lines as inputs (GDO0 carries demodulated data in async RX mode).
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << CC1101_PIN_GDO0) | (1ULL << CC1101_PIN_GDO2),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);

    spi_bus_config_t buscfg = {
        .sclk_io_num = CC1101_PIN_SCK,
        .mosi_io_num = CC1101_PIN_MOSI,
        .miso_io_num = CC1101_PIN_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 64,
    };
    esp_err_t err = spi_bus_initialize(CC1101_SPI_HOST, &buscfg, SPI_DMA_DISABLED);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) // INVALID_STATE = already init
    {
        RG_LOGE("CC1101 spi_bus_initialize failed: %s", esp_err_to_name(err));
        return err;
    }

    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = CC1101_SPI_CLOCK_HZ,
        .mode = 0,                       // CPOL=0, CPHA=0
        .spics_io_num = CC1101_PIN_CS,
        .queue_size = 1,
        // TODO: CC1101 wants MISO (SO) to go low after CS before access
        // (CHIP_RDY). The esp spi_master toggles CS per transaction, so this
        // handshake is skipped here; a short settle delay is used instead.
    };
    err = spi_bus_add_device(CC1101_SPI_HOST, &devcfg, &s_spi);
    if (err != ESP_OK)
    {
        RG_LOGE("CC1101 spi_bus_add_device failed: %s", esp_err_to_name(err));
        return err;
    }

    s_initialized = true;

    cc1101_reset();

    if (!cc1101_present())
        RG_LOGW("CC1101 not detected - is a module plugged into the C1101 header?");

    // Bring up the OOK profile at 433 MHz so RSSI/receive work out of the box.
    cc1101_load_ook_config(CC1101_FREQ_433MHZ);

    return ESP_OK;
}
