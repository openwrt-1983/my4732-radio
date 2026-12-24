#include "LogGate.h" /* 2.26.13 global log gate */
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "audio_receiver_internal.h"
#include "ap_pool.h" /* 窗口池 slot1/slot2（v1.3 M2） */
#include "compat/ap_memprobe.h" /* 批4 v6 账闭合插桩 */

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "audio_crypto.h"
#include "audio_buffer.h"   /* 2.23.116 1Hz 统计取证 */
#include "audio_output.h"   /* 同上（und 计数） */
#include "network/socket_utils.h"

#define RTP_HEADER_SIZE          12
/* AUDIO_RECV_STACK_SIZE 已死（刀 B1 后 receiver task 走 kStackLadder 首选 4096，
 * 本宏零引用点保留仅为兼容）。 */
#define AUDIO_RECV_STACK_SIZE    12288
#define AUDIO_CTRL_STACK_SIZE    4096
#define RESEND_WINDOW_BITS       64
#define RESEND_RETRY_INTERVAL_US 250000 // Match common RAOP resend cadence
#define RESEND_ERROR_BACKOFF_US  300000 // Backoff after sendto failure
#define MAX_RESEND_GAP           RESEND_WINDOW_BITS

#if CONFIG_FREERTOS_UNICORE
#define AUDIO_TASK_CORE 0
#else
#define AUDIO_TASK_CORE 1
#endif

// Packet buffers are allocated once from SPIRAM. Tasks are created dynamically:
// restartable static TCBs can be corrupted if a new task reuses the TCB before
// the idle task has removed the old self-deleted task from FreeRTOS lists.
static uint8_t *s_recv_packet_buf;
static uint8_t *s_ctrl_packet_buf;

static const char *TAG = "audio_rt";

typedef struct __attribute__((packed)) {
  uint8_t flags;
  uint8_t type;
  uint16_t seq;
  uint32_t timestamp;
  uint32_t ssrc;
} rtp_header_t;

static const uint8_t *parse_rtp(const uint8_t *packet, size_t len,
                                uint16_t *seq, uint32_t *timestamp,
                                size_t *payload_len) {
  if (len < RTP_HEADER_SIZE) {
    return NULL;
  }

  const rtp_header_t *hdr = (const rtp_header_t *)packet;
  uint8_t version = (hdr->flags >> 6) & 0x03;
  if (version != 2) {
    ESP_LOGW(TAG, "Invalid RTP version: %d", version);
    return NULL;
  }

  *seq = ntohs(hdr->seq);
  *timestamp = ntohl(hdr->timestamp);

  size_t header_len = RTP_HEADER_SIZE;
  if (hdr->flags & 0x10) {
    if (len < RTP_HEADER_SIZE + 4) {
      return NULL;
    }
    uint16_t ext_len = ntohs(*(uint16_t *)(packet + RTP_HEADER_SIZE + 2));
    header_len += 4 + (size_t)ext_len * 4;
  }

  uint8_t csrc_count = hdr->flags & 0x0F;
  header_len += (size_t)csrc_count * 4;

  if (len <= header_len) {
    return NULL;
  }

  *payload_len = len - header_len;
  return packet + header_len;
}

static uint64_t resend_mask_for_count(uint16_t count) {
  return count >= RESEND_WINDOW_BITS ? UINT64_MAX : ((1ULL << count) - 1ULL);
}

static void resend_slide_window(audio_receiver_state_t *state) {
  while (state->resend_missing_mask != 0 &&
         (state->resend_missing_mask & 1ULL) == 0) {
    state->resend_missing_mask >>= 1;
    state->resend_window_first++;
  }

  if (state->resend_missing_mask == 0) {
    state->resend_last_request_time_us = 0;
  }
}

static bool resend_mark_received(audio_receiver_state_t *state, uint16_t seq) {
  if (state->resend_missing_mask == 0) {
    return false;
  }

  uint16_t offset = (uint16_t)(seq - state->resend_window_first);
  if (offset >= RESEND_WINDOW_BITS) {
    return false;
  }

  uint64_t bit = 1ULL << offset;
  if ((state->resend_missing_mask & bit) == 0) {
    return false;
  }

  state->resend_missing_mask &= ~bit;
  resend_slide_window(state);
  return true;
}

