#include <Arduino.h>
#include <WiFi.h>
#include <driver/i2s.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <WiFiUdp.h>

//===================== 引脚定义 =====================
// INMP441 I2S麦克风
#define I2S_MIC_BCLK  4
#define I2S_MIC_WS    5
#define I2S_MIC_DIN   6
// 喇叭I2S输出
#define I2S_SPK_BCLK 15
#define I2S_SPK_WS   16
#define I2S_SPK_DOUT 17
// WiFi状态LED
#define LED_PIN      13

//===================== WiFi配置 =====================
const char* ssid     = "ChinaNet-VhWH";
const char* password = "aewekuzr";
IPAddress termux_ip(192,168,1,100);
const uint16_t UDP_PORT = 8888;

//===================== I2S 参数 固定16k 单声道 16bit PCM =====================
#define SAMPLE_RATE     16000
#define CHANNELS        1
#define BITS_PER_SAMPLE 16
#define RECORD_DURATION_SEC 3
#define RECORD_SAMPLES  (SAMPLE_RATE * RECORD_DURATION_SEC * CHANNELS)

// I2S通道
#define I2S_MIC_NUM  I2S_NUM_0
#define I2S_SPK_NUM  I2S_NUM_1

// UDP包头标记 0x00
const uint8_t UDP_HEAD = 0x00;

// 播放滑动窗口冷却配置
const TickType_t PLAY_COOL_TICKS = pdMS_TO_TICKS(1200);
//===================== 全局状态标记 =====================
WiFiUdp udp;
volatile bool is_playing = false;
volatile TickType_t play_refresh_tick = 0;
static bool dma_cleared = true;

// 音频缓冲区
int16_t mic_buf[512];
size_t mic_buf_ptr = 0;

// FreeRTOS任务句柄
TaskHandle_t task_record_handle = NULL;
TaskHandle_t task_udp_recv_handle = NULL;
TaskHandle_t task_play_handle = NULL;

// I2S麦克风配置结构体
i2s_config_t i2s_mic_cfg = {
  .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
  .sample_rate = SAMPLE_RATE,
  .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT, // INMP441原生24bit，用32bit容器读取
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
  .ws_io_num  = I2S_MIC_WS,
  .data_out_num = I2S_PIN_NO_CHANGE,
  .data_in_num = I2S_MIC_DIN
};

// I2S喇叭配置结构体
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
  .ws_io_num  = I2S_SPK_WS,
  .data_out_num = I2S_SPK_DOUT,
  .data_in_num = I2S_PIN_NO_CHANGE
};
//===================== WiFi连接函数 =====================
void wifi_connect()
{
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  Serial.printf("Connecting WiFi: %s\n", ssid);
  WiFi.begin(ssid, password);
  uint32_t timeout_ms = 0;
  while (WiFi.status() != WL_CONNECTED && timeout_ms < 15000)
  {
    digitalWrite(LED_PIN, !digitalRead(LED_PIN));
    delay(200);
    timeout_ms += 200;
  }
  if(WiFi.status() == WL_CONNECTED)
  {
    digitalWrite(LED_PIN, HIGH);
    Serial.printf("WiFi OK, IP: %s\n", WiFi.localIP().toString().c_str());
    udp.begin(UDP_PORT);
  }
  else
  {
    digitalWrite(LED_PIN, LOW);
    Serial.println("WiFi connect fail");
  }
}

//===================== 播放状态刷新标记 =====================
void refresh_play_flag()
{
  play_refresh_tick = xTaskGetTickCount();
  is_playing = true;
  dma_cleared = false;
}

bool check_cool_ok()
{
  if(!is_playing) return true;
  TickType_t now = xTaskGetTickCount();
  if(now - play_refresh_tick > PLAY_COOL_TICKS)
  {
    is_playing = false;
    return true;
  }
  return false;
}
//===================== 拾音发包任务（核心修复：24bit→16bit右移8位） =====================
void task_record(void *arg)
{
  i2s_driver_install(I2S_MIC_NUM, &i2s_mic_cfg, 0, NULL);
  i2s_set_pin(I2S_MIC_NUM, &i2s_mic_pins);
  i2s_zero_dma_buffer(I2S_MIC_NUM);
  vTaskDelay(pdMS_TO_TICKS(200));

  size_t bytes_read;
  int32_t raw_sample;
  uint8_t send_buf[513]; // 1字节包头 + 512字节16bit PCM(256样本)
  send_buf[0] = UDP_HEAD;

  for(;;)
  {
    // 冷却没结束，停止采集
    if(!check_cool_ok())
    {
      if(!dma_cleared)
      {
        i2s_zero_dma_buffer(I2S_MIC_NUM);
        dma_cleared = true;
        Serial.println("DMA buffer cleared once after play cool");
      }
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    // 读取32bit原始INMP441采样
    i2s_read(I2S_MIC_NUM, &raw_sample, sizeof(int32_t), &bytes_read, portMAX_DELAY);
    if(bytes_read != sizeof(int32_t)) continue;

    // ========== 关键修复 ==========
    // INMP441 24bit有效数据放在高24位，低8bit为0，右移8bit得到合法16bit PCM
    int16_t pcm16 = raw_sample >> 8;

    mic_buf[mic_buf_ptr++] = pcm16;
    if(mic_buf_ptr >= 256)
    {
      memcpy(&send_buf[1], mic_buf, 512);
      udp.beginPacket(termux_ip, UDP_PORT);
      udp.write(send_buf, 513);
      udp.endPacket();
      mic_buf_ptr = 0;
    }
  }
}
//===================== UDP接收TTS音频包任务 =====================
void task_udp_recv(void *arg)
{
  uint8_t rx_buf[1460];
  for(;;)
  {
    int pkt_len = udp.parsePacket();
    if(pkt_len > 0)
    {
      udp.read(rx_buf, pkt_len);
      // 收到TTS音频包，刷新播放标记
      refresh_play_flag();
      // 推给播放队列
      xQueueSend(play_queue, rx_buf, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

QueueHandle_t play_queue;
//===================== I2S播放任务 =====================
void task_play(void *arg)
{
  i2s_driver_install(I2S_SPK_NUM, &i2s_spk_cfg, 0, NULL);
  i2s_set_pin(I2S_SPK_NUM, &i2s_spk_pins);
  i2s_zero_dma_buffer(I2S_SPK_NUM);
  vTaskDelay(pdMS_TO_TICKS(200));

  uint8_t pkt_buf[1460];
  size_t written;
  for(;;)
  {
    if(xQueueReceive(play_queue, pkt_buf, portMAX_DELAY) == pdTRUE)
    {
      size_t len = strlen((char*)pkt_buf);
      i2s_write(I2S_SPK_NUM, pkt_buf, len, &written, portMAX_DELAY);
      refresh_play_flag();
    }
  }
}
//===================== 主入口 =====================
void setup()
{
  Serial.begin(115200);
  delay(500);
  wifi_connect();

  play_queue = xQueueCreate(8, 1460);

  // 任务优先级：音频播放 > UDP接收 > 录音采集
  xTaskCreate(task_record, "task_record", 4096, NULL, 2, &task_record_handle);
  xTaskCreate(task_udp_recv, "task_udp_recv", 4096, NULL, 3, &task_udp_recv_handle);
  xTaskCreate(task_play, "task_play", 4096, NULL, 4, &task_play_handle);
}

void loop()
{
  // 所有逻辑跑在FreeRTOS任务，loop空循环
  vTaskDelay(pdMS_TO_TICKS(1000));
}
