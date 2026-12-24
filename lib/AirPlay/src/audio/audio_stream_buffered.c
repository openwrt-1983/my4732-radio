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
#include "audio_output.h" /* 2.26.4：buffered 模式输出泵（audio_output_pump/is_started） */

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ptp_clock.h"

#include "audio_crypto.h"
#include "network/socket_utils.h"

#define BUFFERED_AUDIO_PACKET_SIZE 8192
#define AUDIO_BUFFERED_STACK_SIZE  6144

static const char *TAG = "audio_buf";

// Read exact number of bytes, but keep waiting on timeout if paused
// Returns: positive = bytes read, 0 = connection closed, -1 = error
static ssize_t read_exact(audio_stream_t *stream, audio_receiver_state_t *state,
                          int sock, uint8_t *buf, size_t len) {
  size_t total = 0;
  while (total < len && stream->running) {
    /* 2.23.122 V2 取证：1Hz 统计（非阻塞轮询下必然到达；静默=TCP 无数据）
     * rx/dec/drop/缓冲深度/PTP 锁定一次看全 V2 音频链 */
    {
      static int64_t s_lastUs = 0;
      int64_t nowUs = esp_timer_get_time();
      if (nowUs - s_lastUs >= 1000000) {
        s_lastUs = nowUs;
        /* dec=入队 PCM 块数（非包数：1024 样本/包拆 352+352+320=3 块，口径注意）；
         * mm=解码样本数≠包 RTP 时长截断计数；ov=队列满静默逐出计数（2.23.127） */
        LOG_CPRINTF("[buf] rx=%u dec=%u drop=%u q=%d ptp=%d mm=%u ov=%u late=%u\n",
               (unsigned)state->stats.packets_received,
               (unsigned)state->stats.packets_decoded,
               (unsigned)state->stats.packets_dropped,
               (int)audio_buffer_get_frame_count(&state->buffer),
               (int)ptp_clock_is_locked(),
               (unsigned)state->stats.span_mismatch,
               (unsigned)state->stats.buffer_overruns,
               (unsigned)state->stats.late_frames);
      }
    }
    ssize_t n = recv(sock, buf + total, len - total, MSG_DONTWAIT);
    if (n > 0) {
      total += (size_t)n;
    } else if (n == 0) {
      // Connection closed by peer
      ESP_LOGI(TAG, "Buffered audio connection closed by peer");
      return 0;
    } else {
      // n < 0: error or timeout
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        // 2.23.122：非阻塞轮询（原阻塞读依赖失效的 lwip 超时语义）——
        // 暂停态同样保活连接，持续等新数据
        vTaskDelay(pdMS_TO_TICKS(2));
        continue;
      }
      ESP_LOGE(TAG, "Buffered audio recv error: %d", errno);
      return -1;
    }
  }
  return stream->running ? (ssize_t)total : -1;
}

/* 2.26.4 P0：AirPlay2（TCP buffered）输出泵。2.25.30 把原 ap_play 任务并入
 * realtime receiver_task 时，本模式没有 receiver_task → 解码后的 PCM 环只进
 * 不出：iPhone 真推日志 [buf] q 无界增长、无 [out] 1Hz 行、进度条正常但完全
 * 无声（真机实锤）。在本任务每轮收包前把环内块写 I2S，写阻塞即自然限速；
 * TCP 背压继续由 audio_buffer_is_nearly_full 承担。
 *
 * 2.26.6 P0（iPhone 真机 TWDT+LoadProhibited 双崩根修）：排空循环必须
 * ①随 stream->running 立即退出——否则停止时任务卡在环上，buffered_stop 等
 * 2s 超时后 conn 被释放、任务在已释放内存上继续跑 = 任务链表写坏 → 新客户端
 * 一连即 SysTick LoadProhibited 重启；②单轮排空设上限——时间轴拒发的旧帧
 * read 永不消费（dec 卡死/dry=44 形态），无上限循环=100% 空转 → task_wdt
 * abort。上限 8 块≈本轮收包的解码产出量，正常播放不受影响。 */
#define AP_PUMP_DRAIN_MAX 8
static bool buffered_pump_output(audio_stream_t *stream,
                                 audio_receiver_state_t *state) {
  if (!audio_output_is_started()) {
    return true; /* PLAYING 尚未建立输出：先收着，建立后下一轮排空 */
  }
  int drained = 0;
  while (stream->running && audio_buffer_get_frame_count(&state->buffer) > 0) {
    if (!audio_output_pump()) {
      return false; /* 通道已非本会话（抢占停车）或写停顿超限 */
    }
    if (++drained >= AP_PUMP_DRAIN_MAX) {
      break; /* 旧帧拒发场景防空转；下轮外循环继续（外层有 vTaskDelay 让出） */
    }
  }
  return true;
}

