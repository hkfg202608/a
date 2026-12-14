#include <WiFi.h>
#include <WiFiUdp.h>
#include <driver/i2s.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>
#include <U8g2_for_Adafruit_GFX.h>

/* ---------- 引脚 ---------- */
#define I2S_MIC_BCLK 4
#define I2S_MIC_WS   5
#define I2S_MIC_DIN  6
#define I2S_SPK_BCLK 15
#define I2S_SPK_WS   16
#define I2S_SPK_DOUT 17
#define LED_PIN      13

/* ---------- 屏幕引脚 ---------- */
#define TFT_CS    8
#define TFT_RST   10
#define TFT_DC    9
#define TFT_MOSI  11
#define TFT_SCLK  12

/* ---------- 网络 ---------- */
const char* ssid     = "ChinaNet-VhWH";
const char* password = "aewekuzr";
IPAddress   termux_ip(192, 168, 1, 2);
const uint16_t UDP_PORT = 8888;

/* ---------- 音频参数 ---------- */
#define SAMPLE_RATE     16000
#define I2S_MIC_NUM     I2S_NUM_0
#define I2S_SPK_NUM     I2S_NUM_1
#define UDP_HEAD        0x00
#define UDP_STATUS      0x01
#define UDP_TEXT        0x02

#define MIC_CHUNK       256
#define MIC_SHIFT       11
#define PLAY_QUEUE_LEN  6
#define PLAY_IDLE_MS    300
#define PKT_MAX         1024

/* ---------- I2S 配置 ---------- */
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
};

/* ---------- 全局对象 ---------- */
typedef struct {
    uint16_t len;
    uint8_t  data[PKT_MAX];
} audio_packet_t;

WiFiUDP           udp;
SemaphoreHandle_t udp_mutex     = NULL;
SemaphoreHandle_t playing_mutex = NULL;
SemaphoreHandle_t screen_mutex  = NULL;
QueueHandle_t     play_queue    = NULL;
bool              is_playing    = false;

uint8_t tx_buf[1 + MIC_CHUNK * 2];
int16_t mic_buf[MIC_CHUNK];
int     mic_buf_ptr = 0;

Adafruit_ST7735 tft = Adafruit_ST7735(TFT_CS, TFT_DC, TFT_MOSI, TFT_SCLK, TFT_RST);
U8G2_FOR_ADAFRUIT_GFX u8g2;
String screen_status = "待机中";
String screen_text   = "";
bool   screen_update = true;
/* ---------- UDP 线程安全封装 ---------- */
static int udp_receive(uint8_t* buf, size_t maxlen) {
    int len = 0;
    if (xSemaphoreTake(udp_mutex, pdMS_TO_TICKS(50)) != pdTRUE) return 0;
    if (udp.parsePacket() > 0) {
        len = udp.read(buf, maxlen);
        if (len < 0) len = 0;
    }
    xSemaphoreGive(udp_mutex);
    return len;
}

static bool udp_send(const uint8_t* buf, size_t len) {
    bool ok = false;
    if (xSemaphoreTake(udp_mutex, pdMS_TO_TICKS(50)) != pdTRUE) return false;
    if (udp.beginPacket(termux_ip, UDP_PORT) == 1) {
        udp.write(buf, len);
        ok = (udp.endPacket() == 1);
    }
    xSemaphoreGive(udp_mutex);
    return ok;
}

static bool check_is_playing() {
    bool p;
    xSemaphoreTake(playing_mutex, portMAX_DELAY);
    p = is_playing;
    xSemaphoreGive(playing_mutex);
    return p;
}

static void set_playing(bool v) {
    xSemaphoreTake(playing_mutex, portMAX_DELAY);
    is_playing = v;
    xSemaphoreGive(playing_mutex);
}

