#include "board_audio.h"
#include "board_pins.h"

#include <string.h>

#include "esp_log.h"
#include "esp_check.h"

#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"

static const char* TAG = "BOARD_AUDIO";

static i2s_chan_handle_t g_i2s_tx = nullptr;

static board_audio_config_t g_cfg = {
    .sample_rate = 48000,
    .channels = 1,
    .bits_per_sample = 16,
    .mic_gain_db = 0.0f,
    .speaker_volume = 80,
};

static bool g_initialized = false;
static bool g_muted = false;

static int board_audio_clamp_volume(int volume)
{
    if (volume < 0) return 0;
    if (volume > 100) return 100;
    return volume;
}

static esp_err_t board_audio_init_i2s(void)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    /*
     * Same DMA sizing as board_cardputer_adv: 4 x 120 frames = 10 ms TX buffer
     * at 48 kHz. Keeps press-to-tone latency tight.
     */
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = 120;

    ESP_RETURN_ON_ERROR(
        i2s_new_channel(&chan_cfg, &g_i2s_tx, NULL),
        TAG,
        "i2s_new_channel TX-only failed"
    );

    const uint32_t sample_rate_hz = (uint32_t)g_cfg.sample_rate;

    i2s_std_config_t tx_cfg = {};
    tx_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate_hz);
    tx_cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
        I2S_DATA_BIT_WIDTH_16BIT,
        I2S_SLOT_MODE_MONO
    );
    tx_cfg.gpio_cfg.mclk = BOARD_I2S_MCLK;
    tx_cfg.gpio_cfg.bclk = BOARD_I2S_BCLK;
    tx_cfg.gpio_cfg.ws   = BOARD_I2S_WS;
    tx_cfg.gpio_cfg.dout = BOARD_I2S_DOUT;
    tx_cfg.gpio_cfg.din  = GPIO_NUM_NC;
    tx_cfg.gpio_cfg.invert_flags.mclk_inv = false;
    tx_cfg.gpio_cfg.invert_flags.bclk_inv = false;
    tx_cfg.gpio_cfg.invert_flags.ws_inv   = false;

    ESP_RETURN_ON_ERROR(
        i2s_channel_init_std_mode(g_i2s_tx, &tx_cfg),
        TAG,
        "TX i2s_channel_init_std_mode failed"
    );

    ESP_RETURN_ON_ERROR(
        i2s_channel_enable(g_i2s_tx),
        TAG,
        "i2s_channel_enable failed"
    );

    ESP_LOGI(TAG,
             "I2S TX init OK: BCLK=%d WS=%d DOUT=%d rate=%d",
             BOARD_I2S_BCLK,
             BOARD_I2S_WS,
             BOARD_I2S_DOUT,
             g_cfg.sample_rate);

    return ESP_OK;
}

esp_err_t board_audio_init(const board_audio_config_t* cfg)
{
    if (g_initialized) {
        ESP_LOGW(TAG, "already initialized");
        return ESP_OK;
    }

    if (cfg) {
        g_cfg = *cfg;
    }

    if (g_cfg.sample_rate <= 0) g_cfg.sample_rate = 48000;
    if (g_cfg.channels <= 0) g_cfg.channels = 1;
    if (g_cfg.bits_per_sample <= 0) g_cfg.bits_per_sample = 16;
    g_cfg.speaker_volume = board_audio_clamp_volume(g_cfg.speaker_volume);

    esp_err_t err = board_audio_init_i2s();
    if (err != ESP_OK) {
        board_audio_deinit();
        return err;
    }

    g_initialized = true;
    ESP_LOGI(TAG,
             "NS4168 I2S speaker ready: rate=%d channels=%d bits=%d volume=%d",
             g_cfg.sample_rate,
             g_cfg.channels,
             g_cfg.bits_per_sample,
             g_cfg.speaker_volume);
    return ESP_OK;
}

esp_err_t board_audio_read(int16_t* samples,
                           size_t sample_count,
                           size_t* bytes_read)
{
    (void)samples;
    (void)sample_count;
    if (bytes_read) *bytes_read = 0;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t board_audio_write(const int16_t* samples,
                            size_t sample_count,
                            size_t* bytes_written)
{
    if (bytes_written) *bytes_written = 0;

    if (!g_initialized || !g_i2s_tx) return ESP_ERR_INVALID_STATE;
    if (!samples || sample_count == 0) return ESP_ERR_INVALID_ARG;

    const size_t bytes_to_write = sample_count * sizeof(int16_t);

    if (g_muted || g_cfg.speaker_volume == 0) {
        /* Write silence rather than stopping I2S to avoid underrun clicks. */
        static int16_t silence[240];
        size_t remaining = bytes_to_write;
        while (remaining > 0) {
            size_t chunk = remaining < sizeof(silence) ? remaining : sizeof(silence);
            size_t written = 0;
            i2s_channel_write(g_i2s_tx, silence, chunk, &written, portMAX_DELAY);
            remaining -= chunk;
        }
        if (bytes_written) *bytes_written = bytes_to_write;
        return ESP_OK;
    }

    if (g_cfg.speaker_volume < 100) {
        /*
         * Apply software gain. Use a local stack buffer so we don't modify
         * the caller's samples. Process in 240-sample chunks to stay on stack.
         */
        const int32_t vol = g_cfg.speaker_volume;
        static int16_t scaled[240];
        const int16_t* src = samples;
        size_t remaining = sample_count;
        size_t total_written = 0;

        while (remaining > 0) {
            size_t chunk = remaining < 240 ? remaining : 240;
            for (size_t i = 0; i < chunk; i++) {
                int32_t s = ((int32_t)src[i] * vol) / 100;
                scaled[i] = (int16_t)(s < -32768 ? -32768 : (s > 32767 ? 32767 : s));
            }
            size_t written = 0;
            i2s_channel_write(g_i2s_tx, scaled, chunk * sizeof(int16_t),
                              &written, portMAX_DELAY);
            total_written += written;
            src += chunk;
            remaining -= chunk;
        }
        if (bytes_written) *bytes_written = total_written;
    } else {
        /* Full volume — write directly without scaling. */
        size_t written = 0;
        esp_err_t err = i2s_channel_write(g_i2s_tx, samples, bytes_to_write,
                                          &written, portMAX_DELAY);
        if (bytes_written) *bytes_written = written;
        if (err != ESP_OK) return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t board_audio_set_speaker_volume(int volume)
{
    g_cfg.speaker_volume = board_audio_clamp_volume(volume);
    ESP_LOGI(TAG, "speaker volume set: %d", g_cfg.speaker_volume);
    return ESP_OK;
}

esp_err_t board_audio_set_speaker_mute(bool mute)
{
    g_muted = mute;
    ESP_LOGI(TAG, "speaker mute set: %s", mute ? "on" : "off");
    return ESP_OK;
}

void board_audio_deinit(void)
{
    if (g_i2s_tx) {
        (void)i2s_channel_disable(g_i2s_tx);
        (void)i2s_del_channel(g_i2s_tx);
        g_i2s_tx = nullptr;
    }

    g_initialized = false;
}

bool board_audio_is_initialized(void)
{
    return g_initialized;
}
