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
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <time.h>
#include "anim_data.h"
#include <string.h>

#define I2S_MIC_BCLK 4
#define I2S_MIC_WS   5
#define I2S_MIC_DIN  6
#define I2S_SPK_BCLK 15
#define I2S_SPK_WS   16
#define I2S_SPK_DOUT 17
#define LED_PIN      13

#define TFT_CS   8
#define TFT_RST  10
#define TFT_DC   9
#define TFT_MOSI 11
#define TFT_SCLK 12

#define BTN_K1_PIN 7
#define BTN_K2_PIN 14
#define BTN_K4_PIN 21

const char* ssid = "ChinaNet-VhWH";
const char* password = "aewekuzr";
IPAddress termux_ip(192, 168, 1, 2);
const uint16_t UDP_PORT = 8888;

#define SAMPLE_RATE 16000
#define I2S_MIC_NUM I2S_NUM_0
#define I2S_SPK_NUM I2S_NUM_1
#define UDP_HEAD   0x00
#define UDP_STATUS 0x01
#define UDP_TEXT   0x02

#define MIC_CHUNK 256
#define MIC_SHIFT 11
#define PLAY_QUEUE_LEN 24
#define PLAY_IDLE_MS 300
#define PKT_MAX 1024
#define UDP_RX_MAX (1 + MIC_CHUNK * 2)
#define MAX_MONO_SAMPLES (UDP_RX_MAX / 2)

#define ANIM_X 2
#define ANIM_Y 4
#define ANIM_INTERVAL_MS 140
#define RIGHT_X 84
#define WEATHER_URL "http://t.weather.sojson.com/api/weather/city/101280301"

static i2s_config_t i2s_mic_cfg = {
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

static i2s_pin_config_t i2s_mic_pins = {
  .bck_io_num = I2S_MIC_BCLK,
  .ws_io_num = I2S_MIC_WS,
  .data_out_num = I2S_PIN_NO_CHANGE,
  .data_in_num = I2S_MIC_DIN
};

static i2s_config_t i2s_spk_cfg = {
  .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX),
  .sample_rate = SAMPLE_RATE,
  .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
  .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
  .communication_format = I2S_COMM_FORMAT_STAND_I2S,
  .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
  .dma_buf_count = 16,
  .dma_buf_len = 512,
  .use_apll = false,
  .tx_desc_auto_clear = true,
  .fixed_mclk = 0
};

static i2s_pin_config_t i2s_spk_pins = {
  .bck_io_num = I2S_SPK_BCLK,
  .ws_io_num = I2S_SPK_WS,
  .data_out_num = I2S_SPK_DOUT,
  .data_in_num = I2S_PIN_NO_CHANGE
};
typedef struct {
  uint16_t len;
  uint8_t data[UDP_RX_MAX];
} audio_packet_t;

WiFiUDP udp;
SemaphoreHandle_t udp_mutex = NULL;
SemaphoreHandle_t playing_mutex = NULL;
SemaphoreHandle_t screen_mutex = NULL;
QueueHandle_t play_queue = NULL;
bool is_playing = false;

uint8_t tx_buf[1 + MIC_CHUNK * 2];
int16_t mic_buf[MIC_CHUNK];
int mic_buf_ptr = 0;

Adafruit_ST7735 tft(TFT_CS, TFT_DC, TFT_MOSI, TFT_SCLK, TFT_RST);
U8G2_FOR_ADAFRUIT_GFX u8g2;
String screen_status = "待机中";
String screen_text = "请说话...";
String weather_text = "按K4获取天气";
bool screen_update = true;
volatile bool show_weather = false;
volatile bool weather_refresh = false;

bool is_standby = true;
int standby_idx = 0;
int cur_anim = 0;
uint16_t cur_frame = 0;
String last_st = "";
String last_txt = "";
String last_wea = "";
bool last_show_wea = false;

struct AnimDef {
  const uint16_t* data;
  uint16_t frames;
};

