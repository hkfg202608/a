#include <WiFi.h>
#include <WiFiUdp.h>
#include <driver/i2s.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

// 引脚定义
#define I2S_MIC_BCLK 4
#define I2S_MIC_WS   5
#define I2S_MIC_DIN  6
#define I2S_SPK_BCLK 15
#define I2S_SPK_WS   16
#define I2S_SPK_DOUT 17
#define LED_PIN 13

// WiFi 和 IP 配置
const char* ssid     = "ChinaNet-VhWH";
const char* password = "aewekuzr";
IPAddress termux_ip(192, 168, 1, 2); // 你的手机 IP
const uint16_t UDP_PORT = 8888;

#define SAMPLE_RATE 16000
#define I2S_MIC_NUM I2S_NUM_0
#define I2S_SPK_NUM I2S_NUM_1
#define UDP_HEAD 0x00

WiFiUDP udp;
QueueHandle_t play_queue;
volatile bool is_playing = false;

// 定义带包头的结构体
uint8_t tx_buf[513]; 
int16_t mic_buf[256];
int mic_buf_ptr = 0;

// 队列数据结构
typedef struct {
    uint16_t len;
    uint8_t data[1024];
} audio_packet_t;

i2s_config_t i2s_mic_cfg = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate = SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
    .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 8,
    .dma_buf_len = 256,
    .use_apll = false,
    .tx_desc_auto_clear = false,
    .fixed_mclk = 0
};

i2s_pin_config_t i2s_mic_pins = {
    .bck_io_num = I2S_MIC_BCLK,
    .ws_io_num = I2S_MIC_WS,
    .data_out_num = I2S_PIN_NO_CHANGE,
    .data_in_num = I2S_MIC_DIN
};

i2s_config_t i2s_spk_cfg = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX),
    .sample_rate = SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
    .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 8,
    .dma_buf_len = 256,
    .use_apll = false,
    .tx_desc_auto_clear = true,
    .fixed_mclk = 0
};

i2s_pin_config_t i2s_spk_pins = {
    .bck_io_num = I2S_SPK_BCLK,
    .ws_io_num = I2S_SPK_WS,
    .data_out_num = I2S_SPK_DOUT,
    .data_in_num = I2S_PIN_NO_CHANGE
};void wifi_connect() {
    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, LOW);
    WiFi.begin(ssid, password);
    uint32_t timeout_ms = 0;
    while (WiFi.status() != WL_CONNECTED && timeout_ms < 15000) {
        digitalWrite(LED_PIN, !digitalRead(LED_PIN));
        delay(200);
        timeout_ms += 200;
    }
    if(WiFi.status() == WL_CONNECTED) {
        digitalWrite(LED_PIN, HIGH); // 连上常亮
        udp.begin(UDP_PORT);
    } else {
        digitalWrite(LED_PIN, LOW); // 失败熄灭
    }
}

void task_record(void *arg) {
    i2s_driver_install(I2S_MIC_NUM, &i2s_mic_cfg, 0, NULL);
    i2s_set_pin(I2S_MIC_NUM, &i2s_mic_pins);
    i2s_zero_dma_buffer(I2S_MIC_NUM);
    
    size_t bytes_read;
    int32_t raw_sample;

    for(;;) {
        // 防回音：如果正在播放，直接丢弃麦克风数据，防止录进去喇叭的声音
        if(is_playing) {
            i2s_read(I2S_MIC_NUM, &raw_sample, sizeof(int32_t), &bytes_read, portMAX_DELAY);
            continue; 
        }
        
        i2s_read(I2S_MIC_NUM, &raw_sample, sizeof(int32_t), &bytes_read, portMAX_DELAY);
        if(bytes_read == sizeof(int32_t)) {
            // 取高 16 位作为音频数据
            int16_t pcm16 = raw_sample >> 16;
            mic_buf[mic_buf_ptr++] = pcm16;
            
            // 凑齐 256 个采样点（512字节）发一包
            if(mic_buf_ptr >= 256) {
                tx_buf[0] = UDP_HEAD; // 0x00 包头
                memcpy(&tx_buf[1], mic_buf, 512);
                udp.beginPacket(termux_ip, UDP_PORT);
                udp.write(tx_buf, 513);
                udp.endPacket();
                mic_buf_ptr = 0;
            }
        }
    }
}void task_udp_recv(void *arg) {
    uint8_t rx_buf[1024];
    audio_packet_t pkt;
    
    for(;;) {
        int pkt_len = udp.parsePacket();
        if(pkt_len > 0) {
            int len = udp.read(rx_buf, sizeof(rx_buf));
            if(len > 1 && rx_buf[0] == 0x00) {
                is_playing = true; // 收到数据，标记开始播放
                pkt.len = len - 1;
                memcpy(pkt.data, &rx_buf[1], pkt.len);
                // 扔进队列，满了就丢，绝不阻塞
                xQueueSend(play_queue, &pkt, 0);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void task_play(void *arg) {
    i2s_driver_install(I2S_SPK_NUM, &i2s_spk_cfg, 0, NULL);
    i2s_set_pin(I2S_SPK_NUM, &i2s_spk_pins);
    i2s_zero_dma_buffer(I2S_SPK_NUM);
    
    audio_packet_t pkt;
    size_t written;
    int16_t silence[256] = {0};
    TickType_t last_rx_time = xTaskGetTickCount();

    for(;;) {
        // 如果队列有数据，取出来播放
        if(xQueueReceive(play_queue, &pkt, pdMS_TO_TICKS(10)) == pdPASS) {
            i2s_write(I2S_SPK_NUM, pkt.data, pkt.len, &written, portMAX_DELAY);
            last_rx_time = xTaskGetTickCount(); // 刷新最后接收时间
            is_playing = true;
        } else {
            // 队列空了，判断是否超过 500ms 没收到新数据
            if(is_playing && (xTaskGetTickCount() - last_rx_time > pdMS_TO_TICKS(500))) {
                is_playing = false; // 静音超时，解除回音锁定
            }
            // 播放静音垫片，保持 I2S 时钟运转，防炸麦
            i2s_write(I2S_SPK_NUM, silence, sizeof(silence), &written, portMAX_DELAY);
        }
    }
}

void setup() {
    Serial.begin(115200);
    delay(500);
    wifi_connect();
    
    // 创建队列
    play_queue = xQueueCreate(20, sizeof(audio_packet_t));
    
    // 分配核心：录音放 Core 1，网络和播放放 Core 0
    xTaskCreatePinnedToCore(task_record, "record", 4096, NULL, 5, NULL, 1);
    xTaskCreatePinnedToCore(task_udp_recv, "udp_recv", 4096, NULL, 4, NULL, 0);
    xTaskCreatePinnedToCore(task_play, "play", 4096, NULL, 6, NULL, 0);
}

void loop() {
    vTaskDelay(pdMS_TO_TICKS(1000));
}