static void buffered_audio_task(void *pvParameters) {
  audio_stream_t *stream = (audio_stream_t *)pvParameters;
  audio_receiver_state_t *state = audio_stream_state(stream);

  while (stream->running) {
    struct sockaddr_in client_addr;
    socklen_t addr_len = sizeof(client_addr);

    int client_sock = accept(state->buffered_listen_socket,
                             (struct sockaddr *)&client_addr, &addr_len);
    if (client_sock < 0) {
      if (errno != EAGAIN && errno != EWOULDBLOCK && stream->running) {
        ESP_LOGE(TAG, "Buffered audio accept error: %d", errno);
      }
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }

    state->buffered_client_socket = client_sock;

    struct timeval tv = {.tv_sec = 30, .tv_usec = 0};
    setsockopt(client_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    // Socket receive buffer: match lwIP's TCP receive window so the kernel
    // buffer can hold exactly what the TCP window allows in flight.  A larger
    // SO_RCVBUF (e.g. the old 65536) accumulates stale audio data that must
    // drain through the RTP gates on every track skip, adding transition
    // latency.  Keeping it at TCP_WND ties both knobs to a single sdkconfig
    // value (CONFIG_LWIP_TCP_WND_DEFAULT).
    int rcvbuf = CONFIG_LWIP_TCP_WND_DEFAULT;
    setsockopt(client_sock, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

    uint8_t *packet = state->buffered_recv_buffer;
    if (!packet) {
      packet = heap_caps_malloc(BUFFERED_AUDIO_PACKET_SIZE,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!packet) {
        packet = malloc(BUFFERED_AUDIO_PACKET_SIZE);
      }
      if (!packet) {
        ESP_LOGE(TAG, "Failed to allocate buffered audio packet buffer");
        close(client_sock);
        state->buffered_client_socket = -1;
        continue;
      }
      state->buffered_recv_buffer = packet;
    }

    while (stream->running) {
      /* 2.26.4：先把上一轮解码出的 PCM 全部写 I2S（I2S 写阻塞=实时限速）。
       * 必须放在 nearly-full 等待之前——否则队列满时本任务只 delay 不消费=
       * 永久死锁（这正是此前 buffered 无声的结构性根因）。 */
      if (!buffered_pump_output(stream, state)) {
        LOG_CPRINTF("[AirPlay] buffered output pump stop -> exit\n");
        break; /* 与 realtime receiver 同语义：输出非本会话即退收包循环 */
      }
      // Back-pressure: if buffer is nearly full, pause reading to let TCP
      // flow control slow down the sender. This prevents buffer overflow
      // and keeps frames in order.
      bool pumpOk = true;
      while (audio_buffer_is_nearly_full(&state->buffer) && stream->running) {
        vTaskDelay(pdMS_TO_TICKS(10));
        if (!buffered_pump_output(stream, state)) {
          pumpOk = false;
          break;
        }
      }
      if (!pumpOk || !stream->running) {
        break;
      }

      uint8_t len_buf[2];
      if (read_exact(stream, state, client_sock, len_buf, 2) != 2) {
        break;
      }

      uint16_t data_len = (uint16_t)((len_buf[0] << 8) | len_buf[1]);
      if (data_len < 2 || data_len > BUFFERED_AUDIO_PACKET_SIZE) {
        ESP_LOGW(TAG, "Invalid buffered audio packet length: %u", data_len);
        break;
      }

      size_t packet_len = data_len - 2;
      if (read_exact(stream, state, client_sock, packet, packet_len) !=
          (ssize_t)packet_len) {
        break;
      }

      state->stats.packets_received++;

      uint32_t seq_no = (packet[1] << 16) | (packet[2] << 8) | packet[3];
      uint32_t timestamp =
          (packet[4] << 24) | (packet[5] << 16) | (packet[6] << 8) | packet[7];

      // Drop stale pre-seek/old-track packets before AES and AAC work.  The
      // bytes still have to be drained from TCP (done above), but they no
      // longer consume decoder time or enter the PCM ring buffer.
      if (!audio_stream_accept_timestamp(state, timestamp)) {
        state->stats.packets_dropped++;
        continue;
      }

      uint8_t *decrypted = state->decrypt_buffer;
      size_t decrypt_capacity = state->decrypt_buffer_size;
      if (!decrypted) {
        decrypted = packet + 12;
        decrypt_capacity = packet_len > 12 ? packet_len - 12 : 0;
      }

      int decrypted_len = audio_crypto_decrypt_buffered(
          &stream->encrypt, packet, packet_len, decrypted, decrypt_capacity);
      if (decrypted_len < 0) {
        state->stats.decrypt_errors++;
        state->stats.packets_dropped++;
        continue;
      }

      state->stats.last_seq = (uint16_t)(seq_no & 0xFFFF);
      state->stats.last_timestamp = timestamp;

      state->blocks_read++;
      state->blocks_read_in_sequence++;

      if (!audio_stream_process_accepted_frame(state, timestamp, decrypted,
                                               (size_t)decrypted_len)) {
        state->stats.packets_dropped++;
      }
    }

    close(client_sock);
    state->buffered_client_socket = -1;
  }

  LOG_CPRINTF("[AirPlay] buff_audio exit: stack hwm=%u running=%d\n",
         (unsigned)uxTaskGetStackHighWaterMark(NULL), (int)stream->running);
  state->buffered_task_handle = NULL;
  vTaskDelete(NULL);
}

static bool buffered_wait_for_task_stopped(audio_receiver_state_t *state,
                                           int timeout_ticks) {
  while (state->buffered_task_handle && timeout_ticks-- > 0) {
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  return state->buffered_task_handle == NULL;
}

static esp_err_t buffered_start(audio_stream_t *stream, uint16_t port) {
  audio_receiver_state_t *state = audio_stream_state(stream);
  if (stream->running) {
    ESP_LOGI(TAG, "Buffered audio already running, continuing");
    return ESP_OK;
  }
  if (state->buffered_task_handle) {
    ESP_LOGW(TAG, "Buffered audio task still stopping, waiting");
    if (!buffered_wait_for_task_stopped(state, 20)) {
      ESP_LOGW(TAG, "Buffered audio task still active");
      return ESP_ERR_INVALID_STATE;
    }
  }

  uint16_t bound_port = port;
  state->buffered_listen_socket =
      socket_utils_bind_tcp_listener(port, 1, true, &bound_port);
  if (state->buffered_listen_socket < 0) {
    return ESP_FAIL;
  }
  state->buffered_port = bound_port;

  stream->running = true;

  state->buffered_task_handle = NULL;
  BaseType_t task_ret =
      xTaskCreate(buffered_audio_task, "buff_audio", AUDIO_BUFFERED_STACK_SIZE,
                  stream, 5, &state->buffered_task_handle);
  if (task_ret != pdPASS || !state->buffered_task_handle) {
    ESP_LOGE(TAG, "Failed to create buffered audio task");
    close(state->buffered_listen_socket);
    state->buffered_listen_socket = -1;
    stream->running = false;
    return ESP_FAIL;
  }

  // Worst-case memory snapshot: buffered streaming is the heaviest concurrent
  // load (WiFi + lwip + decoder + PCM ring, plus BT controller resident on
  // squeezeamp-bt).  Use this to size WiFi/TCP buffers without risking OOM.
  ESP_LOGI(TAG,
           "Buffered start: free heap %lu internal (largest block %lu), "
           "%lu SPIRAM",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

  return ESP_OK;
}

static void buffered_stop(audio_stream_t *stream) {
  audio_receiver_state_t *state = audio_stream_state(stream);
  if (!stream->running && !state->buffered_task_handle) {
    return;
  }

  stream->running = false;

  /* 2.23.108：与 realtime_stop 同修——不得在任务可能仍阻塞 recv 时 close。
   * TCP 用 shutdown 唤醒（不释放 netconn，recv 安全返回 0/错），等退出后再 close。 */
  if (state->buffered_client_socket > 0) {
    shutdown(state->buffered_client_socket, SHUT_RDWR);
  }
  if (state->buffered_listen_socket > 0) {
    shutdown(state->buffered_listen_socket, SHUT_RDWR);
  }

  if (!buffered_wait_for_task_stopped(state, 40)) {
    ESP_LOGW(TAG, "Buffered audio task did not exit within timeout; skip close");
    return;
  }

  if (state->buffered_client_socket > 0) {
    close(state->buffered_client_socket);
    state->buffered_client_socket = -1;
  }

  if (state->buffered_listen_socket > 0) {
    close(state->buffered_listen_socket);
    state->buffered_listen_socket = -1;
  }

  if (state->buffered_recv_buffer) {
    heap_caps_free(state->buffered_recv_buffer);
    state->buffered_recv_buffer = NULL;
  }

  state->buffered_port = 0;
}

static uint16_t buffered_get_port(audio_stream_t *stream) {
  audio_receiver_state_t *state = audio_stream_state(stream);
  return state->buffered_port;
}

static bool buffered_is_running(audio_stream_t *stream) {
  return stream->running;
}

static void buffered_destroy(audio_stream_t *stream) {
  if (!stream) {
    return;
  }

  buffered_stop(stream);
  audio_receiver_state_t *state = audio_stream_state(stream);
  if (state->buffered_task_handle) {
    ESP_LOGW(TAG, "Leaking buffered stream because task shutdown timed out");
    return;
  }
  free(stream);
}

const audio_stream_ops_t audio_stream_buffered_ops = {
    .start = buffered_start,
    .stop = buffered_stop,
    .receive_packet = NULL,
    .decrypt_payload = NULL,
    .get_port = buffered_get_port,
    .is_running = buffered_is_running,
    .destroy = buffered_destroy};