static void resend_track_missing(audio_receiver_state_t *state,
                                 uint16_t first_seq, uint16_t count) {
  if (count == 0 || count > MAX_RESEND_GAP) {
    return;
  }

  if (state->resend_missing_mask == 0) {
    state->resend_window_first = first_seq;
    state->resend_missing_mask = resend_mask_for_count(count);
    return;
  }

  uint16_t offset = (uint16_t)(first_seq - state->resend_window_first);
  if (offset >= RESEND_WINDOW_BITS || offset + count > RESEND_WINDOW_BITS) {
    // A newer gap is outside the small recovery window; abandon stale holes.
    state->resend_window_first = first_seq;
    state->resend_missing_mask = resend_mask_for_count(count);
    return;
  }

  state->resend_missing_mask |= resend_mask_for_count(count) << offset;
}

static bool resend_next_range(const audio_receiver_state_t *state,
                              uint16_t *first_seq, uint16_t *count) {
  if (state->resend_missing_mask == 0 || !first_seq || !count) {
    return false;
  }

  uint64_t mask = state->resend_missing_mask;
  uint16_t first = state->resend_window_first;
  while ((mask & 1ULL) == 0) {
    mask >>= 1;
    first++;
  }

  uint16_t range_count = 0;
  while ((mask & 1ULL) != 0 && range_count < RESEND_WINDOW_BITS) {
    range_count++;
    mask >>= 1;
  }

  *first_seq = first;
  *count = range_count;
  return range_count > 0;
}

/* Send an AirTunes retransmission request for missing sequence numbers.
   AirPlay 1 docs describe this as an RTP header without SSRC; in practice
   (and in Shairport) the RTP timestamp word is split into first_seq/count:
   0x80 0xD5 <rtp_seq=1:u16> <first_seq:u16> <count:u16>. */
static bool send_resend_request(audio_receiver_state_t *state,
                                uint16_t first_seq, uint16_t count) {
  if (!state->retransmit_enabled || state->control_socket <= 0 || count == 0) {
    return false;
  }

  /* Backoff: skip if we recently had a sendto error */
  int64_t now = esp_timer_get_time();
  if (state->last_resend_error_time_us > 0 &&
      (now - state->last_resend_error_time_us) < RESEND_ERROR_BACKOFF_US) {
    return false;
  }

  uint8_t nack[8];
  nack[0] = 0x80;
  nack[1] = 0xD5;
  nack[2] = 0;
  nack[3] = 1; // Shairport sends a fixed RTP sequence number for resend asks.
  nack[4] = (uint8_t)(first_seq >> 8);
  nack[5] = (uint8_t)(first_seq & 0xFF);
  nack[6] = (uint8_t)(count >> 8);
  nack[7] = (uint8_t)(count & 0xFF);

  ssize_t ret = sendto(state->control_socket, nack, sizeof(nack), 0,
                       (struct sockaddr *)&state->client_control_addr,
                       sizeof(state->client_control_addr));
  if (ret < 0) {
    state->last_resend_error_time_us = now;
    ESP_LOGD(TAG, "NACK sendto failed: %d", errno);
    return false;
  } else {
    state->last_resend_error_time_us = 0;
    ESP_LOGD(TAG, "NACK sent: seq=%u count=%u", first_seq, count);
    return true;
  }
}

static void resend_request_range(audio_receiver_state_t *state,
                                 uint16_t first_seq, uint16_t count) {
  if (send_resend_request(state, first_seq, count)) {
    state->resend_last_request_time_us = esp_timer_get_time();
  }
}

static void resend_retry_if_due(audio_receiver_state_t *state) {
  uint16_t first_seq = 0;
  uint16_t count = 0;
  if (!resend_next_range(state, &first_seq, &count)) {
    return;
  }

  int64_t now = esp_timer_get_time();
  if (state->resend_last_request_time_us == 0 ||
      (now - state->resend_last_request_time_us) >= RESEND_RETRY_INTERVAL_US) {
    resend_request_range(state, first_seq, count);
  }
}

