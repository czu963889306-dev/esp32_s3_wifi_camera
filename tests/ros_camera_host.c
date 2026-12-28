// Drive the real camera task with a virtual clock and scripted middleware faults.
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>

typedef int esp_err_t, esp_ip4_addr_t, TaskHandle_t;
typedef int rcl_allocator_t, rcl_init_options_t, rcl_context_t, rcl_node_t;
typedef int rcl_publisher_t, rcl_ret_t, rmw_init_options_t, rmw_publisher_t;
typedef struct { bool enable_rosout; } rcl_node_options_t;
typedef struct { struct { int reliability, history, depth; } qos; } rcl_publisher_options_t;
typedef struct { int rssi; } wifi_ap_record_t;
typedef struct { bool error; } ucdrBuffer;
typedef struct {
    struct { int frame_id; struct { int sec, nanosec; } stamp; } header;
    int format;
    struct { uint8_t *data; size_t size, capacity; } data;
} sensor_msgs__msg__CompressedImage;
typedef struct { int format; uint8_t *buf; size_t len; struct timeval timestamp; } camera_fb_t;

#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
typedef struct { size_t total_free_bytes, minimum_free_bytes, largest_free_block; } multi_heap_info_t;
static void heap_caps_get_info(multi_heap_info_t *ram, unsigned caps) {
    assert(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    *ram = (multi_heap_info_t){49152, 32768, 24576};
}
#define RMW_UXRCE_TRANSPORT_UDP 1
#define UXR_CONFIG_UDP_TRANSPORT_MTU 1400
#define RMW_UXRCE_STREAM_HISTORY_INPUT 4
#define RMW_UXRCE_STREAM_HISTORY_OUTPUT 32
#define UCLIENT_TWEAK_XRCE_WRITE_LIMIT 1
#define CONFIG_CAMERA_ROS_MAX_JPEG_BYTES 65536
#define PIXFORMAT_JPEG 1
#define ESP_OK 0
#define ESP_ERR_NO_MEM 1
#define ESP_ERROR_CHECK(x) assert((x) == ESP_OK)
#define ESP_LOGI(tag, fmt, ...) do { (void)(tag); printf(fmt "\n", ##__VA_ARGS__); } while (0)
#define ESP_LOGW ESP_LOGI
#define ESP_LOGE ESP_LOGI
#define esp_read_mac(mac, type) (memset(mac, 1, 6), ESP_OK)
#define esp_wifi_sta_get_ap_info(ap) ((ap)->rssi = -61, ESP_OK)
#define pdMS_TO_TICKS(ms) ((ms) / 10)
#define pdPASS 1
#define xTaskCreate(fn, ...) pdPASS
#define RCL_RET_OK 0
#define RMW_RET_OK 0
#define RMW_QOS_POLICY_RELIABILITY_RELIABLE 1
#define RMW_QOS_POLICY_HISTORY_KEEP_LAST 1
#define rcl_get_default_allocator() 0
#define rcl_get_zero_initialized_init_options() 0
#define rcl_get_zero_initialized_context() 0
#define rcl_get_zero_initialized_node() 0
#define rcl_get_zero_initialized_publisher() 0
#define rcl_init_options_init(i, a) ((void)(a), 0)
#define rcl_init_options_set_domain_id(...) 0
#define rcl_init_options_get_rmw_init_options(i) (i)
#define rmw_uros_options_set_udp_address(ip, port, opts) ((void)(opts), 0)
#define rmw_uros_options_set_client_key(...) 0
#define rcl_init(...) 0
#define rcl_node_get_default_options() ((rcl_node_options_t){0})
#define rcl_node_init(n, name, ns, c, opt) ((void)(opt), (void)(n), (void)(c), 0)
#define rcl_node_options_fini(...) 0
#define rcl_publisher_get_default_options() ((rcl_publisher_options_t){0})
#define rcl_publisher_init(p, n, t, topic, opts) (assert((opts)->qos.depth == 1 && (opts)->qos.reliability == 1), 0)
#define rcl_publisher_get_rmw_handle(p) (p)
#define rmw_uros_set_publisher_session_timeout(...) 0
#define rmw_uros_set_continous_serialization_callbacks(p, s, cb) (serialized = (cb))
#define ucdr_buffer_has_error(b) ((b)->error)
#define rosidl_runtime_c__String__assign(...) true
#define rosidl_runtime_c__String__fini(x) ((void)0)
#define rmw_uros_epoch_nanos() (100000000000LL + now * 1000)
#define rmw_uros_epoch_synchronized() synced
#define rcl_reset_error() ((void)0)
#define rmw_uros_set_context_entity_destroy_session_timeout(...) 0
#define rcl_publisher_fini(...) 0
#define rcl_node_fini(...) 0
#define rcl_shutdown(...) 0
#define rcl_context_fini(...) 0
#define rcl_init_options_fini(...) 0

#include "config/device_config.h"
static device_config_t config = {.fps = 25, .agent_port = 8888};
const device_config_t *device_config_get(void) { return &config; }
bool device_config_resolved_topic(const device_config_t *cfg, char *out, size_t size) {
    *out = 0;
    return true;
}

static jmp_buf finish;
static const char *scenario;
static int64_t now, last_publish = -1000000, capture;
static bool synced, borrowed;
static int published, pings, probes, syncs, returned;
static void (*serialized)(ucdrBuffer *);
static bool fault(const char *name) { return !strcmp(name, scenario); }
static int64_t esp_timer_get_time(void) { return now; }
static void stop_if_done(void) {
    if (now >= 10000000) {
        assert(!borrowed);
        longjmp(finish, 1);
    }
}
static void vTaskDelay(unsigned ticks) {
    assert(ticks && !borrowed);
    now += ticks * 10000LL;
    stop_if_done();
}
bool wifi_manager_is_connected(void) {
    return !(fault("wifi") || fault("wifi_get")) || now < 1000000 || now >= 3000000;
}
unsigned wifi_manager_disconnect_count(void) { return fault("wifi") && now >= 1000000; }
static int rmw_uros_ping_agent_options(int ms, int attempts, rmw_init_options_t *opts) {
    printf("probe_ms=%lld\n", (long long)now / 1000);
    ++probes;
    return fault("offline");
}
static int rmw_uros_ping_agent(int ms, int attempts) {
    ++pings;
    return (fault("ping") && pings <= 3) || (fault("jitter") && pings != 3);
}
static int rmw_uros_sync_session(int ms) {
    ++syncs;
    synced = !fault("sync") || syncs > 3;
    // A stale flag must not allow publishing after failed resynchronization.
    return !synced || (fault("lost_sync") && syncs == 2);
}
camera_fb_t *camera_frame_get(void) {
    static uint8_t bytes[65537] = {0xff, 0xd8};
    static camera_fb_t frame = {.buf = bytes, .format = PIXFORMAT_JPEG};
    stop_if_done();
    assert(!borrowed && synced);
    if (fault("camera_gap") && now >= 1000000 && now < 4000000) {
        now += 100000;
        return NULL;
    }
    if (fault("lost_sync")) {
        assert(syncs != 2);
        if (returned == 1) synced = false;
    }
    capture = now;
    frame.timestamp.tv_sec = capture / 1000000;
    frame.timestamp.tv_usec = capture % 1000000;
    if (fault("slow")) now += 5000;
    if (fault("wifi_get") && now == 960000) now += 40000;
    borrowed = true;
    frame.len = fault("oversize") && !returned ? 65537 : 32768;
    return &frame;
}
void camera_frame_return(camera_fb_t *frame) {
    assert(borrowed);
    borrowed = false;
    ++returned;
}
static int rcl_publish(rcl_publisher_t *pub, sensor_msgs__msg__CompressedImage *msg, void *opt) {
    assert(borrowed && msg->data.size == 32768 && msg->data.data);
    assert(wifi_manager_is_connected() && synced && (now - last_publish) * config.fps >= 1000000);
    assert((int64_t)msg->header.stamp.sec * 1000000000 + msg->header.stamp.nanosec ==
           100000000000LL + capture * 1000);
    last_publish = now;
    ++published;
    ucdrBuffer b = {.error = fault("partial") && published == 2};
    if (fault("prepare") && published == 2) return 1;
    if (fault("missing_hook") && published == 2) return 0;
    if (fault("slow")) now += 30000;
    serialized(&b);
    if (fault("slow")) now += 45000;
    if (fault("jitter")) return published == 1 || published == 2 || published == 4;
    return b.error || (fault("acks") && published <= 3);
}
#include "tasks/network/microros/ros_camera.c"

int main(int argc, char **argv) {
    assert(argc == 2);
    scenario = argv[1];
    if (fault("saved_fps")) config.fps = 20;
    if (!setjmp(finish)) ros_camera_task(NULL);
    assert(!borrowed);
    printf("pings=%d syncs=%d\n", pings, syncs);
    printf("probes=%d published=%d returned=%d\n", probes, published, returned);
}
