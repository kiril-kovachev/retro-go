/*
 * CC1101 driver (scaffold) - see cc1101.h for scope and TODOs.
 */
#include "cc1101.h"

#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <driver/gpio.h>
#include <esp_rom_sys.h>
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

// --- init ------------------------------------------------------------------

esp_err_t cc1101_init(void)
{
    if (s_initialized)
        return ESP_OK;

    // GDO lines as inputs (GDO0 carries demodulated data in async OOK mode).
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

    // Sensible default so RSSI/frequency reads are meaningful out of the box.
    cc1101_set_idle();
    cc1101_set_frequency(CC1101_FREQ_433MHZ);

    // TODO: cc1101_load_ook_config() - full modem register set for async OOK.

    return ESP_OK;
}
