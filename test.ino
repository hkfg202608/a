#include <driver/i2s.h>
#include <math.h>

#define SPK_BCLK 15
#define SPK_WS   16
#define SPK_DOUT 17

#define AUDIO_SR 16000
#define PI 3.14159265

void setup() {
    i2s_config_t tx_cfg = {
        .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX),
        .sample_rate = AUDIO_SR,
        .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
        .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
        .communication_format = I2S_COMM_FORMAT_I2S,
        .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
        .dma_buf_count = 8,
        .dma_buf_len = 512,
        .use_apll = false,
        .tx_desc_auto_clear = true,
        .fixed_mclk = 0
    };

    i2s_pin_config_t tx_pin = {
        .bck_io_num = SPK_BCLK,
        .ws_io_num = SPK_WS,
        .data_out_num = SPK_DOUT,
        .data_in_num = I2S_PIN_NO_CHANGE
    };

    i2s_driver_install(I2S_NUM_1, &tx_cfg, 0, NULL);
    i2s_set_pin(I2S_NUM_1, &tx_pin);
    i2s_zero_dma_buffer(I2S_NUM_1);
}

void loop() {
    int16_t pcm_buf[512];
    size_t bytes_written;

    for (int i = 0; i < 512; i += 2) {
        static float phase = 0.0;
        int16_t val = (int16_t)(sin(phase) * 8000);
        pcm_buf[i]     = val;
        pcm_buf[i + 1] = val;
        phase += 2.0 * PI * 1000.0 / AUDIO_SR;
        if (phase >= 2.0 * PI) phase -= 2.0 * PI;
    }

    i2s_write(I2S_NUM_1, pcm_buf, sizeof(pcm_buf), &bytes_written, portMAX_DELAY);
}