/* ---------- WiFi ---------- */
static void wifi_bind_udp() {
    if (xSemaphoreTake(udp_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
        udp.stop();
        udp.begin(UDP_PORT);
        xSemaphoreGive(udp_mutex);
    }
}

void wifi_connect(uint32_t timeout_ms) {
    WiFi.disconnect(true);
    delay(100);
    WiFi.begin(ssid, password);
    uint32_t waited = 0;
    while (WiFi.status() != WL_CONNECTED && waited < timeout_ms) {
        digitalWrite(LED_PIN, !digitalRead(LED_PIN));
        delay(200);
        waited += 200;
    }
}

void wifi_ensure() {
    if (WiFi.status() == WL_CONNECTED) {
        digitalWrite(LED_PIN, HIGH);
        return;
    }
    digitalWrite(LED_PIN, LOW);
    Serial.println("[WiFi] 断开，重连中...");
    wifi_connect(10000);
    if (WiFi.status() == WL_CONNECTED) {
        wifi_bind_udp();
        digitalWrite(LED_PIN, HIGH);
        Serial.printf("[WiFi] 已连接 IP=%s\n", WiFi.localIP().toString().c_str());
    }
}

/* ---------- 屏幕任务 ---------- */
void task_screen(void* arg) {
    tft.initR(INITR_BLACKTAB);
    tft.setRotation(1);
    tft.fillScreen(ST77XX_BLACK);
    u8g2.begin(tft);
    u8g2.setFont(u8g2_font_wqy12_t_gb2312b);

    for (;;) {
        String st, tx;
        bool need = false;

        xSemaphoreTake(screen_mutex, portMAX_DELAY);
        if (screen_update) {
            st = screen_status;
            tx = screen_text;
            screen_update = false;
            need = true;
        }
        xSemaphoreGive(screen_mutex);

        if (need) {
            tft.fillScreen(ST77XX_BLACK);
            u8g2.setForegroundColor(ST77XX_YELLOW);
            int w = u8g2.getUTF8Width(st.c_str());
            u8g2.setCursor((160 - w) / 2, 28);
            u8g2.print(st);

            u8g2.setForegroundColor(ST77XX_WHITE);
            int y = 52;
            int start = 0;
            while (start < (int)tx.length() && y < 125) {
                int nl = tx.indexOf('\n', start);
                String line = (nl < 0) ? tx.substring(start) : tx.substring(start, nl);
                u8g2.setCursor(4, y);
                u8g2.print(line);
                y += 15;
                if (nl < 0) break;
                start = nl + 1;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

/* ---------- 录音 -> UDP ---------- */
void task_record(void* arg) {
    int32_t raw[MIC_CHUNK];
    size_t  bytes_read = 0;

    for (;;) {
        if (i2s_read(I2S_MIC_NUM, raw, sizeof(raw), &bytes_read, pdMS_TO_TICKS(100)) != ESP_OK || bytes_read == 0) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }

        if (check_is_playing()) {
            mic_buf_ptr = 0;
            continue;
        }

        const int samples = bytes_read / sizeof(int32_t);
        for (int i = 0; i < samples; ++i) {
            int32_t v = raw[i] >> MIC_SHIFT;
            if (v >  32767) v =  32767;
            if (v < -32768) v = -32768;
            mic_buf[mic_buf_ptr++] = (int16_t)v;

            if (mic_buf_ptr >= MIC_CHUNK) {
                tx_buf[0] = UDP_HEAD;
                memcpy(&tx_buf[1], mic_buf, sizeof(mic_buf));
                if (WiFi.status() == WL_CONNECTED)
                    udp_send(tx_buf, sizeof(tx_buf));
                mic_buf_ptr = 0;
            }
        }
    }
}
/* ---------- UDP -> 播放队列 / 屏幕 ---------- */
void task_udp_recv(void* arg) {
    static uint8_t rx_buf[PKT_MAX];
    static char    tmp_str[PKT_MAX + 1];
    audio_packet_t pkt;

    for (;;) {
        for (int n = 0; n < 4; ++n) {
            int len = udp_receive(rx_buf, sizeof(rx_buf));
            if (len <= 0) break;

            uint8_t cmd = rx_buf[0];
            int payload = len - 1;
            if (payload > PKT_MAX) payload = PKT_MAX;

            if (cmd == UDP_HEAD) {
                pkt.len = (uint16_t)payload;
                memcpy(pkt.data, &rx_buf[1], payload);
                if (xQueueSend(play_queue, &pkt, 0) == pdTRUE)
                    set_playing(true);
            } else if (cmd == UDP_STATUS || cmd == UDP_TEXT) {
                memcpy(tmp_str, &rx_buf[1], payload);
                tmp_str[payload] = '\0';

                xSemaphoreTake(screen_mutex, portMAX_DELAY);
                if (cmd == UDP_STATUS)
                    screen_status = String(tmp_str);
                else
                    screen_text = String(tmp_str);
                screen_update = true;
                xSemaphoreGive(screen_mutex);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

/* ---------- 播放任务 ---------- */
void task_play(void* arg) {
    audio_packet_t pkt;
    size_t written = 0;
    TickType_t last_rx = xTaskGetTickCount();
    int16_t silence[256] = {0};

    for (;;) {
        if (xQueueReceive(play_queue, &pkt, pdMS_TO_TICKS(20)) == pdPASS) {
            if (pkt.len > 0) {
                i2s_write(I2S_SPK_NUM, pkt.data, pkt.len, &written, pdMS_TO_TICKS(500));
            }
            last_rx = xTaskGetTickCount();
        } else {
            i2s_write(I2S_SPK_NUM, silence, sizeof(silence), &written, pdMS_TO_TICKS(500));
            if (check_is_playing() && (xTaskGetTickCount() - last_rx) > pdMS_TO_TICKS(PLAY_IDLE_MS)) {
                set_playing(false);
            }
        }
    }
}

/* ---------- setup / loop ---------- */
void setup() {
    Serial.begin(115200);
    delay(300);
    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, LOW);

    udp_mutex     = xSemaphoreCreateMutex();
    playing_mutex = xSemaphoreCreateMutex();
    screen_mutex  = xSemaphoreCreateMutex();
    play_queue    = xQueueCreate(PLAY_QUEUE_LEN, sizeof(audio_packet_t));

    if (!udp_mutex || !playing_mutex || !screen_mutex || !play_queue) {
        Serial.println("[FATAL] FreeRTOS 对象创建失败");
        while (true) delay(1000);
    }

    if (i2s_driver_install(I2S_MIC_NUM, &i2s_mic_cfg, 0, NULL) != ESP_OK)
        Serial.println("[I2S] MIC install 失败");
    i2s_set_pin(I2S_MIC_NUM, &i2s_mic_pins);
    i2s_zero_dma_buffer(I2S_MIC_NUM);

    if (i2s_driver_install(I2S_SPK_NUM, &i2s_spk_cfg, 0, NULL) != ESP_OK)
        Serial.println("[I2S] SPK install 失败");
    i2s_set_pin(I2S_SPK_NUM, &i2s_spk_pins);
    i2s_zero_dma_buffer(I2S_SPK_NUM);

    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    wifi_connect(15000);

    if (WiFi.status() == WL_CONNECTED) {
        wifi_bind_udp();
        digitalWrite(LED_PIN, HIGH);
        Serial.printf("[WiFi] 已连接 IP=%s\n", WiFi.localIP().toString().c_str());
    } else {
        Serial.println("[WiFi] 首次连接失败，loop 中会继续重连");
    }

    xTaskCreatePinnedToCore(task_screen,   "screen",   10240, NULL, 1, NULL, 0);
    xTaskCreatePinnedToCore(task_record,   "record",   4096,  NULL, 5, NULL, 1);
    xTaskCreatePinnedToCore(task_udp_recv, "udp_recv", 6144,  NULL, 4, NULL, 0);
    xTaskCreatePinnedToCore(task_play,     "play",     6144,  NULL, 6, NULL, 0);
}

void loop() {
    static uint32_t last = 0;
    if (millis() - last >= 2000) {
        last = millis();
        wifi_ensure();
    }
    vTaskDelay(pdMS_TO_TICKS(500));
}
