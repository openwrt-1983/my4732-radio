#include "LogGate.h" /* 2.26.13 global log gate */
#include "rtsp_server.h"

#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "audio_receiver.h"
#include "audio_output.h"
#include "esp_heap_caps.h"
#include "ap_mem.h" /* 会话缓冲 PSRAM 优先（数据专用；栈禁入 PSRAM） */
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "rtsp_conn.h"
#include "rtsp_crypto.h"
#include "rtsp_handlers.h"
#include "rtsp_message.h"
#include "ap_pool.h" /* 窗口池 slot0（v1.3 M2） */
#include "compat/ap_memprobe.h" /* 探针 v7 账闭合插桩 */

#include "ntp_clock.h"
#include "ptp_clock.h"
#include "rtsp_events.h"
#include "dacp_client.h"

static const char *TAG = "rtsp_server";

#define RTSP_PORT           7000
#define RTSP_BUFFER_INITIAL 4096
#define RTSP_BUFFER_LARGE   ((size_t)256 * 1024)

#define CLIENT_STACK_SIZE 8192
#define SERVER_STACK_SIZE 4096

static int server_socket = -1;
static TaskHandle_t server_task_handle = NULL;
static bool server_running = false;
/* §7.19 验收基建：accept 循环心跳（task 死=停走；CastSvc 健康日志判活） */
volatile uint32_t s_listen_hb_ms = 0;
uint32_t rtsp_server_heartbeat_ms(void) { return s_listen_hb_ms; }
bool rtsp_server_listening(void) { return server_running && server_socket >= 0; }
/* 会话准入水位门（音频推送终极形态方案 §7.1；CastSvc 注入，NULL=直通） */
static bool (*s_admit_fn)(void) = NULL;
void rtsp_server_set_admit(bool (*fn)(void)) { s_admit_fn = fn; }
/* 批4 v7 探针版的 boot-early 单块 client 池已被 ap_pool（ap_pool.h，窗口方案 v1.3
 * M2）取代：池生命周期=单会话（accept 切/关窗回收），本文件只消费 slot0。 */

// RTSP tasks are restartable. Use dynamic TCB allocation so
// reconnect/start-stop paths cannot reuse static task memory before FreeRTOS
// idle finishes deletion.

// Client slot for tracking connections
typedef struct {
  rtsp_conn_t *conn;
  TaskHandle_t task;
  int socket;
  volatile bool should_stop;
  volatile bool is_old; // Marked as old client being killed
} client_slot_t;

static client_slot_t clients[2] = {0}; // Current and old
static int current_slot = 0;

/* 断开当前 RTSP 客户端（§7.3 抢占 DL 方向；互审 P1-1）：abortSession 只停输出
 * 面不收会话内存——真释放靠 should_stop+shutdown 触发 client 任务走既有 cleanup
 * （audio_recv/ctrl/rtsp client 任务+套接字全收）。与旧槽收尾同款动作，无连接
 * 时 no-op。任务退出与 DISCONNECTED 事件在 client 任务上下文异步完成。 */
void rtsp_server_drop_clients(void) {
  for (int i = 0; i < 2; i++) {
    if (clients[i].task != NULL) {
      clients[i].should_stop = true;
      if (clients[i].socket >= 0) {
        shutdown(clients[i].socket, SHUT_RDWR);
      }
    }
  }
}

/* §7.24 P0-1：在途 client 任务数。cleanup 路径统一把 task 置 NULL（见本文件
 * 196/224/458/496 行），故该计数归零=会话任务全部退场（栈/套接字已收）。 */
uint8_t rtsp_server_client_count(void) {
  uint8_t n = 0;
  for (int i = 0; i < 2; i++)
    if (clients[i].task != NULL)
      n++;
  return n;
}

// Flag set by the play/pause button to tell the grace period loop
// to send a DACP resume command and keep waiting for reconnect.
static volatile bool s_resume_requested = false;