static bool track_regular_rtp_sequence(audio_receiver_state_t *state,
                                       uint16_t seq) {
  if (!state->rtp_sequence_valid) {
    state->rtp_sequence_valid = true;
    state->stats.last_seq = seq;
    return true;
  }

  uint16_t expected_seq = (uint16_t)(state->stats.last_seq + 1);
  int16_t delta = (int16_t)(seq - expected_seq);
  if (delta == 0) {
    state->stats.last_seq = seq;
    return true;
  }

  if (delta > 0) {
    uint16_t gap = (uint16_t)delta;
    if (gap <= MAX_RESEND_GAP) {
      state->stats.packets_dropped += gap;
      resend_track_missing(state, expected_seq, gap);
      resend_request_range(state, expected_seq, gap);
    } else {
      ESP_LOGD(TAG, "RTP gap too large for resend: seq=%u expected=%u gap=%u",
               seq, expected_seq, gap);
    }
    state->stats.last_seq = seq;
    return true;
  }

  if (resend_mark_received(state, seq)) {
    return true;
  }

  ESP_LOGD(TAG, "Dropping stale RTP packet seq=%u expected=%u", seq,
           expected_seq);
  return false;
}

/* 2.23.117 停滞灯塔：接收任务每步前留阶段戳（0=循环 1=收包 2=重传 3=解密 4=解码）。
 * 1Hz 打印全无+阶段戳陈旧=任务卡死在该调用内；UI 500ms tick 读它上屏显示。 */
volatile int g_apRecvStage = 0;
volatile int64_t g_apRecvStageUs = 0;
static inline void apStage(int s) {
  g_apRecvStage = s;
  g_apRecvStageUs = esp_timer_get_time();
}

static bool realtime_receive_packet(audio_stream_t *stream, uint8_t *packet,
                                    struct sockaddr_in *src_addr,
                                    socklen_t *addr_len) {
  audio_receiver_state_t *state = audio_stream_state(stream);

  apStage(1); /* 收包 */
  /* 2.23.119 根因修复（118 追加实锤）：本固件预编译 lwip 的超时语义全部不生效
   * ——SO_RCVTIMEO（117 STALL@recv）与 select 超时（118 仍 STALL@recv，卡在
   * select 里 3s+ 不归）都被无视。彻底绕开：套接字 O_NONBLOCK（realtime_start
   * 设置）+ 此处 MSG_DONTWAIT 收包，EAGAIN 走 2ms 节流轮询——循环活性不再
   * 依赖任何 lwip 超时实现。 */
  ssize_t len = recvfrom(state->data_socket, packet, MAX_RTP_PACKET_SIZE,
                         MSG_DONTWAIT, (struct sockaddr *)src_addr, addr_len);
  if (len < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      apStage(2); /* 重传（空转窗） */
      resend_retry_if_due(state);
      vTaskDelay(pdMS_TO_TICKS(2));
      return true;
    }
    if (stream->running) {
      ESP_LOGE(TAG, "recvfrom error: %d", errno);
    }
    return false;
  }

  if (len == 0) {
    return true;
  }

  state->stats.packets_received++;
  /* 2.23.110 无声取证：首包必打印（printf 直走串口不受日志级别过滤）——
   * 真机「包=0」=此行从未出现，即 iOS 未向 server_port 发过任何 UDP */
  {
    static bool s_firstPktPrinted = false;
    if (!s_firstPktPrinted) {
      s_firstPktPrinted = true;
      LOG_CPRINTF("[AirPlay] first RTP packet: len=%d port=%u\n",
             (int)len, (unsigned)state->data_port);
    }
  }

  const uint8_t *rtp_data = packet;
  size_t rtp_len = (size_t)len;

  /* Retransmit packets (payload type 0x56, usually marker 0xD6) have a
     4-byte outer header before the inner RTP packet. Strip it and parse the
     inner RTP normally. */
  bool is_retransmit = (rtp_len >= 16 && (rtp_data[1] & 0x7F) == 0x56);
  if (is_retransmit) {
    rtp_data += 4;
    rtp_len -= 4;
  }

  uint16_t seq = 0;
  uint32_t timestamp = 0;
  size_t payload_len = 0;
  const uint8_t *payload =
      parse_rtp(rtp_data, rtp_len, &seq, &timestamp, &payload_len);

  if (!payload || payload_len == 0) {
    state->stats.packets_dropped++;
    return true;
  }

  if (is_retransmit) {
    if (!resend_mark_received(state, seq)) {
      ESP_LOGD(TAG, "Dropping stale retransmit seq=%u", seq);
      return true;
    }
    resend_retry_if_due(state);
  } else if (!track_regular_rtp_sequence(state, seq)) {
    return true;
  } else {
    state->stats.last_timestamp = timestamp;
    resend_retry_if_due(state);
  }

  state->blocks_read++;
  state->blocks_read_in_sequence++;

  const uint8_t *audio_data = payload;
  size_t audio_len = payload_len;

  if (stream->encrypt.type != AUDIO_ENCRYPT_NONE && state->decrypt_buffer) {
    apStage(3); /* 解密 */
    int decrypted_len = audio_crypto_decrypt_rtp(
        &stream->encrypt, payload, payload_len, state->decrypt_buffer,
        MAX_RTP_PACKET_SIZE, rtp_data, rtp_len);
    if (decrypted_len < 0) {
      state->stats.decrypt_errors++;
      state->stats.packets_dropped++;
      return true;
    }
    audio_data = state->decrypt_buffer;
    audio_len = (size_t)decrypted_len;
  }

  apStage(4); /* 解码+入队 */
  if (!audio_stream_process_frame(state, timestamp, audio_data, audio_len)) {
    state->stats.packets_dropped++;
  } else {
    /* 2.23.114 无声取证：首帧解码入缓冲必打印（包到了但无声时，此行=解码层通） */
    static bool s_firstDecoded = false;
    if (!s_firstDecoded) {
      s_firstDecoded = true;
      LOG_CPRINTF("[AirPlay] first frame decoded: ts=%u len=%u\n",
             (unsigned)timestamp, (unsigned)audio_len);
    }
  }

  return true;
}

