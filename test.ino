#include <WiFi.h>
#include <WiFiUdp.h>
#include <driver/i2s.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

#define LED_PIN 13
#define MIC_BCLK 4
#define MIC_WS   5
#define MIC_DIN  6
#define SPK_BCLK 15
#define SPK_WS   16
#define SPK_DOUT 17

#define AUDIO_SR 16000
#define RECV_PORT 8888

const char* ssid = "ChinaNet-VhWH"; 
const char* pass = "aewekuzr";
IPAddress serverIP(192, 168, 1, 2);

WiFiUDP udp;

#define MAX_CHUNK_SIZE 1024
typedef struct {
    uint16_t len;
    uint8_t data[MAX_CHUNK_SIZE];
} audio_chunk_t;

QueueHandle_t playQueue = NULL;
void i2s_init() {
    i2s_config_t rx_cfg = {
        .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
        .sample_rate = AUDIO_SR,
        .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
        .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
        .communication_format = I2S_COMM_FORMAT_I2S,
        .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
        .dma_buf_count = 8,
        .dma_buf_len = 256,
        .use_apll = false
    };
    i2s_pin_config_t rx_pin = {
        .bck_io_num = MIC_BCLK,
        .ws_io_num = MIC_WS,
        .data_out_num = I2S_PIN_NO_CHANGE,
        .data_in_num = MIC_DIN
    };
    i2s_driver_install(I2S_NUM_0, &rx_cfg, 0, NULL);
    i2s_set_pin(I2S_NUM_0, &rx_pin);

    i2s_config_t tx_cfg = {
        .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX),
        .sample_rate = AUDIO_SR,
        .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
        .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
        .communication_format = I2S_COMM_FORMAT_I2S,
        .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
        .dma_buf_count = 8,
        .dma_buf_len = 512,
        .use_apll = false
    };
    i2s_pin_config_t tx_pin = {
        .bck_io_num = SPK_BCLK,
        .ws_io_num = SPK_WS,
        .data_out_num = SPK_DOUT,
        .data_in_num = I2S_PIN_NO_CHANGE
    };
    i2s_driver_install(I2S_NUM_1, &tx_cfg, 0, NULL);
    i2s_set_pin(I2S_NUM_1, &tx_pin);
}

void task_record(void *param) {
    const int chunk_size = 512;
    int32_t raw_buf[chunk_size];
    int16_t pcm_buf[chunk_size];
    size_t bytes_read;

    while (true) {
        if (i2s_read(I2S_NUM_0, raw_buf, sizeof(raw_buf), &bytes_read, portMAX_DELAY) == ESP_OK) {
            if (bytes_read > 0) {
                int samples = bytes_read / 4;
                for (int i = 0; i < samples; i++) {
                    int32_t val = raw_buf[i] >> 11;
                    if (val > 32767) val = 32767;
                    if (val < -32768) val = -32768;
                    pcm_buf[i] = (int16_t)val;
                }
                // 包头0x00：代表音频PCM数据包
                uint8_t header = 0x00;
                udp.beginPacket(serverIP, RECV_PORT);
                udp.write(&header, 1);
                udp.write((uint8_t*)pcm_buf, samples * 2);
                udp.endPacket();
            }
        }
    }
}
void task_udp_recv(void *param) {
    uint8_t temp_buf[2048];
    audio_chunk_t chunk;
    
    while (true) {
        int packetSize = udp.parsePacket();
        if (packetSize > 0) {
            int len = udp.read(temp_buf, sizeof(temp_buf));
            if (len <= 0) continue;
            uint8_t cmd = temp_buf[0];
            uint8_t* payload = temp_buf + 1;
            int payload_len = len - 1;

            if(cmd == 0x00){
                // TTS音频包，送入播放队列
                int sent = 0;
                while (sent < payload_len) {
                    int cpy_len = payload_len - sent;
                    if (cpy_len > MAX_CHUNK_SIZE) cpy_len = MAX_CHUNK_SIZE;
                    
                    chunk.len = cpy_len;
                    memcpy(chunk.data, payload + sent, cpy_len);
                    
                    xQueueSend(playQueue, &chunk, 0);
                    
                    sent += cpy_len;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void task_play(void *param) {
    audio_chunk_t chunk;
    size_t bytes_written;
    int16_t silence[512] = {0};
    
    while (true) {
        if (xQueueReceive(playQueue, &chunk, pdMS_TO_TICKS(10)) == pdPASS) {
            i2s_write(I2S_NUM_1, chunk.data, chunk.len, &bytes_written, portMAX_DELAY);
        } else {
            i2s_write(I2S_NUM_1, silence, sizeof(silence), &bytes_written, portMAX_DELAY);
        }
    }
}

void setup() {
    disableCore0WDT();
    disableCore1WDT();
    
    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, HIGH); // LED上电一直常亮

    WiFi.setSleep(false);
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid, pass);
    
    int retry_count = 0;
    while (WiFi.status() != WL_CONNECTED && retry_count < 75) {
        digitalWrite(LED_PIN, HIGH);
        delay(200);
        digitalWrite(LED_PIN, HIGH);
        delay(200);
        retry_count++;
    }
    
    i2s_init();
    udp.begin(RECV_PORT);
    
    playQueue = xQueueCreate(20, sizeof(audio_chunk_t));
    
    xTaskCreatePinnedToCore(task_record, "Record", 8192, NULL, 5, NULL, 1);
    xTaskCreatePinnedToCore(task_udp_recv, "UdpRecv", 8192, NULL, 4, NULL, 0);
    xTaskCreatePinnedToCore(task_play, "Play", 8192, NULL, 3, NULL, 0);
}

void loop() {
    vTaskDelay(pdMS_TO_TICKS(1000));
}