const AnimDef anims[] = {
  {anim_kaixin, anim_kaixin_frames},
  {anim_haixiu, anim_haixiu_frames},
  {anim_wuliao, anim_wuliao_frames},
  {anim_wuliao1, anim_wuliao1_frames},
  {anim_shengqi, anim_shengqi_frames},
  {anim_shengqi1, anim_shengqi1_frames},
  {anim_jiaoao, anim_jiaoao_frames},
  {anim_aojiao, anim_aojiao_frames},
  {anim_bixin, anim_bixin_frames}
};
#define ANIM_COUNT (sizeof(anims) / sizeof(anims[0]))
static const int standby_list[] = {0, 1, 2, 4, 5, 7};
#define STANDBY_COUNT (sizeof(standby_list) / sizeof(standby_list[0]))

static bool udp_send(const uint8_t* buf, size_t len) {
  if (xSemaphoreTake(udp_mutex, pdMS_TO_TICKS(50)) != pdTRUE) return false;
  bool ok = false;
  if (udp.beginPacket(termux_ip, UDP_PORT) == 1) {
    size_t written = udp.write(buf, len);
    ok = (written == len) && (udp.endPacket() == 1);
  }
  xSemaphoreGive(udp_mutex);
  return ok;
}

static int udp_receive(uint8_t* buf, size_t maxlen) {
  if (xSemaphoreTake(udp_mutex, pdMS_TO_TICKS(50)) != pdTRUE) return 0;
  int len = 0;
  int packet_len = udp.parsePacket();
  if (packet_len > 0) {
    if ((size_t)packet_len <= maxlen) {
      len = udp.read(buf, maxlen);
      if (len < 0) len = 0;
    } else {
      uint8_t discard[32];
      while (udp.available()) udp.read(discard, sizeof(discard));
    }
  }
  xSemaphoreGive(udp_mutex);
  return len;
}

static bool check_is_playing() {
  xSemaphoreTake(playing_mutex, portMAX_DELAY);
  bool value = is_playing;
  xSemaphoreGive(playing_mutex);
  return value;
}

