#include "ros_camera.h"
#include "config/device_config.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "platform/camera_init.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rcl/rcl.h"
#include "rcl/error_handling.h"
#include "rmw_microros/continous_serialization.h"
#include "rmw_microros/rmw_microros.h"
#include "rosidl_runtime_c/string_functions.h"
#include "sensor_msgs/msg/compressed_image.h"
#include "uxr/client/config.h"
#include "network/retry.h"
#include "network/wifi_manager.h"

#if !defined(RMW_UXRCE_TRANSPORT_UDP) || !defined(UCLIENT_TWEAK_XRCE_WRITE_LIMIT)
#error "ROS camera requires UDP micro-ROS with support for writes larger than 64 KiB"
#endif

static const char *TAG = "ROS_CAMERA";
static TaskHandle_t s_task;

enum {
    AGENT_TIMEOUT_MS = 200,
    PING_INTERVAL_US = 2000000,
    FAILURE_LIMIT = 3,
    STATS_SECONDS = 5,
};

// The sole publisher runs synchronously on this task. The RMW calls this hook
// after writing the image, before waiting for the final delivery confirmation.
static int64_t s_serialized_us;

static void record_serialization(ucdrBuffer *buffer)
{
    s_serialized_us = ucdr_buffer_has_error(buffer) ? -1 : esp_timer_get_time();
}

typedef struct {
    int64_t start_us;
    int64_t get_us, age_us, publish_us, tail_us;
    unsigned over_budget;
    unsigned published, jpeg_bytes, samples;
    uint16_t publish_ms[30 * STATS_SECONDS + 1]; // 30 Hz configuration limit
    unsigned dropped, oversized, publish_fail, incomplete, ping_fail, sync_fail, sessions;
} camera_stats_t;

static int compare_ms(const void *a, const void *b)
{
    return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b;
}

