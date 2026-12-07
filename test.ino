#include <Arduino.h>
#include <WiFi.h>
#include <driver/i2s.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <WiFiUdp.h>

#define I2S_MIC_BCLK  4
#define I2S_MIC_WS    5
#define I2S_MIC_DIN   6
#define I2S_SPK_BCLK 15
#define I2S_SPK_WS   16
#define I2S_SPK_DOUT 17
#define LED_PIN      13

const char* ssid     = "ChinaNet-VhWH";
const char* password = "aewekuzr";
IPAddress termux_ip(192,168,1,100);
const uint16_t UDP_PORT = 8888;

#define SAMPLE_RATE     16000
#define CHANNELS        1
#define BITS_PER_SAMPLE 16
#define RECORD_DURATION_SEC 3
#define RECORD_SAMPLES  (SAMPLE_RATE * RECORD_DURATION_SEC * CHANNELS)

#define I2S_MIC_NUM  I2S_NUM_0
#define I2S_SPK_NUM  I2S_NUM_1

const uint8_t UDP_HEAD = 0x00;
const TickType_t PLAY_COOL_TICKS = pdMS_TO_TICKS(1200);
WiFiUdp udp;
volatile bool is_playing = false;
volatile TickType_t play_refresh_tick = 0;
static bool dma_cleared = true;

int16_t mic_buf[512];
size_t mic_buf_ptr = 0;

TaskHandle_t task_record_handle = NULL;
TaskHandle_t task_udp_recv_handle = NULL;
TaskHandle_t task_play_handle = NULL;
QueueHandle_t play_queue;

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
  .ws_io_num  = I2S_MIC_WS,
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
  .ws_io_num  = I2S_SPK_WS,
  .data_out_num = I2S_SPK_DOUT,
  .data_in_num = I2S_PIN_NO_CHANGE
};
void wifi_connect()
{
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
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
    udp.begin(UDP_PORT);
  }
  else
  {
    digitalWrite(LED_PIN, LOW);
  }
}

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
void task_record(void *arg)
{
  i2s_driver_install(I2S_MIC_NUM, &i2s_mic_cfg, 0, NULL);
  i2s_set_pin(I2S_MIC_NUM, &i2s_mic_pins);
  i2s_zero_dma_buffer(I2S_MIC_NUM);
  vTaskDelay(pdMS_TO_TICKS(200));

  size_t bytes_read;
  int32_t raw_sample;
  uint8_t send_buf[513];
  send_buf[0] = UDP_HEAD;

  for(;;)
  {
    if(!check_cool_ok())
    {
      if(!dma_cleared)
      {
        i2s_zero_dma_buffer(I2S_MIC_NUM);
        dma_cleared = true;
      }
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    i2s_read(I2S_MIC_NUM, &raw_sample, sizeof(int32_t), &bytes_read, portMAX_DELAY);
    if(bytes_read != sizeof(int32_t)) continue;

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
void task_udp_recv(void *arg)
{
  uint8_t rx_buf[1460];
  for(;;)
  {
    int pkt_len = udp.parsePacket();
    if(pkt_len > 0)
    {
      udp.read(rx_buf, pkt_len);
      refresh_play_flag();
      xQueueSend(play_queue, rx_buf, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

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
      size_t len = pkt_len;
      i2s_write(I2S_SPK_NUM, pkt_buf, len, &written, portMAX_DELAY);
      refresh_play_flag();
    }
  }
}
void setup()
{
  Serial.begin(115200);
  delay(500);
  wifi_connect();

  play_queue = xQueueCreate(8, 1460);

  xTaskCreate(task_record, "task_record", 4096, NULL, 2, &task_record_handle);
  xTaskCreate(task_udp_recv, "task_udp_recv", 4096, NULL, 3, &task_udp_recv_handle);
  xTaskCreate(task_play, "task_play", 4096, NULL, 4, &task_play_handle);
}

void loop()
{
  vTaskDelay(pdMS_TO_TICKS(1000));
}
import socket
import numpy as np
import subprocess
import io
import wave

UDP_IP = "0.0.0.0"
UDP_PORT = 8888
SAMPLE_RATE = 16000
CHANNELS = 1
BITS = 16
RMS_THRESHOLD = 350
RECORD_SEC = 3

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.bind((UDP_IP, UDP_PORT))

audio_buffer = bytearray()
target_bytes = SAMPLE_RATE * CHANNELS * (BITS//8) * RECORD_SEC

def calc_rms(pcm_data: bytes) -> float:
    arr = np.frombuffer(pcm_data, dtype=np.int16).astype(np.float32)
    rms = np.sqrt(np.mean(np.square(arr)))
    return rms

def run_whisper(pcm_bytes: bytes):
    wav_buf = io.BytesIO()
    wf = wave.open(wav_buf, 'wb')
    wf.setnchannels(CHANNELS)
    wf.setsampwidth(BITS//8)
    wf.setframerate(SAMPLE_RATE)
    wf.writeframes(pcm_bytes)
    wf.close()
    wav_buf.seek(0)

    cmd = [
        "./main",
        "-m", "./ggml-tiny.bin",
        "-l", "zh",
        "--no_speech_threshold", "0.7",
        "--no-timestamps",
        "--condition_on_previous_text", "false",
        "-f", "-"
    ]
    p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    out, _ = p.communicate(input=wav_buf.read())
    text = out.decode("utf-8").strip()
    return text

def tts_send(reply_text: str):
    pass

while True:
    data, addr = sock.recvfrom(1500)
    if len(data) < 1:
        continue
    if data[0] == 0x00:
        payload = data[1:]
        audio_buffer.extend(payload)

    if len(audio_buffer) >= target_bytes:
        chunk = bytes(audio_buffer[:target_bytes])
        audio_buffer = audio_buffer[target_bytes:]

        rms_val = calc_rms(chunk)
        if rms_val < RMS_THRESHOLD:
            continue

        res_text = run_whisper(chunk)
        if res_text and len(res_text) > 1:
            tts_send(res_text)
