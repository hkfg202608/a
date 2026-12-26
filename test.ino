#include <WiFi.h>
#include <WiFiUdp.h>
#include <WiFiClientSecure.h>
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
#define BTN_K3_PIN 18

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
#define UDP_SLEEP  0x09
#define MIC_CHUNK 256
#define MIC_SHIFT 11
#define MAX_AUDIO_BYTES 2048
#define PLAY_QUEUE_LEN 16
#define PLAY_IDLE_MS 700
#define PKT_MAX 2052
#define UDP_RX_MAX (1 + MAX_AUDIO_BYTES)

#define ANIM_X 2
#define ANIM_Y 4
#define ANIM_INTERVAL_MS 90
#define STANDBY_SWITCH_MS 60000UL
#define RIGHT_X 84
#define RIGHT_W (160 - RIGHT_X)
#define VISIBLE_LINES 8
#define WEATHER_URL "https://api.open-meteo.com/v1/forecast?latitude=23.1115&longitude=114.4152&current_weather=true"
#define REBOOT_INTERVAL_MS (30UL * 60UL * 1000UL)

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
  uint8_t data[MAX_AUDIO_BYTES];
} audio_packet_t;

WiFiUDP udp;
SemaphoreHandle_t udp_mutex = NULL;
SemaphoreHandle_t playing_mutex = NULL;
SemaphoreHandle_t screen_mutex = NULL;
QueueHandle_t play_queue = NULL;
bool is_playing = false;
volatile bool is_sleeping = false;

uint8_t tx_buf[1 + MIC_CHUNK * 2];
int16_t mic_buf[MIC_CHUNK];
int mic_buf_ptr = 0;

Adafruit_ST7735 tft(TFT_CS, TFT_DC, TFT_RST);
U8G2_FOR_ADAFRUIT_GFX u8g2;

int voice_mode = 0;
String screen_status = "待机中";
String screen_text = "请说“茜特菈莉/富贵/奶奶”...\n长K4:模1 长K1:模2";
String weather_text = "惠城区\n--度\n--";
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

volatile bool btn_k1_req = false;
volatile bool btn_k2_req = false;
volatile bool btn_k4_req = false;
volatile bool btn_k3_short_req = false;
volatile bool btn_k3_long_req = false;
volatile bool btn_k1_long_req = false;
volatile bool btn_k4_long_req = false;
volatile bool anim_dirty = false;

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
  {anim_wuliao, anim_wuliao_frames},
  {anim_aojiao, anim_aojiao_frames},
  {anim_bixin, anim_bixin_frames}
};
#define ANIM_COUNT (sizeof(anims) / sizeof(anims[0]))
static const int standby_list[] = {0, 1, 2, 4, 5, 7};
#define STANDBY_COUNT (sizeof(standby_list) / sizeof(standby_list[0]))

static bool udp_send(const uint8_t* buf, size_t len) {
  if (xSemaphoreTake(udp_mutex, pdMS_TO_TICKS(200)) != pdTRUE) return false;
  bool ok = false;
  if (udp.beginPacket(termux_ip, UDP_PORT) == 1) {
    size_t written = udp.write(buf, len);
    ok = (written == len) && (udp.endPacket() == 1);
  }
  xSemaphoreGive(udp_mutex);
  return ok;
}