static void realtime_control_pump(audio_stream_t *stream, audio_receiver_state_t *state); /* 2.25.30 前置（定义在 nctoh 之后） */

static void receiver_task(void *pvParameters) {
  audio_stream_t *stream = (audio_stream_t *)pvParameters;
  audio_receiver_state_t *state = audio_stream_state(stream);

  if (!s_recv_packet_buf) {
    s_recv_packet_buf =
        heap_caps_malloc(MAX_RTP_PACKET_SIZE, MALLOC_CAP_SPIRAM);
  }
  if (!s_recv_packet_buf) {
    s_recv_packet_buf = malloc(MAX_RTP_PACKET_SIZE);
  }
  uint8_t *packet = s_recv_packet_buf;
  if (!packet) {
    ESP_LOGE(TAG, "Failed to allocate receiver packet buffer");
    state->task_handle = NULL;
    vTaskDelete(NULL);
    return;
  }

  struct sockaddr_in src_addr;
  socklen_t addr_len = sizeof(src_addr);

  while (stream->running) {
    /* 2.23.116 取证：1Hz 接收统计（放循环顶——没包也打，区分「包停了」与
     * 「任务死了」；rx/dec/drop/derr/seq/buf/und 一次看懂无声卡在哪环） */
    {
      static int64_t s_lastStatUs = 0;
      int64_t nowUs = esp_timer_get_time();
      if (nowUs - s_lastStatUs >= 1000000) {
        s_lastStatUs = nowUs;
        LOG_CPRINTF("[rtp] rx=%u dec=%u drop=%u derr=%u seq=%u buf=%d und=%u(s%d)\n",
               (unsigned)state->stats.packets_received,
               (unsigned)state->stats.packets_decoded,
               (unsigned)state->stats.packets_dropped,
               (unsigned)state->stats.decrypt_errors,
               (unsigned)state->stats.last_seq,
               (int)audio_buffer_get_frame_count(&state->buffer),
               (unsigned)audio_output_get_underruns(),
               g_apRecvStage);
      }
    }
    apStage(0); /* 循环（进入本轮主调用前） */
    realtime_control_pump(stream, state); /* 2.25.30：控制口并入本任务 */
    if (!realtime_receive_packet(stream, packet, &src_addr, &addr_len)) {
      break;
    }
    if (!audio_output_pump()) {
      /* 2.25.30：I2S 通道已非本会话（抢占停车）或停顿超限 → 本任务退出 */
      LOG_CPRINTF("[AirPlay] receiver exits on output pump stop\n");
      break;
    }
  }

  /* 2.23.122 栈高水位回传 + 阶段戳置 -1（任务已退：UI 停滞灯塔对缓冲流模式不再误报） */
  LOG_CPRINTF("[AirPlay] audio_recv exit: stack hwm=%u\n",
         (unsigned)uxTaskGetStackHighWaterMark(NULL));
  ap_pool_disclaim(1); /* 窗口池 slot1 释放登记（静态创建时）；动态无副作用 */
  apStage(-1);
  state->task_handle = NULL;
  vTaskDelete(NULL);
}