static void set_playing(bool value) {
  xSemaphoreTake(playing_mutex, portMAX_DELAY);
  is_playing = value;
  xSemaphoreGive(playing_mutex);
}
static void wifi_bind_udp() {
  if (xSemaphoreTake(udp_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
    udp.stop();
    udp.begin(UDP_PORT);
    xSemaphoreGive(udp_mutex);
  }
}

void wifi_connect(uint32_t timeout_ms) {
  if (udp_mutex) {
    if (xSemaphoreTake(udp_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
      udp.stop();
      xSemaphoreGive(udp_mutex);
    }
  }
  WiFi.disconnect(true);
  delay(100);
  WiFi.begin(ssid, password);
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < timeout_ms) {
    digitalWrite(LED_PIN, !digitalRead(LED_PIN));
    delay(200);
  }
}

void wifi_ensure() {
  if (WiFi.status() == WL_CONNECTED) {
    digitalWrite(LED_PIN, HIGH);
    return;
  }
  digitalWrite(LED_PIN, LOW);
  wifi_connect(10000);
  if (WiFi.status() == WL_CONNECTED) {
    wifi_bind_udp();
    digitalWrite(LED_PIN, HIGH);
  }
}

int select_anim_for_status(const String& st) {
  if (st == "聆听中") return 3;
  if (st == "思考中") return 8;
  if (st == "说话中") return 6;
  return standby_list[0];
}

void draw_anim_frame(int idx, uint16_t frame) {
  if (idx < 0 || idx >= (int)ANIM_COUNT) return;
  const AnimDef& ad = anims[idx];
  if (!ad.frames) return;
  if (frame >= ad.frames) frame = 0;
  tft.drawRGBBitmap(ANIM_X, ANIM_Y,
    ad.data + (uint32_t)frame * ANIM_W * ANIM_H,
    ANIM_W, ANIM_H);
}

void task_weather(void* arg) {
  static DynamicJsonDocument doc(8192);
  for (;;) {
    if (show_weather && weather_refresh && WiFi.status() == WL_CONNECTED) {
      weather_refresh = false;
      String new_text = "天气获取中...";
      HTTPClient http;
      http.setTimeout(5000);
      http.begin(WEATHER_URL);
      int code = http.GET();
      if (code == 200) {
        String payload = http.getString();
        doc.clear();
        DeserializationError err = deserializeJson(doc, payload);
        if (!err) {
          String city = doc["cityInfo"]["city"].as<String>();
          String tem = doc["data"]["tem"].as<String>();
          String wea = doc["data"]["wea"].as<String>();
          new_text = city + "\n" + tem + "°C\n" + wea;
        } else {
          new_text = "天气解析失败";
        }
      } else {
        new_text = "天气请求失败";
      }
      http.end();
      xSemaphoreTake(screen_mutex, portMAX_DELAY);
      weather_text = new_text;
      screen_update = true;
      xSemaphoreGive(screen_mutex);
    }
    vTaskDelay(pdMS_TO_TICKS(500));
  }
}
void draw_wrapped_text(int x, int& y, const String& s) {
  String rem = s;
  while (rem.length() > 0 && y < 118) {
    if (rem[0] == '\n') {
      rem.remove(0, 1);
      y += 14;
      continue;
    }
    if (u8g2.getUTF8Width(rem.c_str()) <= 72) {
      u8g2.setCursor(x, y);
      u8g2.print(rem.c_str());
      y += 14;
      break;
    }
    int cut = 1, last_ok = 1;
    while (cut < (int)rem.length()) {
      unsigned char c = (unsigned char)rem[cut];
      if ((c & 0xC0) != 0x80) {
        if (u8g2.getUTF8Width(rem.substring(0, cut).c_str()) <= 72)
          last_ok = cut;
        else break;
      }
      cut++;
    }
    if (u8g2.getUTF8Width(rem.substring(0, cut).c_str()) <= 72)
      last_ok = cut;
    u8g2.setCursor(x, y);
    u8g2.print(rem.substring(0, last_ok).c_str());
    rem.remove(0, last_ok);
    y += 14;
  }
}

void draw_right_panel(const String& st, const String& txt,
                      const String& wea, bool show_wea) {
  tft.fillRect(RIGHT_X, 0, 160 - RIGHT_X, 128, ST77XX_BLACK);
  u8g2.setForegroundColor(ST77XX_WHITE);
  u8g2.setBackgroundColor(ST77XX_BLACK);
  u8g2.setFont(u8g2_font_wqy12_t_gb2312);
  int y = 14;
  if (show_wea) {
    time_t now = time(nullptr);
    struct tm* ti = localtime(&now);
    char dbuf[24];
    if (ti && ti->tm_year >= 120) {
      snprintf(dbuf, sizeof(dbuf), "%02d/%02d %02d:%02d",
               ti->tm_mon + 1, ti->tm_mday, ti->tm_hour, ti->tm_min);
    } else {
      strcpy(dbuf, "时间同步中");
    }
    draw_wrapped_text(RIGHT_X, y, String(dbuf));
    draw_wrapped_text(RIGHT_X, y, wea);
  } else {
    draw_wrapped_text(RIGHT_X, y, st);
    y += 4;
    draw_wrapped_text(RIGHT_X, y, txt);
  }
}
void task_screen(void* arg) {
  TickType_t last_frame_tick = xTaskGetTickCount();
  bool last1 = false, last2 = false, last4 = false;
  uint32_t last1_ms = 0, last2_ms = 0, last4_ms = 0;

  for (;;) {
    xSemaphoreTake(screen_mutex, portMAX_DELAY);
    String st = screen_status;
    String txt = screen_text;
    String wea = weather_text;
    bool upd = screen_update;
    screen_update = false;
    xSemaphoreGive(screen_mutex);

    bool new_standby = (st == "待机中");
    if (new_standby != is_standby) {
      is_standby = new_standby;
      cur_frame = 0;
    }
    if (is_standby) cur_anim = standby_list[standby_idx];
    else cur_anim = select_anim_for_status(st);

    bool b1 = (digitalRead(BTN_K1_PIN) == LOW);
    if (b1 && !last1 && millis() - last1_ms > 50) {
      last1_ms = millis();
      if (is_standby) {
        standby_idx = (standby_idx + 1) % STANDBY_COUNT;
        cur_anim = standby_list[standby_idx];
        cur_frame = 0;
        draw_anim_frame(cur_anim, cur_frame);
      }
    }
    last1 = b1;

    bool b2 = (digitalRead(BTN_K2_PIN) == LOW);
    if (b2 && !last2 && millis() - last2_ms > 50) {
      last2_ms = millis();
      if (is_standby) {
        standby_idx = (standby_idx - 1 + STANDBY_COUNT) % STANDBY_COUNT;
        cur_anim = standby_list[standby_idx];
        cur_frame = 0;
        draw_anim_frame(cur_anim, cur_frame);
      }
    }
    last2 = b2;

    bool b4 = (digitalRead(BTN_K4_PIN) == LOW);
    if (b4 && !last4 && millis() - last4_ms > 50) {
      last4_ms = millis();
      show_weather = !show_weather;
      weather_refresh = true;
      upd = true;
    }
    last4 = b4;

    if (upd || st != last_st || txt != last_txt ||
        wea != last_wea || (bool)show_weather != last_show_wea) {
      last_st = st; last_txt = txt; last_wea = wea;
      last_show_wea = show_weather;
      draw_right_panel(st, txt, wea, show_weather);
    }

    TickType_t now = xTaskGetTickCount();
    if (now - last_frame_tick >= pdMS_TO_TICKS(ANIM_INTERVAL_MS)) {
      last_frame_tick = now;
      const AnimDef& ad = anims[cur_anim];
      if (ad.frames > 1) cur_frame = (cur_frame + 1) % ad.frames;
      else cur_frame = 0;
      draw_anim_frame(cur_anim, cur_frame);
    }
    vTaskDelay(pdMS_TO_TICKS(30));
  }
}
void task_record(void* arg) {
  int32_t raw[MIC_CHUNK];
  size_t bytes_read = 0;
  for (;;) {
    if (i2s_read(I2S_MIC_NUM, raw, sizeof(raw), &bytes_read,
                 pdMS_TO_TICKS(100)) != ESP_OK || bytes_read == 0) {
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    if (check_is_playing()) {
      mic_buf_ptr = 0;
      continue;
    }
    int samples = bytes_read / sizeof(int32_t);
    for (int i = 0; i < samples; ++i) {
      int32_t value = raw[i] >> MIC_SHIFT;
      if (value > 32767) value = 32767;
      if (value < -32768) value = -32768;
      mic_buf[mic_buf_ptr++] = (int16_t)value;
      if (mic_buf_ptr == MIC_CHUNK) {
        tx_buf[0] = UDP_HEAD;
        memcpy(tx_buf + 1, mic_buf, sizeof(mic_buf));
        if (WiFi.status() == WL_CONNECTED)
          udp_send(tx_buf, sizeof(tx_buf));
        mic_buf_ptr = 0;
      }
    }
  }
}

void task_udp_recv(void* arg) {
  static uint8_t rx_buf[PKT_MAX];
  static char tmp_str[PKT_MAX];
  audio_packet_t pkt;
  for (;;) {
    for (int n = 0; n < 4; ++n) {
      int len = udp_receive(rx_buf, sizeof(rx_buf));
      if (len <= 0) break;
      uint8_t cmd = rx_buf[0];
      int payload = len - 1;

      if (cmd == UDP_HEAD) {
        if (payload <= 0 || payload > (int)sizeof(pkt.data) || (payload & 1))
          continue;
        pkt.len = (uint16_t)payload;
        memcpy(pkt.data, rx_buf + 1, payload);
        if (xQueueSend(play_queue, &pkt, 0) == pdTRUE) set_playing(true);
      } else if (cmd == UDP_STATUS || cmd == UDP_TEXT) {
        if (payload >= (int)sizeof(tmp_str)) payload = sizeof(tmp_str) - 1;
        memcpy(tmp_str, rx_buf + 1, payload);
        tmp_str[payload] = '\0';
        xSemaphoreTake(screen_mutex, portMAX_DELAY);
        if (cmd == UDP_STATUS) screen_status = String(tmp_str);
        else screen_text = String(tmp_str);
        screen_update = true;
        xSemaphoreGive(screen_mutex);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}
void task_play(void* arg) {
  audio_packet_t pkt;
  size_t written = 0;
  TickType_t last_rx = xTaskGetTickCount();
  static int16_t stereo_buf[UDP_RX_MAX];
  static int16_t silence_buf[512] = {0};
  static float lp = 0.0f;

  for (;;) {
    if (xQueueReceive(play_queue, &pkt, pdMS_TO_TICKS(20)) == pdPASS) {
      int samples = pkt.len / 2;
      if (samples > MAX_MONO_SAMPLES) samples = MAX_MONO_SAMPLES;
      const int16_t* mono = (const int16_t*)pkt.data;
      for (int i = 0; i < samples; ++i) {
        lp += 0.85f * ((float)mono[i] - lp);
        int16_t sample = (int16_t)lp;
        stereo_buf[i * 2] = sample;
        stereo_buf[i * 2 + 1] = sample;
      }
      if (samples > 0)
        i2s_write(I2S_SPK_NUM, stereo_buf,
                  samples * 2 * sizeof(int16_t), &written,
                  pdMS_TO_TICKS(100));
      last_rx = xTaskGetTickCount();
    } else {
      lp *= 0.8f;
      i2s_write(I2S_SPK_NUM, silence_buf, sizeof(silence_buf),
                &written, pdMS_TO_TICKS(100));
      if (check_is_playing() &&
          xTaskGetTickCount() - last_rx > pdMS_TO_TICKS(PLAY_IDLE_MS)) {
        set_playing(false);
      }
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  pinMode(BTN_K1_PIN, INPUT_PULLUP);
  pinMode(BTN_K2_PIN, INPUT_PULLUP);
  pinMode(BTN_K4_PIN, INPUT_PULLUP);

  udp_mutex = xSemaphoreCreateMutex();
  playing_mutex = xSemaphoreCreateMutex();
  screen_mutex = xSemaphoreCreateMutex();
  play_queue = xQueueCreate(PLAY_QUEUE_LEN, sizeof(audio_packet_t));
  if (!udp_mutex || !playing_mutex || !screen_mutex || !play_queue) {
    Serial.println("FreeRTOS 对象创建失败");
    while (true) delay(1000);
  }

  tft.initR(INITR_BLACKTAB);
  tft.setRotation(3);
  tft.fillScreen(ST77XX_BLACK);
  u8g2.begin(tft);

  if (i2s_driver_install(I2S_MIC_NUM, &i2s_mic_cfg, 0, NULL) != ESP_OK ||
      i2s_set_pin(I2S_MIC_NUM, &i2s_mic_pins) != ESP_OK) {
    Serial.println("麦克风 I2S 初始化失败");
    while (true) delay(1000);
  }
  i2s_zero_dma_buffer(I2S_MIC_NUM);

  if (i2s_driver_install(I2S_SPK_NUM, &i2s_spk_cfg, 0, NULL) != ESP_OK ||
      i2s_set_pin(I2S_SPK_NUM, &i2s_spk_pins) != ESP_OK) {
    Serial.println("扬声器 I2S 初始化失败");
    while (true) delay(1000);
  }
  i2s_zero_dma_buffer(I2S_SPK_NUM);

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  wifi_connect(15000);
  if (WiFi.status() == WL_CONNECTED) {
    wifi_bind_udp();
    digitalWrite(LED_PIN, HIGH);
    configTime(8 * 3600, 0, "ntp.aliyun.com", "pool.ntp.org");
  }

  xTaskCreatePinnedToCore(task_screen, "screen", 10240, NULL, 1, NULL, 0);
  xTaskCreatePinnedToCore(task_weather, "weather", 20480, NULL, 2, NULL, 0);
  xTaskCreatePinnedToCore(task_record, "record", 6144, NULL, 5, NULL, 1);
  xTaskCreatePinnedToCore(task_udp_recv, "udp_recv", 6144, NULL, 4, NULL, 0);
  xTaskCreatePinnedToCore(task_play, "play", 6144, NULL, 6, NULL, 1);
}

void loop() {
  static uint32_t last = 0;
  if (millis() - last >= 2000) {
    last = millis();
    wifi_ensure();
  }
  vTaskDelay(pdMS_TO_TICKS(500));
}