static int udp_receive(uint8_t* buf, size_t maxlen) {
  if (xSemaphoreTake(udp_mutex, pdMS_TO_TICKS(200)) != pdTRUE) return 0;
  int len = 0;
  int packet_len = udp.parsePacket();
  if (packet_len > 0) {
    IPAddress remote = udp.remoteIP();
    if (remote[0] != 0 && remote != termux_ip) termux_ip = remote;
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
  bool v = is_playing;
  xSemaphoreGive(playing_mutex);
  return v;
}
static void set_playing(bool v) {
  xSemaphoreTake(playing_mutex, portMAX_DELAY);
  is_playing = v;
  xSemaphoreGive(playing_mutex);
}
static void wifi_bind_udp() {
  if (xSemaphoreTake(udp_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
    udp.stop();
    udp.begin(UDP_PORT);
    xSemaphoreGive(udp_mutex);
  }
}

void refresh_idle_text() {
  xSemaphoreTake(screen_mutex, portMAX_DELAY);
  if (voice_mode == 1) screen_status = "待机中·模1";
  else if (voice_mode == 2) screen_status = "待机中·模2";
  else screen_status = "待机中";
  screen_text = "请说“茜特菈莉/富贵/奶奶”...\n长K4:模1 长K1:模2";
  screen_update = true;
  xSemaphoreGive(screen_mutex);
}

void enter_sleep_mode() {
  if (is_sleeping) return;
  is_sleeping = true;
  audio_packet_t tmp;
  while (xQueueReceive(play_queue, &tmp, 0) == pdPASS) {}
  set_playing(false);
  i2s_zero_dma_buffer(I2S_SPK_NUM);
  tft.fillScreen(ST77XX_BLACK);
  digitalWrite(LED_PIN, HIGH);
  Serial.println("[电源] 进入休眠：屏幕关，麦克风/LED保持开启");
}

void exit_sleep_mode() {
  if (!is_sleeping) return;
  is_sleeping = false;
  digitalWrite(LED_PIN, HIGH);
  last_st = "";
  last_txt = "";
  last_wea = "";
  last_show_wea = !show_weather;
  refresh_idle_text();
  anim_dirty = true;
  Serial.println("[电源] 收到唤醒，退出休眠亮屏");
}

void task_wifi(void* arg) {
  uint32_t last_try = millis();
  uint32_t last_ntp = 0;
  uint32_t boot_ms = millis();
  bool was_connected = false;
  bool led_on = false;
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);
  for (;;) {
    if (millis() - boot_ms > REBOOT_INTERVAL_MS) {
      delay(100);
      ESP.restart();
    }
    if (WiFi.status() == WL_CONNECTED) {
      digitalWrite(LED_PIN, HIGH);
      led_on = true;
      if (!was_connected) {
        was_connected = true;
        wifi_bind_udp();
        configTime(8 * 3600, 0, "ntp.aliyun.com", "pool.ntp.org");
        last_ntp = millis();
      }
      time_t now = time(nullptr);
      if (now < 1700000000 && millis() - last_ntp > 30000) {
        last_ntp = millis();
        configTime(8 * 3600, 0, "ntp.aliyun.com", "pool.ntp.org");
      }
      vTaskDelay(pdMS_TO_TICKS(300));
    } else {
      if (was_connected) {
        was_connected = false;
        last_try = millis();
      }
      led_on = !led_on;
      digitalWrite(LED_PIN, led_on ? HIGH : LOW);
      if (millis() - last_try > 15000) {
        last_try = millis();
        WiFi.disconnect();
        WiFi.begin(ssid, password);
      }
      vTaskDelay(pdMS_TO_TICKS(200));
    }
  }
}

int select_anim_for_status(const String& st) {
  if (st.indexOf("聆听") >= 0) return 3;
  if (st.indexOf("思考") >= 0) return 8;
  if (st.indexOf("说话") >= 0) return 2;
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

String weather_code_cn(int code) {
  if (code == 0) return "晴";
  if (code == 1) return "晴间多云";
  if (code == 2) return "多云";
  if (code == 3) return "阴";
  if (code == 45 || code == 48) return "雾";
  if (code >= 51 && code <= 57) return "毛毛雨";
  if (code >= 61 && code <= 67) return "雨";
  if (code >= 71 && code <= 77) return "雪";
  if (code >= 80 && code <= 82) return "阵雨";
  if (code >= 85 && code <= 86) return "阵雪";
  if (code >= 95) return "雷阵雨";
  return "未知";
}
void task_weather(void* arg) {
  static DynamicJsonDocument doc(3072);
  static WiFiClientSecure client;
  uint32_t last_fetch = 0;
  for (;;) {
    if (WiFi.status() == WL_CONNECTED &&
        (weather_refresh || millis() - last_fetch > 600000UL)) {
      weather_refresh = false;
      last_fetch = millis();
      String new_text = "惠城区天气获取中...";
      HTTPClient http;
      client.setInsecure();
      http.setTimeout(6000);
      http.begin(client, WEATHER_URL);
      int code = http.GET();
      if (code == 200) {
        String payload = http.getString();
        doc.clear();
        DeserializationError err = deserializeJson(doc, payload);
        if (!err && doc["current_weather"].is<JsonObject>()) {
          float temp = doc["current_weather"]["temperature"] | 0.0f;
          int wcode = doc["current_weather"]["weathercode"] | -1;
          String wea = weather_code_cn(wcode);
          char buf[64];
          snprintf(buf, sizeof(buf), "惠城区\n%.0f度\n%s", temp, wea.c_str());
          new_text = String(buf);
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
    vTaskDelay(pdMS_TO_TICKS(300));
  }
}

int wrap_to_lines(const String& s, String lines[], int maxn) {
  u8g2.setFont(u8g2_font_wqy12_t_gb2312);
  int n = 0;
  String rem = s;
  while (rem.length() > 0 && n < maxn) {
    int nl = rem.indexOf('\n');
    String line = (nl >= 0) ? rem.substring(0, nl) : rem;
    if (nl >= 0) rem.remove(0, nl + 1);
    else rem = "";
    if (line.length() == 0) { lines[n++] = ""; continue; }
    while (line.length() > 0 && n < maxn) {
      if (u8g2.getUTF8Width(line.c_str()) <= 72) { lines[n++] = line; break; }
      int cut = 1, last_ok = 1;
      while (cut < (int)line.length()) {
        unsigned char c = (unsigned char)line[cut];
        if ((c & 0xC0) != 0x80) {
          if (u8g2.getUTF8Width(line.substring(0, cut).c_str()) <= 72)
            last_ok = cut;
          else break;
        }
        cut++;
      }
      if (u8g2.getUTF8Width(line.substring(0, cut).c_str()) <= 72)
        last_ok = cut;
      lines[n++] = line.substring(0, last_ok);
      line.remove(0, last_ok);
    }
  }
  return n;
}

void draw_right_panel(const String& st, const String& txt,
                      const String& wea, bool show_wea) {
  u8g2.setFont(u8g2_font_wqy12_t_gb2312);
  String page;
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
    page = String(dbuf) + "\n" + wea + "\n" + txt;
  } else {
    page = st + "\n" + txt;
  }
  static String lines[40];
  static bool was_wea = false;
  static int prev_total = 0;
  int total = wrap_to_lines(page, lines, 40);
  if (total > VISIBLE_LINES) {
    lines[VISIBLE_LINES - 1] = "...";
    total = VISIBLE_LINES;
  }
  if (show_wea != was_wea) {
    tft.fillRect(RIGHT_X, 0, RIGHT_W, 128, ST77XX_BLACK);
    was_wea = show_wea;
    prev_total = 0;
  }
  u8g2.setForegroundColor(ST77XX_WHITE);
  u8g2.setBackgroundColor(ST77XX_BLACK);
  int max_clear = (total > prev_total) ? total : prev_total;
  for (int i = 0; i < max_clear; ++i) {
    int y = 14 + i * 14;
    tft.fillRect(RIGHT_X, y - 12, RIGHT_W, 14, ST77XX_BLACK);
    if (i < total) {
      u8g2.setCursor(RIGHT_X, y);
      u8g2.print(lines[i].c_str());
    }
  }
  prev_total = total;
}
void task_button(void* arg) {
  bool last2 = false;
  uint32_t t2 = 0;
  bool k1_down = false, k1_long = false; uint32_t k1_ms = 0;
  bool k3_down = false, k3_long = false; uint32_t k3_ms = 0;
  bool k4_down = false, k4_long = false; uint32_t k4_ms = 0;
  for (;;) {
    uint32_t now = millis();

    if (is_sleeping &&
        (digitalRead(BTN_K1_PIN) == LOW ||
         digitalRead(BTN_K2_PIN) == LOW ||
         digitalRead(BTN_K4_PIN) == LOW ||
         digitalRead(BTN_K3_PIN) == LOW)) {
      exit_sleep_mode();
    }

    bool b1 = (digitalRead(BTN_K1_PIN) == LOW);
    if (b1) {
      if (!k1_down) { k1_down = true; k1_ms = now; k1_long = false; }
      else if (!k1_long && now - k1_ms >= 800) {
        k1_long = true;
        btn_k1_long_req = true;
      }
    } else {
      if (k1_down && !k1_long && now - k1_ms > 40) btn_k1_req = true;
      k1_down = false;
    }

    bool b2 = (digitalRead(BTN_K2_PIN) == LOW);
    if (b2 && !last2 && now - t2 > 40) { t2 = now; btn_k2_req = true; }
    last2 = b2;

    bool b4 = (digitalRead(BTN_K4_PIN) == LOW);
    if (b4) {
      if (!k4_down) { k4_down = true; k4_ms = now; k4_long = false; }
      else if (!k4_long && now - k4_ms >= 800) {
        k4_long = true;
        btn_k4_long_req = true;
      }
    } else {
      if (k4_down && !k4_long && now - k4_ms > 40) btn_k4_req = true;
      k4_down = false;
    }

    bool b3 = (digitalRead(BTN_K3_PIN) == LOW);
    if (b3) {
      if (!k3_down) { k3_down = true; k3_ms = now; k3_long = false; }
      else if (!k3_long && now - k3_ms >= 800) {
        k3_long = true;
        btn_k3_long_req = true;
      }
    } else {
      if (k3_down && !k3_long && now - k3_ms > 40) btn_k3_short_req = true;
      k3_down = false;
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}
void task_screen(void* arg) {
  TickType_t last_frame_tick = xTaskGetTickCount();
  uint32_t last_panel_draw = 0;
  uint32_t last_standby_switch = millis();
  static audio_packet_t tmp_pkt;
  for (;;) {
    if (is_sleeping) {
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }

    xSemaphoreTake(screen_mutex, portMAX_DELAY);
    String st = screen_status, txt = screen_text, wea = weather_text;
    screen_update = false;
    xSemaphoreGive(screen_mutex);

    bool new_standby = st.startsWith("待机中");
    if (new_standby != is_standby) {
      is_standby = new_standby;
      cur_frame = 0;
      anim_dirty = true;
    }

    if (is_standby && !check_is_playing() &&
        millis() - last_standby_switch >= STANDBY_SWITCH_MS) {
      last_standby_switch = millis();
      standby_idx = (standby_idx + 1) % STANDBY_COUNT;
      cur_frame = 0;
      anim_dirty = true;
    }

    if (btn_k1_req) {
      btn_k1_req = false;
      if (is_standby || !check_is_playing()) {
        standby_idx = (standby_idx + 1) % STANDBY_COUNT;
        cur_frame = 0;
        anim_dirty = true;
        last_standby_switch = millis();
      }
    }
    if (btn_k2_req) {
      btn_k2_req = false;
      if (is_standby || !check_is_playing()) {
        standby_idx = (standby_idx - 1 + STANDBY_COUNT) % STANDBY_COUNT;
        cur_frame = 0;
        anim_dirty = true;
        last_standby_switch = millis();
      }
    }
    if (btn_k1_long_req) {
      btn_k1_long_req = false;
      while (xQueueReceive(play_queue, &tmp_pkt, 0) == pdPASS) {}
      set_playing(false);
      i2s_zero_dma_buffer(I2S_SPK_NUM);
      show_weather = false;
      weather_refresh = false;
      if (voice_mode == 2) voice_mode = 0; else voice_mode = 2;
      refresh_idle_text();
      is_standby = true; standby_idx = 0; cur_frame = 0; anim_dirty = true;
      last_standby_switch = millis();
      uint8_t ab = 0x04; udp_send(&ab, 1);
      uint8_t cmd = (voice_mode == 2) ? 0x07 : 0x08;
      udp_send(&cmd, 1);
    }
    if (btn_k4_long_req) {
      btn_k4_long_req = false;
      while (xQueueReceive(play_queue, &tmp_pkt, 0) == pdPASS) {}
      set_playing(false);
      i2s_zero_dma_buffer(I2S_SPK_NUM);
      show_weather = false;
      weather_refresh = false;
      if (voice_mode == 1) voice_mode = 0; else voice_mode = 1;
      refresh_idle_text();
      is_standby = true; standby_idx = 0; cur_frame = 0; anim_dirty = true;
      last_standby_switch = millis();
      uint8_t ab = 0x04; udp_send(&ab, 1);
      uint8_t cmd = (voice_mode == 1) ? 0x06 : 0x08;
      udp_send(&cmd, 1);
    }
    if (btn_k3_short_req) {
      btn_k3_short_req = false;
      while (xQueueReceive(play_queue, &tmp_pkt, 0) == pdPASS) {}
      set_playing(false);
      i2s_zero_dma_buffer(I2S_SPK_NUM);
      show_weather = false; weather_refresh = false;
      voice_mode = 0;
      refresh_idle_text();
      is_standby = true; standby_idx = 0; cur_frame = 0; anim_dirty = true;
      last_standby_switch = millis();
      uint8_t ab = 0x04; udp_send(&ab, 1);
      uint8_t cmd = 0x08; udp_send(&cmd, 1);
    }
        if (btn_k3_long_req) {
      btn_k3_long_req = false;
      while (xQueueReceive(play_queue, &tmp_pkt, 0) == pdPASS) {}
      set_playing(false);
      i2s_zero_dma_buffer(I2S_SPK_NUM);
      show_weather = false; weather_refresh = false;
      xSemaphoreTake(screen_mutex, portMAX_DELAY);
      screen_status = "思考中";
      screen_text = "正在主动找话题...";
      screen_update = true;
      xSemaphoreGive(screen_mutex);
      cur_frame = 0; anim_dirty = true;
      uint8_t cmd = 0x05; udp_send(&cmd, 1);
    }
    if (btn_k4_req) {
      btn_k4_req = false;
      while (xQueueReceive(play_queue, &tmp_pkt, 0) == pdPASS) {}
      set_playing(false);
      i2s_zero_dma_buffer(I2S_SPK_NUM);
      if (!show_weather) {
        show_weather = true; weather_refresh = true;
        xSemaphoreTake(screen_mutex, portMAX_DELAY);
        screen_status = "待机中";
        screen_text = "正在播报天气...";
        screen_update = true;
        xSemaphoreGive(screen_mutex);
        cur_frame = 0; anim_dirty = true;
        uint8_t wc = 0x03; udp_send(&wc, 1);
      } else {
        show_weather = false; weather_refresh = false;
        refresh_idle_text();
        cur_frame = 0; anim_dirty = true;
        uint8_t ab = 0x04; udp_send(&ab, 1);
      }
    }

    if (is_standby) cur_anim = standby_list[standby_idx];
    else cur_anim = select_anim_for_status(st);

    bool sw = show_weather;
    bool page_changed = (sw != last_show_wea) || (st != last_st);
    bool content_changed = (txt != last_txt) || (wea != last_wea);
    if (page_changed || content_changed) {
      uint32_t now_ms = millis();
      if (page_changed || now_ms - last_panel_draw >= 220) {
        last_st = st; last_txt = txt; last_wea = wea;
        last_show_wea = sw; last_panel_draw = now_ms;
        draw_right_panel(st, txt, wea, sw);
      }
    }
    if (anim_dirty) {
      anim_dirty = false;
      draw_anim_frame(cur_anim, cur_frame);
      last_frame_tick = xTaskGetTickCount();
    }
    uint32_t frame_ms = (cur_anim == 4 || cur_anim == 5) ? 220 : ANIM_INTERVAL_MS;
    if (xTaskGetTickCount() - last_frame_tick >= pdMS_TO_TICKS(frame_ms)) {
      last_frame_tick = xTaskGetTickCount();
      const AnimDef& ad = anims[cur_anim];
      if (ad.frames > 1) cur_frame = (cur_frame + 1) % ad.frames;
      else cur_frame = 0;
      draw_anim_frame(cur_anim, cur_frame);
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

void task_record(void* arg) {
  int32_t raw[MIC_CHUNK];
  size_t bytes_read = 0;
  static float hp_x = 0.0f, hp_y = 0.0f;
  for (;;) {
    if (i2s_read(I2S_MIC_NUM, raw, sizeof(raw), &bytes_read,
                 pdMS_TO_TICKS(100)) != ESP_OK || bytes_read == 0) {
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    if (check_is_playing()) {
      mic_buf_ptr = 0;
      hp_x = 0.0f;
      hp_y = 0.0f;
      continue;
    }
    int samples = bytes_read / sizeof(int32_t);
    for (int i = 0; i < samples; ++i) {
      float x = (float)(raw[i] >> MIC_SHIFT);
      hp_y = 0.995f * (hp_y + x - hp_x);
      hp_x = x;
      int32_t value = (int32_t)hp_y;
      if (value > 32767) value = 32767;
      if (value < -32768) value = -32768;
      if (value > -20 && value < 20) value = 0;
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
  static audio_packet_t pkt;
  for (;;) {
    for (int n = 0; n < 6; ++n) {
      int len = udp_receive(rx_buf, sizeof(rx_buf));
      if (len <= 0) break;
      uint8_t cmd = rx_buf[0];
      int payload = len - 1;

      if (cmd == UDP_SLEEP) {
        enter_sleep_mode();
        continue;
      }
      if (cmd == UDP_HEAD || cmd == UDP_STATUS || cmd == UDP_TEXT) {
        if (is_sleeping) exit_sleep_mode();
      }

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

static bool i2s_write_all(const int16_t* buf, size_t bytes) {
  const uint8_t* p = (const uint8_t*)buf;
  size_t remaining = bytes;
  TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(120);
  while (remaining > 0) {
    size_t written = 0;
    esp_err_t err = i2s_write(I2S_SPK_NUM, p, remaining, &written,
                              pdMS_TO_TICKS(40));
    if (written > 0) {
      p += written;
      remaining -= written;
    }
    if (err != ESP_OK || (written == 0 && xTaskGetTickCount() > deadline))
      return false;
  }
  return true;
}
static void feed_pkt(const audio_packet_t& p, bool fade_in) {
  static int16_t stereo_buf[MAX_AUDIO_BYTES];
  int samples = p.len / 2;
  if (samples > MAX_AUDIO_BYTES / 2) samples = MAX_AUDIO_BYTES / 2;
  if (samples <= 0) return;
  const int16_t* mono = (const int16_t*)p.data;
  for (int i = 0; i < samples; ++i) {
    int16_t s = mono[i];
    if (fade_in && i < 96)
      s = (int16_t)((int32_t)s * i / 96);
    stereo_buf[i * 2] = s;
    stereo_buf[i * 2 + 1] = s;
  }
  i2s_write_all(stereo_buf, samples * 2 * sizeof(int16_t));
}

void task_play(void* arg) {
  static audio_packet_t pkt;
  bool active = false;
  TickType_t last_rx = xTaskGetTickCount();
  for (;;) {
    if (is_sleeping) {
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }
    if (!active) {
      if (xQueueReceive(play_queue, &pkt, pdMS_TO_TICKS(20)) == pdPASS) {
        active = true;
        last_rx = xTaskGetTickCount();
        feed_pkt(pkt, true);
      } else {
        vTaskDelay(pdMS_TO_TICKS(10));
      }
      continue;
    }
    if (xQueueReceive(play_queue, &pkt, pdMS_TO_TICKS(20)) == pdPASS) {
      feed_pkt(pkt, false);
      last_rx = xTaskGetTickCount();
    } else {
      if (xTaskGetTickCount() - last_rx > pdMS_TO_TICKS(PLAY_IDLE_MS)) {
        active = false;
        set_playing(false);
      } else {
        vTaskDelay(pdMS_TO_TICKS(5));
      }
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);
  pinMode(BTN_K1_PIN, INPUT_PULLUP);
  pinMode(BTN_K2_PIN, INPUT_PULLUP);
  pinMode(BTN_K4_PIN, INPUT_PULLUP);
  pinMode(BTN_K3_PIN, INPUT_PULLUP);
  udp_mutex = xSemaphoreCreateMutex();
  playing_mutex = xSemaphoreCreateMutex();
  screen_mutex = xSemaphoreCreateMutex();
  play_queue = xQueueCreate(PLAY_QUEUE_LEN, sizeof(audio_packet_t));
  if (!udp_mutex || !playing_mutex || !screen_mutex || !play_queue) {
    Serial.println("FreeRTOS 对象创建失败");
    while (true) delay(1000);
  }
  SPI.begin(TFT_SCLK, -1, TFT_MOSI, TFT_CS);
  tft.initR(INITR_BLACKTAB);
  tft.setSPISpeed(16000000);
  tft.setRotation(3);
  tft.fillScreen(ST77XX_BLACK);
  u8g2.begin(tft);
  u8g2.setFont(u8g2_font_wqy12_t_gb2312);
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
  WiFi.begin(ssid, password);
  xTaskCreatePinnedToCore(task_wifi, "wifi", 12288, NULL, 2, NULL, 0);
  xTaskCreatePinnedToCore(task_button, "btn", 4096, NULL, 3, NULL, 0);
  xTaskCreatePinnedToCore(task_screen, "screen", 16384, NULL, 1, NULL, 0);
  xTaskCreatePinnedToCore(task_weather, "weather", 20480, NULL, 2, NULL, 0);
  xTaskCreatePinnedToCore(task_record, "record", 8192, NULL, 5, NULL, 1);
  xTaskCreatePinnedToCore(task_udp_recv, "udp_recv", 8192, NULL, 4, NULL, 0);
  xTaskCreatePinnedToCore(task_play, "play", 8192, NULL, 6, NULL, 1);
}

void loop() {
  vTaskDelay(pdMS_TO_TICKS(1000));
}