static uint64_t nctoh64(const uint8_t *data) {
  return ((uint64_t)data[0] << 56) | ((uint64_t)data[1] << 48) |
         ((uint64_t)data[2] << 40) | ((uint64_t)data[3] << 32) |
         ((uint64_t)data[4] << 24) | ((uint64_t)data[5] << 16) |
         ((uint64_t)data[6] << 8) | (uint64_t)data[7];
}

static uint32_t nctoh32(const uint8_t *data) {
  return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
         ((uint32_t)data[2] << 8) | (uint32_t)data[3];
}

/* 2.25.30（会话任务合并）：控制口处理并入 receiver_task——每轮非阻塞收一个包
 * 并就地处理（0x56 重传仍回环转发到 data socket，与主收包同线程，无并发解码）。 */
static void realtime_control_pump(audio_stream_t *stream,
                                  audio_receiver_state_t *state) {
  if (!stream->running || state->control_socket <= 0) return;
  if (!s_ctrl_packet_buf) {
    s_ctrl_packet_buf = heap_caps_malloc(MAX_RTP_PACKET_SIZE, MALLOC_CAP_SPIRAM);
  }
  if (!s_ctrl_packet_buf) s_ctrl_packet_buf = malloc(MAX_RTP_PACKET_SIZE);
  uint8_t *packet = s_ctrl_packet_buf;
  if (!packet) return;
  struct sockaddr_in src_addr;
  socklen_t addr_len = sizeof(src_addr);
  /* 2.23.122 V2 取证：控制口包型计数（0x54 sync / 0x56 重传 / 0x57 锚点 / 其他） */
  static uint32_t s_c54 = 0, s_c56 = 0, s_c57 = 0, s_cOth = 0;
  {
    static int64_t s_lastCtrlUs = 0;
    int64_t nowUs = esp_timer_get_time();
    if (nowUs - s_lastCtrlUs >= 1000000) {
      s_lastCtrlUs = nowUs;
      LOG_CPRINTF("[ctrl] s54=%u s56=%u s57=%u oth=%u\n",
             (unsigned)s_c54, (unsigned)s_c56, (unsigned)s_c57, (unsigned)s_cOth);
    }
  }
  ssize_t len = recvfrom(state->control_socket, packet, MAX_RTP_PACKET_SIZE,
                         MSG_DONTWAIT, (struct sockaddr *)&src_addr, &addr_len);
  if (len < 0) return; /* EAGAIN/错误：主循环 2ms 节流，下轮再收 */
  if (len < 2) return;

  uint8_t packet_type = packet[1] & 0x7F;
  if (packet_type == 0x54) s_c54++;
  else if (packet_type == 0x56) s_c56++;
  else if (packet_type == 0x57) s_c57++;
  else s_cOth++;

  switch (packet_type) {
  case 0x54: // AirPlay 1 sync（NTP 锚点）
    if (len >= 20) {
      uint32_t rtp_timestamp = nctoh32(packet + 4);
      uint64_t ntp_secs = nctoh32(packet + 8);
      uint64_t ntp_frac = nctoh32(packet + 12);
      uint64_t network_time_ns =
          (ntp_secs * 1000000000ULL) + ((ntp_frac * 1000000000ULL) >> 32);
      audio_receiver_set_anchor_time(0, network_time_ns, rtp_timestamp);
    }
    break;
  case 0x57: // AirPlay 2 anchor（PTP）
    if (len >= 28) {
      uint32_t frame_1 = nctoh32(packet + 4);
      uint64_t network_time_ns = nctoh64(packet + 8);
      uint64_t clock_id = nctoh64(packet + 20);
      audio_receiver_set_anchor_time(clock_id, network_time_ns, frame_1);
    }
    break;
  case 0x56: { // 重传响应 → 回环转发 data socket
    if (len < 8 || state->data_socket <= 0) break;
    packet[1] = 0x56;
    struct sockaddr_in self = {0};
    self.sin_family = AF_INET;
    self.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    self.sin_port = htons(state->data_port);
    sendto(state->data_socket, packet, (size_t)len, 0,
           (struct sockaddr *)&self, sizeof(self));
    break;
  }
  default:
    if (len >= 4) {
      ESP_LOGD(TAG,
               "Control packet type 0x%02X, len=%d, data=%02x %02x %02x %02x",
               packet_type, len, packet[0], packet[1], packet[2], packet[3]);
    }
    break;
  }
}