// Public API for volume control
void airplay_set_volume(float volume_db) {
  client_slot_t *c = &clients[current_slot];
  if (c->conn && !c->is_old) {
    rtsp_conn_set_volume(c->conn, volume_db);
  }
}

int32_t airplay_get_volume_q15(void) {
  client_slot_t *c = &clients[current_slot];
  if (c->conn && !c->is_old) {
    return rtsp_conn_get_volume_q15(c->conn);
  }
  return 16384; // 50% volume for new clients
}

void rtsp_server_request_resume(void) {
  s_resume_requested = true;
}

// Helper to grow buffer
static uint8_t *grow_buffer(uint8_t *old_buf, size_t old_size, size_t new_size,
                            size_t data_len) {
  (void)old_size;
  uint8_t *new_buf =
      heap_caps_malloc(new_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!new_buf) {
    new_buf = malloc(new_size);
  }
  if (!new_buf) {
    return NULL;
  }
  if (old_buf && data_len > 0) {
    memcpy(new_buf, old_buf, data_len);
  }
  free(old_buf);
  return new_buf;
}

// Process buffered RTSP requests
static void process_rtsp_buffer(client_slot_t *slot, uint8_t *buffer,
                                size_t *buf_len) {
  while (*buf_len > 0 && !slot->should_stop) {
    const uint8_t *header_end = rtsp_find_header_end(buffer, *buf_len);
    if (!header_end) {
      /* 2.23.130：有字节但拼不出完整 RTSP 头=二进制帧/半包——5s 限频告警，
       * 消除「收到但静默堆积」盲区（此前该路径完全无日志） */
      static int64_t s_lastStallUs = 0;
      int64_t nowUs = esp_timer_get_time();
      if (nowUs - s_lastStallUs >= 5000000) {
        s_lastStallUs = nowUs;
        char head[33];
        size_t n = *buf_len < sizeof(head) - 1 ? *buf_len : sizeof(head) - 1;
        for (size_t i = 0; i < n; i++) {
          char c = (char)buffer[i];
          head[i] = (c >= 32 && c < 127) ? c : '.';
        }
        head[n] = '\0';
        LOG_CPRINTF("[rtsp] unparsed %u bytes stuck: %s\n", (unsigned)*buf_len, head);
      }
      break;
    }

    size_t header_len = (size_t)(header_end - buffer) + 4;
    char *header_str = ap_psram_malloc(header_len + 1);
    if (!header_str) {
      *buf_len = 0;
      break;
    }
    memcpy(header_str, buffer, header_len);
    header_str[header_len] = '\0';

    int content_len = rtsp_parse_content_length(header_str);
    if (content_len < 0) {
      content_len = 0;
    }

    size_t total_len = header_len + (size_t)content_len;
    if (total_len > RTSP_BUFFER_LARGE || *buf_len < total_len) {
      free(header_str);
      if (total_len > RTSP_BUFFER_LARGE) {
        *buf_len = 0;
      }
      break;
    }

    // Null-terminate so strcasestr in parse_raw_header won't read past
    // the message boundary (buffer capacity > total_len).
    uint8_t saved = buffer[total_len];
    buffer[total_len] = '\0';
    rtsp_dispatch(slot->socket, slot->conn, buffer, total_len);
    buffer[total_len] = saved;
    free(header_str);

    if (*buf_len > total_len) {
      memmove(buffer, buffer + total_len, *buf_len - total_len);
    }
    *buf_len -= total_len;
  }
}