static void log_stats(camera_stats_t *stats, int64_t now)
{
    int64_t elapsed = now - stats->start_us;
    if (elapsed < STATS_SECONDS * 1000000)
        return;
    wifi_ap_record_t ap;
    int rssi = wifi_manager_is_connected() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK
                   ? ap.rssi : 0;
    multi_heap_info_t ram;
    heap_caps_get_info(&ram, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    unsigned n = stats->samples;
    qsort(stats->publish_ms, n, sizeof(stats->publish_ms[0]), compare_ms);
    unsigned p95 = n ? stats->publish_ms[(95 * n - 1) / 100] : 0;
    unsigned fps10 = (unsigned)(stats->published * 10000000LL / elapsed);
    unsigned divisor = stats->published ? stats->published * 1000U : 1;
    ESP_LOGI(TAG, "rssi=%d fps=%u.%u jpeg_avg_B=%u publish_p95_ms=%u "
                  "get_avg_ms=%u age_avg_ms=%u publish_avg_ms=%u tail_avg_ms=%u over_budget=%u "
                  "dropped=%u oversized=%u publish_fail=%u incomplete=%u ping_fail=%u sync_fail=%u "
                  "wifi_disconnect=%u reconnect=%u internal_B=%u min_internal_B=%u largest_internal_B=%u",
             rssi, fps10 / 10, fps10 % 10,
             stats->published ? stats->jpeg_bytes / stats->published : 0, p95,
             (unsigned)(stats->get_us / divisor), (unsigned)(stats->age_us / divisor),
             (unsigned)(stats->publish_us / divisor), (unsigned)(stats->tail_us / divisor),
             stats->over_budget,
             stats->dropped, stats->oversized, stats->publish_fail, stats->incomplete, stats->ping_fail,
             stats->sync_fail, wifi_manager_disconnect_count(),
             stats->sessions ? stats->sessions - 1 : 0,
             (unsigned)ram.total_free_bytes, (unsigned)ram.minimum_free_bytes,
             (unsigned)ram.largest_free_block);
    stats->start_us = now;
    stats->published = stats->jpeg_bytes = stats->samples = 0;
    stats->get_us = stats->age_us = stats->publish_us = stats->tail_us = 0;
    stats->over_budget = 0;
}

static void cleanup_result(rcl_ret_t result)
{
    if (result != RCL_RET_OK) {
        rcl_reset_error();
    }
}

static void ros_camera_task(void *arg)
{
    (void)arg;
    const device_config_t *config = device_config_get();
    const int64_t period_us = (1000000 + config->fps - 1) / config->fps;
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    char node_name[48];
    snprintf(node_name, sizeof(node_name), "esp32_camera_%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    char port[6];
    snprintf(port, sizeof(port), "%u", (unsigned)config->agent_port);
    // Unique XRCE session key when several cameras share one Agent.
    uint32_t client_key = ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) |
                          ((uint32_t)mac[4] << 8) | mac[5];
    if (client_key == 0) {
        client_key = 1;
    }
    ESP_LOGI(TAG, "Waiting for Wi-Fi and Agent %s:%s, XRCE mtu=%u history_in=%u history_out=%u",
             config->agent_ip, port, (unsigned)UXR_CONFIG_UDP_TRANSPORT_MTU,
             (unsigned)RMW_UXRCE_STREAM_HISTORY_INPUT, (unsigned)RMW_UXRCE_STREAM_HISTORY_OUTPUT);

    camera_stats_t stats = {.start_us = esp_timer_get_time()};
    unsigned retry_step = 0;
    for (;;) {
        log_stats(&stats, esp_timer_get_time());
        if (!wifi_manager_is_connected()) {
            retry_step = 0;
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        rcl_allocator_t allocator = rcl_get_default_allocator();
        rcl_init_options_t init = rcl_get_zero_initialized_init_options();
        rcl_context_t context = rcl_get_zero_initialized_context();
        rcl_node_t node = rcl_get_zero_initialized_node();
        rcl_publisher_t publisher = rcl_get_zero_initialized_publisher();
        sensor_msgs__msg__CompressedImage message = {0};
        bool init_ready = false, context_ready = false;
        bool node_ready = false, publisher_ready = false;

#define CHECK_RCL(call) do { \
    rcl_ret_t rc = (call); \
    if (rc != RCL_RET_OK) { \
        ESP_LOGW(TAG, "%s failed: %d", #call, (int)rc); \
        rcl_reset_error(); \
        goto cleanup; \
    } \
} while (0)

        CHECK_RCL(rcl_init_options_init(&init, allocator));
        init_ready = true;
        CHECK_RCL(rcl_init_options_set_domain_id(&init, config->domain_id));
        rmw_init_options_t *rmw_options = rcl_init_options_get_rmw_init_options(&init);
        if (rmw_uros_options_set_udp_address(config->agent_ip, port, rmw_options) != RMW_RET_OK ||
            rmw_uros_options_set_client_key(client_key, rmw_options) != RMW_RET_OK) {
            ESP_LOGE(TAG, "Invalid Agent address or client key");
            goto cleanup;
        }
        if (rmw_uros_ping_agent_options(AGENT_TIMEOUT_MS, 1, rmw_options) != RMW_RET_OK) {
            ++stats.ping_fail;
            ESP_LOGW(TAG, "Agent probe failed before session setup");
            goto cleanup;
        }
        CHECK_RCL(rcl_init(0, NULL, &init, &context));
        context_ready = true;

        rcl_node_options_t node_options = rcl_node_get_default_options();
        node_options.enable_rosout = false;
        rcl_ret_t node_result = rcl_node_init(&node, node_name, config->ros_namespace, &context, &node_options);
        cleanup_result(rcl_node_options_fini(&node_options));
        CHECK_RCL(node_result);
        node_ready = true;

        // Best-effort XRCE cannot fragment a JPEG larger than the transport MTU.
        // Reliable publication uses rmw_microxrcedds' streamed fragmentation.
        rcl_publisher_options_t pub_options = rcl_publisher_get_default_options();
        pub_options.qos.reliability = RMW_QOS_POLICY_RELIABILITY_RELIABLE;
        pub_options.qos.history = RMW_QOS_POLICY_HISTORY_KEEP_LAST;
        pub_options.qos.depth = 1;
        CHECK_RCL(rcl_publisher_init(&publisher, &node,
                  ROSIDL_GET_MSG_TYPE_SUPPORT(sensor_msgs, msg, CompressedImage),
                  config->topic, &pub_options));
        publisher_ready = true;
        rmw_publisher_t *handle = rcl_publisher_get_rmw_handle(&publisher);
        if (!handle || rmw_uros_set_publisher_session_timeout(handle, AGENT_TIMEOUT_MS) != RMW_RET_OK) {
            goto cleanup;
        }
        rmw_uros_set_continous_serialization_callbacks(handle, NULL, record_serialization);
        if (!rosidl_runtime_c__String__assign(&message.header.frame_id, config->frame_id) ||
            !rosidl_runtime_c__String__assign(&message.format, "jpeg")) {
            ESP_LOGE(TAG, "Failed to allocate image metadata");
            goto cleanup;
        }

        char resolved_topic[164];
        device_config_resolved_topic(config, resolved_topic, sizeof(resolved_topic));
        ESP_LOGI(TAG, "Agent %s:%s, domain=%" PRIu32 ", topic=%s, max=%" PRIu32 " Hz",
                 config->agent_ip, port, config->domain_id,
                 resolved_topic, config->fps);
        int64_t next_sync_us = 0;
        int64_t next_ping_us = esp_timer_get_time() + PING_INTERVAL_US;
        int64_t next_frame_us = 0;
        bool time_valid = false;
        unsigned missed_pings = 0, failed_publishes = 0, failed_syncs = 0;
        ++stats.sessions;
        while (wifi_manager_is_connected()) {
            int64_t now_us = esp_timer_get_time();
            log_stats(&stats, now_us);
            if (now_us >= next_ping_us) {
                if (rmw_uros_ping_agent(AGENT_TIMEOUT_MS, 1) == RMW_RET_OK) {
                    missed_pings = 0;
                } else {
                    ++stats.ping_fail;
                    ++missed_pings;
                    ESP_LOGW(TAG, "Agent ping missed %u/%u", missed_pings, FAILURE_LIMIT);
                    if (missed_pings >= FAILURE_LIMIT)
                        break;
                }
                next_ping_us = now_us + PING_INTERVAL_US;
            }
            if (now_us >= next_sync_us || (time_valid && !rmw_uros_epoch_synchronized())) {
                time_valid = rmw_uros_sync_session(AGENT_TIMEOUT_MS) == RMW_RET_OK &&
                             rmw_uros_epoch_synchronized();
                if (time_valid) {
                    failed_syncs = 0;
                } else {
                    ++stats.sync_fail;
                    ++failed_syncs;
                    ESP_LOGW(TAG, "Time sync failed %u/%u", failed_syncs, FAILURE_LIMIT);
                    if (failed_syncs >= FAILURE_LIMIT)
                        break;
                }
                next_sync_us = now_us + (time_valid ? 30000000 : 1000000);
            }
            now_us = esp_timer_get_time();
            // Never publish boot-relative times as ROS epoch timestamps.
            if (!time_valid || now_us < next_frame_us) {
                // Sleep only for the unused part of the frame period. Recheck
                // deadlines on wake, and service Wi-Fi and ping at low FPS.
                unsigned ms = time_valid ? (unsigned)((next_frame_us - now_us) / 1000) : 100;
                unsigned ticks = pdMS_TO_TICKS(ms < 100 ? ms : 100);
                vTaskDelay(ticks ? ticks : 1);
                continue;
            }
            next_frame_us = now_us + period_us;
            camera_fb_t *fb = camera_frame_get();
            if (!fb) {
                ++stats.dropped;
                continue;
            }
            int64_t ready_us = esp_timer_get_time();
            if (!wifi_manager_is_connected() || !rmw_uros_epoch_synchronized()) {
                ++stats.dropped;
                camera_frame_return(fb);
                continue;
            }
            if (fb->len > CONFIG_CAMERA_ROS_MAX_JPEG_BYTES) {
                ++stats.dropped;
                ++stats.oversized;
                camera_frame_return(fb);
                continue;
            }

            // Camera timestamps use esp_timer_get_time(), so translate capture
            // time into Agent epoch time rather than stamping at transmit time.
            int64_t capture_us = (int64_t)fb->timestamp.tv_sec * 1000000 + fb->timestamp.tv_usec;
            int64_t stamp_ns = rmw_uros_epoch_nanos() - (esp_timer_get_time() - capture_us) * 1000;
            message.header.stamp.sec = (int32_t)(stamp_ns / 1000000000LL);
            message.header.stamp.nanosec = (uint32_t)(stamp_ns % 1000000000LL);
            // Borrow the camera buffer until synchronous serialization finishes.
            message.data.data = fb->buf;
            message.data.size = fb->len;
            message.data.capacity = fb->len;
            unsigned jpeg_bytes = (unsigned)fb->len;
            s_serialized_us = -1;
            int64_t started = esp_timer_get_time();
            next_frame_us = started + period_us;
            rcl_ret_t result = rcl_publish(&publisher, &message, NULL);
            int64_t finished = esp_timer_get_time();
            int64_t duration_ms = (finished - started + 999) / 1000;
            if (stats.samples < sizeof(stats.publish_ms) / sizeof(stats.publish_ms[0])) {
                stats.publish_ms[stats.samples++] =
                    duration_ms > UINT16_MAX ? UINT16_MAX : (uint16_t)duration_ms;
            }
            message.data.data = NULL;
            message.data.size = message.data.capacity = 0;
            camera_frame_return(fb);
            if (result != RCL_RET_OK || s_serialized_us < 0) {
                if (result != RCL_RET_OK)
                    rcl_reset_error();
                ++stats.publish_fail;
                // Do not append another image to an interrupted fragment sequence.
                if (s_serialized_us < 0) {
                    ++stats.incomplete;
                    ESP_LOGW(TAG, "Incomplete image write (%d), resetting session", (int)result);
                    break;
                }
                ++failed_publishes;
                ESP_LOGW(TAG, "Image delivery unconfirmed (%d) %u/%u",
                         (int)result, failed_publishes, FAILURE_LIMIT);
                if (failed_publishes >= FAILURE_LIMIT)
                    break;
            } else {
                ++stats.published;
                stats.jpeg_bytes += jpeg_bytes;
                stats.get_us += ready_us - now_us;
                stats.age_us += ready_us - capture_us;
                stats.publish_us += finished - started;
                stats.tail_us += finished - s_serialized_us;
                if (finished - started > period_us)
                    ++stats.over_budget;
                failed_publishes = 0;
                retry_step = 0;
            }
        }

cleanup:
        // The camera owns data.data; only free strings owned by this task.
        rosidl_runtime_c__String__fini(&message.header.frame_id);
        rosidl_runtime_c__String__fini(&message.format);
        if (context_ready) {
            (void)rmw_uros_set_context_entity_destroy_session_timeout(
                rcl_context_get_rmw_context(&context), 0);
        }
        if (publisher_ready) {
            cleanup_result(rcl_publisher_fini(&publisher, &node));
        }
        if (node_ready) {
            cleanup_result(rcl_node_fini(&node));
        }
        if (context_ready) {
            cleanup_result(rcl_shutdown(&context));
            cleanup_result(rcl_context_fini(&context));
        }
        if (init_ready) {
            cleanup_result(rcl_init_options_fini(&init));
        }
        if (wifi_manager_is_connected()) {
            unsigned delay = retry_delay_ms(&retry_step);
            ESP_LOGW(TAG, "Retrying Agent in %u ms", delay);
            vTaskDelay(pdMS_TO_TICKS(delay));
        }
    }
#undef CHECK_RCL
}

esp_err_t ros_camera_start(void)
{
    if (s_task) {
        return ESP_OK;
    }
    return xTaskCreate(ros_camera_task, "ros_camera", 12288, NULL, 4, &s_task) == pdPASS
           ? ESP_OK : ESP_ERR_NO_MEM;
}