static bool realtime_wait_for_tasks_stopped(audio_receiver_state_t *state,
                                            int timeout_ticks) {
  while ((state->task_handle || state->control_task_handle) &&
         timeout_ticks-- > 0) {
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  return state->task_handle == NULL && state->control_task_handle == NULL;
}

static esp_err_t realtime_start(audio_stream_t *stream, uint16_t port) {
  audio_receiver_state_t *state = audio_stream_state(stream);
  if (stream->running) {
    ESP_LOGI(TAG, "Audio receiver already running on port %u",
             state->data_port);
    return ESP_OK;
  }
  if (state->task_handle || state->control_task_handle) {
    ESP_LOGW(TAG, "Audio receiver task still stopping, waiting");
    /* 2.23.108：等待预算 20→40（2s）——真机会话重连期上一会话任务尚在退出即报
     * INVALID_STATE 致整会话无声（rtsp_handlers 500），退干净再起新会话 */
    if (!realtime_wait_for_tasks_stopped(state, 40)) {
      ESP_LOGW(TAG, "Audio receiver task still active");
      return ESP_ERR_INVALID_STATE;
    }
  }

  uint16_t bound_port = port;
  state->data_socket = socket_utils_bind_udp(port, 1, 131072, &bound_port);
  if (state->data_socket < 0) {
    return ESP_FAIL;
  }
  /* 2.23.119：非阻塞替代失效的 SO_RCVTIMEO（117/118 真机实锤该 lwip 构建的
   * 超时语义全部不生效）——EAGAIN 由收包循环节流轮询 */
  {
    int fl = fcntl(state->data_socket, F_GETFL, 0);
    fcntl(state->data_socket, F_SETFL, fl | O_NONBLOCK);
  }
  state->data_port = bound_port;
  APMEM("post-data-socket"); /* 批4 v6 账闭合（UDP rcvbuf=限额非预分配，验零成本） */

  if (state->control_port > 0) {
    uint16_t ctrl_bound = state->control_port;
    state->control_socket =
        socket_utils_bind_udp(state->control_port, 1, 0, &ctrl_bound);
    if (state->control_socket < 0) {
      close(state->data_socket);
      state->data_socket = 0;
      return ESP_FAIL;
    }
    /* 2.23.119：控制口同步非阻塞（原为无超时阻塞读——iPhone 停发 sync 包时
     * 控制任务永久睡死；EAGAIN 由任务循环 2ms 节流） */
    {
      int fl = fcntl(state->control_socket, F_GETFL, 0);
      fcntl(state->control_socket, F_SETFL, fl | O_NONBLOCK);
    }
    state->control_port = ctrl_bound;
  }

  stream->running = true;

  ESP_LOGI(TAG, "Free heap: %lu internal (largest block %lu), %lu SPIRAM",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

  state->task_handle = NULL;
  /* 2.23.111：12K 内部栈是会话期最大单笔内部分配（真机 int 贴线 19K 主因），
   * 分配失败=无接收任务=无声。自适应降档 12288→9216→8192，选中值打印+
   * 任务退出高水位回传供精裁。 */
  {
    /* 2.23.156 互审补 4096 末档（client 任务 2.23.131 同款动作）：12K 栈实测
     * HWM 仅用 ~1.7K，碎片贴线时旧三档（止于 8192）全败=会话建不成。
     * §7.18 刀 B1（2026-10-22 互审定案右尺寸化）：首选档 12288→4096——真机
     * 多轮 hwm 回传 9764~9770（12K-已用 2.5K），4096 留 ~1.6× 余量；每会话
     * 固定省 8K 内部堆（碎片化连续块压力主源之一），大档保留为低水位逃生梯 */
    LOG_CPRINTF("[AirPlay-mem] pre-recv-task: intFree=%lu intLargest=%lu\n",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)); /* 批4 审计 */
    static const size_t kStackLadder[] = {4096, 6144, 8192};
    size_t pick;
    /* 窗口池态（slot1，v1.3 M2）：静态创建免碎片（批4 v7b 实证）；池不在→原动态梯 */
    if (ap_pool_intact() && ap_pool_stack(1) != NULL) {
      state->task_handle = xTaskCreateStaticPinnedToCore(
          receiver_task, "audio_recv", ap_pool_stack_words(1), stream, 8,
          ap_pool_stack(1), ap_pool_tcb(1), AUDIO_TASK_CORE);
      if (state->task_handle != NULL) {
        ap_pool_claim(1, state->task_handle);
        LOG_CPRINTF("[AirPlay] audio_recv from pool (3072, heap untouched)\n");
        APMEM("post-recv-task");
        pick = sizeof(kStackLadder) / sizeof(kStackLadder[0]); /* 跳过动态梯 */
      }
    }
    for (pick = 0; state->task_handle == NULL &&
                   pick < sizeof(kStackLadder) / sizeof(kStackLadder[0]);
         pick++) {
      state->task_handle = NULL;
      if (xTaskCreatePinnedToCore(receiver_task, "audio_recv",
                                  kStackLadder[pick], stream, 8,
                                  &state->task_handle,
                                  AUDIO_TASK_CORE) == pdPASS &&
          state->task_handle) {
        if (pick > 0) {
          LOG_CPRINTF("[AirPlay] audio_recv stack derated to %u\n",
                 (unsigned)kStackLadder[pick]);
        }
        APMEM("post-recv-task"); /* 批4 v6 账闭合 */
        break;
      }
    }
  }
  BaseType_t task_ret = state->task_handle != NULL ? pdPASS : pdFAIL;
  if (task_ret != pdPASS || !state->task_handle) {
    ESP_LOGE(TAG, "Failed to create receiver task");
    if (state->control_socket > 0) {
      close(state->control_socket);
      state->control_socket = 0;
    }
    close(state->data_socket);
    state->data_socket = 0;
    stream->running = false;
    return ESP_FAIL;
  }

  /* 2.25.30：控制口不再独立建任务（并入 receiver_task 的 realtime_control_pump） */
  state->control_task_handle = NULL;
  APMEM("post-ctrl-task"); /* 批4 v6 账闭合 */

  return ESP_OK;
}

static void realtime_stop(audio_stream_t *stream) {
  audio_receiver_state_t *state = audio_stream_state(stream);
  if (!stream->running && !state->task_handle && !state->control_task_handle) {
    return;
  }

  stream->running = false;

  /* 2.23.108 真机崩溃修复（ELF 88283eb，InstrFetchProhibited PC=0x10）：原序先
   * close data/control socket 再等任务退出——receiver 任务可能正阻塞在 recvfrom，
   * netconn 在其脚下被释放→pbuf_free 踩已释放 netbuf→空函数指针。改为先等退出
   * （RCVTIMEO 100ms 保证 ≤~200ms 自醒），退出后才 close；超时不关只告警
   * （fd 泄漏可接受，UAF 崩溃不可接受）。 */
  if (!realtime_wait_for_tasks_stopped(state, 40)) {
    ESP_LOGW(
        TAG,
        "Audio receiver task did not exit within timeout; skip socket close");
    return;
  }

  if (state->data_socket > 0) {
    close(state->data_socket);
    state->data_socket = 0;
  }
  if (state->control_socket > 0) {
    close(state->control_socket);
    state->control_socket = 0;
  }
}

static uint16_t realtime_get_port(audio_stream_t *stream) {
  audio_receiver_state_t *state = audio_stream_state(stream);
  return state->data_port;
}

static bool realtime_is_running(audio_stream_t *stream) {
  return stream->running;
}

static void realtime_destroy(audio_stream_t *stream) {
  if (!stream) {
    return;
  }

  realtime_stop(stream);
  audio_receiver_state_t *state = audio_stream_state(stream);
  if (state->task_handle || state->control_task_handle) {
    ESP_LOGW(TAG, "Leaking realtime stream because task shutdown timed out");
    return;
  }
  free(stream);
}

const audio_stream_ops_t audio_stream_realtime_ops = {
    .start = realtime_start,
    .stop = realtime_stop,
    .receive_packet = NULL,
    .decrypt_payload = NULL,
    .get_port = realtime_get_port,
    .is_running = realtime_is_running,
    .destroy = realtime_destroy};