// Client task
static void client_task(void *pvParameters) {
  int slot_idx = (int)(intptr_t)pvParameters;
  client_slot_t *slot = &clients[slot_idx];

  // Create connection state
  rtsp_conn_t *conn = rtsp_conn_create();
  if (!conn) {
    ESP_LOGE(TAG, "Failed to create connection state");
    close(slot->socket);
    slot->socket = -1;
    slot->task = NULL;
    vTaskDelete(NULL);
    return;
  }
  slot->conn = conn;

  // Get client IP address for timing requests
  struct sockaddr_in peer_addr;
  socklen_t peer_len = sizeof(peer_addr);
  if (getpeername(slot->socket, (struct sockaddr *)&peer_addr, &peer_len) ==
      0) {
    conn->client_ip = peer_addr.sin_addr.s_addr;
    ESP_LOGI(TAG, "Client IP: %u.%u.%u.%u",
             (unsigned int)(conn->client_ip & 0xFF),
             (unsigned int)((conn->client_ip >> 8) & 0xFF),
             (unsigned int)((conn->client_ip >> 16) & 0xFF),
             (unsigned int)((conn->client_ip >> 24) & 0xFF));
  }

  // Allocate buffer
  size_t buf_capacity = RTSP_BUFFER_INITIAL;
  uint8_t *buffer = ap_psram_malloc(buf_capacity); /* 请求缓冲会经 grow_buffer 长到数 KB */
  if (!buffer) {
    ESP_LOGE(TAG, "Failed to allocate buffer");
    rtsp_conn_free(conn);
    slot->conn = NULL;
    close(slot->socket);
    slot->socket = -1;
    slot->task = NULL;
    vTaskDelete(NULL);
    return;
  }

  size_t buf_len = 0;

  // Socket timeout for stop signal responsiveness
  struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
  setsockopt(slot->socket, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

  // Disable Nagle: RTSP control commands (volume, pause) are tiny and must
  // not wait for coalescing/delayed-ACK, which adds tens to hundreds of ms of
  // latency to every command on this connection.
  int nodelay = 1;
  setsockopt(slot->socket, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

  while (server_running && !slot->should_stop) {
    if (conn->encrypted_mode) {
      // Encrypted mode
      while (server_running && conn->encrypted_mode && !slot->should_stop) {
        if (buf_len >= buf_capacity - 1024) {
          size_t new_cap = buf_capacity < RTSP_BUFFER_LARGE ? RTSP_BUFFER_LARGE
                                                            : buf_capacity * 2;
          if (new_cap > RTSP_BUFFER_LARGE) {
            goto cleanup;
          }
          uint8_t *new_buf =
              grow_buffer(buffer, buf_capacity, new_cap, buf_len);
          if (!new_buf) {
            goto cleanup;
          }
          buffer = new_buf;
          buf_capacity = new_cap;
        }

        int block_len = rtsp_crypto_read_block(
            slot->socket, conn, buffer + buf_len, buf_capacity - buf_len);
        if (block_len == -2) {
          /* 2.23.130：would-block（与明文分支同款心跳探针+节流） */
          static int64_t s_lastIdleUs[2] = {0, 0};
          int64_t nowUs = esp_timer_get_time();
          if (nowUs - s_lastIdleUs[slot_idx] >= 10000000) {
            s_lastIdleUs[slot_idx] = nowUs;
            LOG_CPRINTF("[rtsp] slot%d idle wait enc (paused=%d buf=%u)\n",
                   slot_idx, (int)conn->stream_paused, (unsigned)buf_len);
          }
          vTaskDelay(pdMS_TO_TICKS(20));
          continue;
        }
        if (block_len <= 0) {
          goto cleanup; /* 2.23.130：EOF/错误一律清理（不再看 stale errno——
                           原判据把对端关闭误判为等待=僵尸 slot，互审 P1-3） */
        }

        buf_len += (size_t)block_len;
        process_rtsp_buffer(slot, buffer, &buf_len);
      }
      goto cleanup;
    }

    // Plain-text mode
    if (buf_len >= buf_capacity - 1024) {
      size_t new_cap = buf_capacity < RTSP_BUFFER_LARGE ? RTSP_BUFFER_LARGE
                                                        : buf_capacity * 2;
      if (new_cap > RTSP_BUFFER_LARGE) {
        break;
      }
      uint8_t *new_buf = grow_buffer(buffer, buf_capacity, new_cap, buf_len);
      if (!new_buf) {
        break;
      }
      buffer = new_buf;
      buf_capacity = new_cap;
    }

    /* 2.23.129：阻塞 recv 改 MSG_DONTWAIT 轮询（118/119 同族实锤——本固件预编译
     * lwip 阻塞读长期等待后连数据到达都可能不唤醒：暂停再恢复的手机信令到达也
     * 无人处理=「暂停后无法恢复/切节目播放不了」）。20ms 轮询；EOF/错误照常清理。 */
    ssize_t recv_len = recv(slot->socket, buffer + buf_len,
                            buf_capacity - buf_len, MSG_DONTWAIT);
    if (recv_len <= 0) {
      if (recv_len < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        /* 2.23.130 恢复取证：暂停等待期每 10s 一条心跳（任务/连接双活证明；
         * 用户按播放/切节目后若仍只有心跳行、无信令打印=手机端未发任何字节） */
        {
          static int64_t s_lastIdleUs = 0;
          int64_t nowUs = esp_timer_get_time();
          if (nowUs - s_lastIdleUs >= 10000000) {
            s_lastIdleUs = nowUs;
            LOG_CPRINTF("[rtsp] slot%d idle wait (paused=%d buf=%u)\n", slot_idx,
                   (int)slot->conn->stream_paused, (unsigned)buf_len);
          }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
        continue;
      }
      break;
    }
    /* 2.23.130 字节级探针：收到即打首部原文（限 2s/条）——未知方法/二进制帧/
     * 解析失败在下轮日志零盲区（handler 打印只覆盖已知方法） */
    {
      static int64_t s_lastRxLogUs = 0;
      int64_t nowUs = esp_timer_get_time();
      if (nowUs - s_lastRxLogUs >= 2000000) {
        s_lastRxLogUs = nowUs;
        char head[49];
        size_t n = (size_t)recv_len < sizeof(head) - 1 ? (size_t)recv_len
                                                       : sizeof(head) - 1;
        for (size_t i = 0; i < n; i++) {
          char c = (char)buffer[buf_len + i];
          head[i] = (c == '\r' || c == '\n') ? '|' : (c >= 32 && c < 127 ? c : '.');
        }
        head[n] = '\0';
        LOG_CPRINTF("[rtsp] slot%d rx %d bytes: %s\n", slot_idx, (int)recv_len, head);
      }
    }
    buf_len += (size_t)recv_len;
    process_rtsp_buffer(slot, buffer, &buf_len);
  }

cleanup:
  ESP_LOGI(TAG, "Client slot %d disconnected", slot_idx);
  free(buffer);
  close(slot->socket);
  slot->socket = -1;

  // Immediate: stop audio and NTP
  audio_receiver_stop();
  audio_output_flush();
  ntp_clock_stop();

  bool has_dacp_remote = conn && conn->protocol_version == 1 &&
                         conn->dacp_id[0] != '\0' &&
                         conn->active_remote[0] != '\0';

  // iOS v1 pause handling needs DACP to distinguish pause from disconnect.
  // Third-party RAOP clients often have no DACP remote; disconnect them
  // immediately instead of delaying slot cleanup with an iOS-only grace path.
  if (has_dacp_remote) {
    if (!slot->should_stop) {
      s_resume_requested = false;
      rtsp_events_emit(RTSP_EVENT_PAUSED, NULL);

      // Phase 1: let mDNS settle (3 s), but exit early on resume or reconnect
      for (int i = 0; i < 6 && !slot->should_stop; i++) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if (s_resume_requested) {
          ESP_LOGI(TAG,
                   "Resume requested during Phase 1 — skipping to Phase 2");
          break;
        }
      }

      // Phase 2: wait for reconnect as long as DACP service is advertised.
      // Re-probe every ~5 s. The phone unadvertises the service when the
      // user switches away, so disappearance = genuine disconnect.
      if (!slot->should_stop) {
        bool stay = dacp_probe_service() || s_resume_requested;
        if (s_resume_requested) {
          s_resume_requested = false;
          ESP_LOGI(TAG, "Resume requested via button — waiting for reconnect");
          stay = true;
        }
        if (stay) {
          ESP_LOGI(TAG, "DACP still advertised — waiting for reconnect");
        }
        while (stay && !slot->should_stop) {
          // Wait 5 s between probes (10 × 500 ms), checking flags each tick
          for (int i = 0; i < 10 && !slot->should_stop; i++) {
            vTaskDelay(pdMS_TO_TICKS(500));
            if (s_resume_requested) {
              s_resume_requested = false;
              ESP_LOGI(TAG,
                       "Resume requested via button — extending grace period");
            }
          }
          if (slot->should_stop) {
            break;
          }
          // Re-probe: still advertised?
          stay = dacp_probe_service();
          if (stay) {
            ESP_LOGD(TAG, "DACP still advertised — continuing wait");
          } else {
            ESP_LOGI(TAG, "DACP service gone — genuine disconnect");
          }
        }
      }

      if (slot->is_old) {
        // New client connected during grace period — treat as reconnect
        ESP_LOGI(TAG, "Client reconnected during grace period");
      } else {
        ESP_LOGI(TAG, "Grace period expired — full disconnect");
        dacp_clear_session();
        rtsp_events_emit(RTSP_EVENT_DISCONNECTED, NULL);
      }
    } else {
      // Forcefully stopped (server shutdown or replaced by new client)
      dacp_clear_session();
      if (!slot->is_old) /* 码审 P1-3：被替换的旧槽不发 DISCONNECTED（grace 分支
                            is_old 先例同款）——旧 cleanup 晚于新会话首条 metadata
                            落地会把新标题清空（接收端 apMetaClear 误触发） */
        rtsp_events_emit(RTSP_EVENT_DISCONNECTED, NULL);
    }
  } else {
    // v2 / unknown — no grace period, clear immediately.
    dacp_clear_session();
    if (!slot->is_old) /* 同上：v2 被替换路径 */
      rtsp_events_emit(RTSP_EVENT_DISCONNECTED, NULL);
  }

  // When being replaced by a new client (is_old), skip global state changes —
  // the new session's SETUP already manages PTP and the event port task.
  // 2026-11-06（互审 P0-2）：原 ptp_clock_init() 删除——PTP 生命周期唯一由门面
  // 管（PLAYING 建/DISCONNECTED 收）；此处无条件复活会让 DISCONNECTED 的回收
  // 归零+每会话多 1s 阻塞（轻量化批1）。
  if (!slot->is_old) {
    rtsp_stop_event_port_task();
    rtsp_stop_data_stream_channel(); /* 2.26.5：type130 数据通道随会话收口 */
  } else if (rtsp_event_port_listen_socket() >= 0 &&
             rtsp_event_port_listen_socket() == conn->event_socket) {
    // Old task still using our socket — stop it before closing
    rtsp_stop_event_port_task();
  }

  if (conn->event_socket >= 0) {
    close(conn->event_socket);
    conn->event_socket = -1;
  }

  rtsp_conn_cleanup(conn);
  rtsp_conn_free(conn);

  slot->conn = NULL;
  slot->socket = -1;
  slot->task = NULL;
  slot->should_stop = false;
  slot->is_old = false;

  /* 2.23.111 栈高水位回传（自适应降档的精裁依据） */
  LOG_CPRINTF("[AirPlay] client task exit: stack hwm=%u\n",
         (unsigned)uxTaskGetStackHighWaterMark(NULL));
  ap_pool_disclaim(0); /* 窗口池 slot0 释放登记（静态创建时）；动态创建无副作用 */
  vTaskDelete(NULL);
}

// Signal old client to stop (non-blocking)
static void signal_old_client_stop(int old_slot) {
  client_slot_t *old = &clients[old_slot];
  if (old->task == NULL) {
    return;
  }

  ESP_LOGI(TAG, "Signaling old client to stop");
  old->is_old = true;
  old->should_stop = true;

  // Shutdown socket to unblock recv
  if (old->socket >= 0) {
    shutdown(old->socket, SHUT_RDWR);
  }
  // Task will clean itself up
}

static void server_task(void *pvParameters) {
  (void)pvParameters;

  struct sockaddr_in server_addr, client_addr;
  socklen_t client_addr_len = sizeof(client_addr);

  // Initialize slots
  for (int i = 0; i < 2; i++) {
    clients[i].socket = -1;
    clients[i].conn = NULL;
    clients[i].task = NULL;
    clients[i].should_stop = false;
    clients[i].is_old = false;
  }

  server_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (server_socket < 0) {
    ESP_LOGE(TAG, "Failed to create socket: %d", errno);
    server_task_handle = NULL;
    vTaskDelete(NULL);
    return;
  }

  int opt = 1;
  setsockopt(server_socket, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

  memset(&server_addr, 0, sizeof(server_addr));
  server_addr.sin_family = AF_INET;
  server_addr.sin_addr.s_addr = htonl(INADDR_ANY);
  server_addr.sin_port = htons(RTSP_PORT);

  if (bind(server_socket, (struct sockaddr *)&server_addr,
           sizeof(server_addr)) < 0) {
    ESP_LOGE(TAG, "Failed to bind: %d", errno);
    close(server_socket);
    server_socket = -1;
    server_task_handle = NULL;
    vTaskDelete(NULL);
    return;
  }

  if (listen(server_socket, 5) < 0) {
    ESP_LOGE(TAG, "Failed to listen: %d", errno);
    close(server_socket);
    server_socket = -1;
    server_task_handle = NULL;
    vTaskDelete(NULL);
    return;
  }

  /* 2.23.130：accept 改非阻塞+轮询——与 slot recv（129）/buffered accept 同族防制：
   * 本固件 lwip 阻塞等待长期后连数据到达都可能不唤醒（118 实锤），手机暂停后
   * TEARDOWN+重连（恢复/切节目的重建路径）到达时 accept 必须能醒 */
  {
    int fl = fcntl(server_socket, F_GETFL, 0);
    if (fl < 0 || fcntl(server_socket, F_SETFL, fl | O_NONBLOCK) < 0) {
      ESP_LOGW(TAG, "O_NONBLOCK set failed: %d（accept 退回阻塞模式）", errno);
    }
  }

  ESP_LOGI(TAG, "RTSP server listening on port %d", RTSP_PORT);
  server_running = true;

  while (server_running) {
    s_listen_hb_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    int new_socket = accept(server_socket, (struct sockaddr *)&client_addr,
                            &client_addr_len);
    if (new_socket < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        vTaskDelay(pdMS_TO_TICKS(100)); /* 2.23.130：非阻塞轮询节流 */
        continue;
      }
      if (server_running) {
        ESP_LOGE(TAG, "Failed to accept: %d", errno);
      }
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }

    /* 准入水位门：不过门即拒绝（close），手机端显示无法连接——低内存窗口
     * 不建 client 任务不分配（135 栈溢出/111 三档全败的事前防线） */
    if (s_admit_fn && !s_admit_fn()) {
      ESP_LOGW(TAG, "admit reject: low mem");
      close(new_socket);
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }
    /* 互审 P1-3：钩子可阻塞秒级（抢占拆解轮询），期间 stop 可能已收摊——
     * 不复查就建 client 任务，cleanup 会复活刚停掉的 PTP/资源（2.23.132 回归） */
    if (!server_running) {
      close(new_socket);
      break;
    }

    ESP_LOGI(TAG, "New client connected");

    // Find slot for new client (alternate between 0 and 1)
    int new_slot = 1 - current_slot;

    // If new slot still has a running task, wait for it to fully exit.
    // With static TCBs we MUST NOT reuse until the old task is deleted.
    if (clients[new_slot].task != NULL) {
      clients[new_slot].should_stop = true;
      if (clients[new_slot].socket >= 0) {
        shutdown(clients[new_slot].socket, SHUT_RDWR);
      }
      /* 2.23.109：等待预算 3s→15s——旧任务退出链含 DACP mDNS 探测（可阻塞数秒）
       * 与三源仲裁（≤0.5s），3s 不够会把新连接 close 掉=真机「第一次连上后面
       * 全部无法连接」；accept 循环等得起（其余新连接在 TCP backlog 排队） */
      int timeout = 150; // 15 seconds max
      while (clients[new_slot].task != NULL && timeout > 0) {
        vTaskDelay(pdMS_TO_TICKS(100));
        timeout--;
      }
      if (clients[new_slot].task != NULL) {
        ESP_LOGE(TAG, "Slot %d task did not exit in time", new_slot);
        close(new_socket);
        continue;
      }
    }
    // Signal old client to stop (in background)
    signal_old_client_stop(current_slot);

    // Setup new slot
    clients[new_slot].socket = new_socket;
    clients[new_slot].should_stop = false;
    clients[new_slot].is_old = false;

    // Start new client task immediately.
    clients[new_slot].task = NULL;
    /* 2.23.111：内部堆贴线（空闲 ~39K 且碎片化，最大块 <8K）时 8192 栈创建
     * 必败=真机「Failed to create client task」刷屏+新连接全拒。自适应降档：
     * 8192→6144→5120，选中值+高水位打印（任务退出时）供后续精裁。 */
    {
      /* 2.23.131：加 4096 末档——小时级播放+切网收后内部堆仅 ~37K 且碎片化
       * （真机 130：三档全败=新连接全拒「回来连不上」）。client 任务实际用量
       * 小（同族 audio_recv 12K 栈 HWM 10308=仅用 ~2K），4096 安全；退出 HWM
       * 打印已有，持续回传供后续精裁。 */
      static const size_t kStackLadder[] = {6144, 4096}; /* 批2 W4（2026-11-06）：首档 8192→6144/末档 4096——exit HWM 实测 2736~2740（三档全存），6144 留 2.2×；每会话省 2~4K 连续块 */
      /* 窗口池态（ap_pool slot0，v1.3 M2）：静态创建，accept 零大块切（批4 v7b
       * 实证 largest 7,668 保持不切）；池不在（非窗口）→ 原动态梯（既有行为）。 */
      if (ap_pool_intact() && ap_pool_stack(0) != NULL) {
        clients[new_slot].task = xTaskCreateStatic(
            client_task, "rtsp_client", ap_pool_stack_words(0),
            (void *)(intptr_t)new_slot, 5,
            ap_pool_stack(0), ap_pool_tcb(0));
        if (clients[new_slot].task != NULL) {
          ap_pool_claim(0, clients[new_slot].task);
          LOG_CPRINTF("[AirPlay] client task from pool (6144, heap untouched)\n");
          APMEM("post-client-pool");
          current_slot = new_slot;
          /* 2.26.1 根修（v4 真机取证）：CLIENT_CONNECTED 事件从未发射 →
           * AirPlay::clientConnected() 全程 false → accept→RECORD 窗内
           * cast_airplay_owning() 假 → 网收页 heal 复活（page_enter 内
           * cast_arb_take(NET) 踢客户端）=AP 会话在握手期被自家 heal 干掉
           * （真机：RECORD 收到→local takeover clients=1→client disconnected）。
           * 与 AirPlay.cpp 事件语义（accept 全程 s_clientConnected=true）对齐。 */
          rtsp_events_emit(RTSP_EVENT_CLIENT_CONNECTED, NULL);
          continue;
        }
        ESP_LOGE(TAG, "client pool create failed, fallback dynamic");
      }
      size_t pick;
      for (pick = 0; pick < sizeof(kStackLadder) / sizeof(kStackLadder[0]);
           pick++) {
        clients[new_slot].task = NULL;
        if (xTaskCreate(client_task, "rtsp_client", kStackLadder[pick],
                        (void *)(intptr_t)new_slot, 5,
                        &clients[new_slot].task) == pdPASS &&
            clients[new_slot].task != NULL) {
          if (pick > 0) {
            LOG_CPRINTF("[AirPlay] client task stack derated to %u\n",
                   (unsigned)kStackLadder[pick]);
          }
          break;
        }
      }
      if (clients[new_slot].task == NULL) {
        /* 2.23.131：全败时打内存剖面——区分「总量枯竭」vs「碎片化」，
         * 供后续是否引入 PSRAM 栈/归还策略的裁决 */
        ESP_LOGE(TAG,
                 "Failed to create client task (free=%lu largest=%lu)",
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned long)heap_caps_get_largest_free_block(
                     MALLOC_CAP_INTERNAL));
        close(new_socket);
        clients[new_slot].socket = -1;
      } else {
        current_slot = new_slot;
        rtsp_events_emit(RTSP_EVENT_CLIENT_CONNECTED, NULL); /* 2.26.1：动态梯成功同样上报 */
      }
    }
  }

  // Stop all clients
  for (int i = 0; i < 2; i++) {
    if (clients[i].task != NULL) {
      clients[i].should_stop = true;
      if (clients[i].socket >= 0) {
        shutdown(clients[i].socket, SHUT_RDWR);
      }
    }
  }

  vTaskDelay(pdMS_TO_TICKS(500));

  if (server_socket >= 0) {
    close(server_socket);
    server_socket = -1;
  }

  ap_pool_disclaim(5); /* 窗口池 slot5 释放登记（静态创建时）；动态无副作用 */
  server_task_handle = NULL;
  vTaskDelete(NULL);
}

static bool rtsp_server_wait_for_task_stopped(int timeout_ticks) {
  while (server_task_handle != NULL && timeout_ticks-- > 0) {
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  return server_task_handle == NULL;
}

esp_err_t rtsp_server_start(void) {
  if (server_task_handle != NULL) {
    if (server_running) {
      return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGW(TAG, "RTSP server task still stopping, waiting");
    if (!rtsp_server_wait_for_task_stopped(40)) {
      ESP_LOGE(TAG, "Previous RTSP server task did not stop");
      return ESP_ERR_INVALID_STATE;
    }
  }

  /* 窗口池态（slot5，v1.3 M2/R5 三块打包布局）：静态创建免切原生 largest
   * （server 起在 cut 之后——listener 先起会把 rcTask 洞吃掉 4.4K）；池不在→动态 */
  if (ap_pool_intact() && ap_pool_stack(5) != NULL) {
    server_task_handle = xTaskCreateStatic(
        server_task, "rtsp_server", ap_pool_stack_words(5), NULL, 5,
        ap_pool_stack(5), ap_pool_tcb(5));
    if (server_task_handle != NULL) {
      ap_pool_claim(5, server_task_handle);
      LOG_CPRINTF("[AirPlay] rtsp_server from pool (4096, heap untouched)\n");
      return ESP_OK;
    }
    ESP_LOGE(TAG, "server pool create failed, fallback dynamic");
  }
  BaseType_t task_ret =
      xTaskCreate(server_task, "rtsp_server", SERVER_STACK_SIZE, NULL, 5,
                  &server_task_handle);
  if (task_ret != pdPASS || server_task_handle == NULL) {
    return ESP_FAIL;
  }

  return ESP_OK;
}

void rtsp_server_stop(void) {
  server_running = false;

  if (server_socket >= 0) {
    shutdown(server_socket, SHUT_RDWR);
    close(server_socket);
    server_socket = -1;
  }

  if (server_task_handle != NULL) {
    if (!rtsp_server_wait_for_task_stopped(40)) {
      ESP_LOGW(TAG, "RTSP server task did not exit within timeout");
    }
  }
}
