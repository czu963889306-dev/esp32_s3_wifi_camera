// Run the actual bootstrap and frame ownership paths with a scripted camera.
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int esp_err_t, esp_ip4_addr_t;
typedef void *httpd_handle_t;
enum {
    ESP_OK, ESP_ERR_INVALID_STATE, ESP_ERR_TIMEOUT, ESP_ERR_NVS_NO_FREE_PAGES,
    ESP_ERR_NVS_NEW_VERSION_FOUND, ESP_FAIL = -1, OV3660_PID = 0x3660,
    PIXFORMAT_JPEG, FRAMESIZE_VGA, LEDC_TIMER_0, LEDC_CHANNEL_0,
    CAMERA_FB_IN_PSRAM, CAMERA_GRAB_LATEST
};
#define ESP_ERROR_CHECK(call) assert((call) == ESP_OK)
#define esp_err_to_name(err) ((err) == ESP_ERR_TIMEOUT ? "timeout" : "error")
#define ESP_LOGI(tag, fmt, ...) do { (void)(tag); printf(fmt "\n", ##__VA_ARGS__); } while (0)
#define ESP_LOGW ESP_LOGI
#define ESP_LOGE ESP_LOGI
#define ESP_LOG_BUFFER_HEX_LEVEL(tag, buf, len, level) assert((len) <= 16)
#define pdMS_TO_TICKS(ms) (ms)

typedef struct {
    int pin_pwdn, pin_reset, pin_xclk, pin_sccb_sda, pin_sccb_scl;
    int pin_d7, pin_d6, pin_d5, pin_d4, pin_d3, pin_d2, pin_d1, pin_d0;
    int pin_vsync, pin_href, pin_pclk, xclk_freq_hz, ledc_timer, ledc_channel;
    int pixel_format, frame_size, jpeg_quality, fb_count, fb_location, grab_mode;
} camera_config_t;
typedef struct { int format; uint8_t *buf; size_t len, width, height; } camera_fb_t;
typedef struct { const char *name; } camera_sensor_info_t;
typedef struct sensor sensor_t;
typedef int (*setter)(sensor_t *, int);
struct sensor {
    struct { int PID; } id;
    setter set_pixformat, set_quality, set_vflip, set_whitebal, set_wb_mode, set_special_effect, set_ae_level;
    setter set_exposure_ctrl, set_gain_ctrl, set_contrast, set_saturation;
    int (*get_reg)(sensor_t *, int, int);
};

#include "config/device_config.h"
#include "platform/camera_init.h"
static device_config_t config = {.quality = 12, .fps = 25};
static const char *scenario;
static unsigned attempts, released, returned, streams, reads, quick, slow;
static unsigned stream_tries, stream_delays, produced, waits, formats, qualities;
static bool web, discovery, i2c, live, warmed, passed;
static jmp_buf done;
static bool test(const char *name) { return !strcmp(scenario, name); }
static bool fault(const char *name) { return attempts == 1 && test(name); }

// Step between producer and consumer at explicit queue and mutex operations.
enum { pdTRUE = 1, portMAX_DELAY = -1 };
typedef struct { camera_fb_t *pending; } StaticQueue_t, *QueueHandle_t;
typedef struct { bool locked; } StaticSemaphore_t, *SemaphoreHandle_t;
static camera_fb_t *sender;
static QueueHandle_t queue;
static SemaphoreHandle_t lease;
static bool discard_pending(void);
static int64_t esp_timer_get_time(void)
{
    return produced * 40000LL;
}
static QueueHandle_t xQueueCreateStatic(int n, size_t size, void *slot, StaticQueue_t *q)
{
    assert(n == 1 && size == sizeof(camera_fb_t *) && slot && !queue);
    return queue = q;
}
static SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *sem)
{
    assert(!lease);
    return lease = sem;
}
static int xQueueSend(QueueHandle_t q, camera_fb_t **fb, int ms)
{
    assert(!ms && *fb && !q->pending);
    q->pending = *fb;
    return pdTRUE;
}
static int xQueuePeek(QueueHandle_t q, camera_fb_t **fb, int ms)
{
    assert(ms == 100);
    *fb = q->pending;
    // Reproduce preemption after the peek, before the sender can take the mutex.
    if (*fb && test("peek") && returned == 1) discard_pending();
    return *fb != NULL;
}
static int xQueueReceive(QueueHandle_t q, camera_fb_t **fb, int ms)
{
    assert(!ms);
    *fb = q->pending;
    q->pending = NULL;
    return *fb != NULL;
}
static int xSemaphoreGive(SemaphoreHandle_t sem)
{
    assert(sem->locked);
    sem->locked = false;
    return pdTRUE;
}
static int xSemaphoreTake(SemaphoreHandle_t sem, int ms)
{
    if (sem->locked) {
        if (!ms) return 0;
        // The network task finishes only once the producer actually blocks.
        assert(ms == portMAX_DELAY && sender && live && !released && !queue->pending);
        waits++;
        camera_frame_return(sender);
        sender = NULL;
        assert(!sem->locked);
    }
    sem->locked = true;
    return pdTRUE;
}

static int nvs_flash_init(void) { return ESP_OK; }
static int nvs_flash_erase(void) { assert(false); return ESP_FAIL; }
int device_config_init(void) { return ESP_OK; }
const device_config_t *device_config_get(void) { return &config; }
bool device_mode(const char *mode) { return !strcmp(config.mode, mode); }
int board_control_start(void) { return ESP_OK; }
int serial_config_start(void) { return ESP_OK; }
int wifi_manager_start(void) { return ESP_OK; }
int i2c_slave_comm_start(void) { i2c = true; return ESP_OK; }
httpd_handle_t start_config_webserver(void) { assert(!web); web = true; return &web; }
int udp_discovery_start(void) { assert(!discovery); discovery = true; return ESP_OK; }
static int stream(const char *mode)
{
    assert(device_mode(mode) && live && passed && produced == returned && !streams);
    if (++stream_tries == 1 && test("stream")) return ESP_FAIL;
    streams++;
    return ESP_OK;
}
int ros_camera_start(void) { return stream("microros"); }
int rtsp_server_start(void) { return stream("rtsp"); }
httpd_handle_t start_webserver(void) { return stream("http") == ESP_OK ? &web : NULL; }

static void vTaskDelay(unsigned ms)
{
    assert(web && discovery && i2c && produced == returned);
    if (ms == 5000) {
        assert(test("stream") && !streams && passed && stream_tries == 1);
        stream_delays++;
        return;
    }
    if (streams) assert(!camera_frame_get());
    if (live) {
        assert(ms == 200);
        warmed = true;
    } else if (attempts < 3) {
        assert(ms == 500);
        quick++;
    } else {
        assert(ms == 10000);
        slow++;
    }
}
static int esp_camera_init(const camera_config_t *cfg)
{
    assert(web && discovery && i2c && !live && produced == returned);
    assert(queue && !queue->pending && lease && !lease->locked);
    assert(cfg->fb_count == 4 && cfg->grab_mode == CAMERA_GRAB_LATEST);
    assert(cfg->pixel_format == PIXFORMAT_JPEG && cfg->frame_size == FRAMESIZE_VGA);
    assert(cfg->jpeg_quality == (int)config.quality && cfg->xclk_freq_hz == 20000000);
    assert(++attempts <= 6);
    if (fault("probe")) return ESP_FAIL;
    live = true;
    warmed = false;
    return ESP_OK;
}
static int esp_camera_deinit(void)
{
    assert(live && produced == returned && !queue->pending && !sender);
    if (passed) assert(lease->locked && waits == 1);
    live = passed = false;
    released++;
    return ESP_OK;
}
static int flip(sensor_t *s, int v) { assert(s && v == 1); return fault("flip"); }
static int set_format(sensor_t *s, int v)
{
    assert(s && attempts > 1 && v == PIXFORMAT_JPEG);
    formats++;
    return attempts == 2 && test("format");
}
static int set_quality(sensor_t *s, int v)
{
    assert(s && attempts > 1 && v == (int)config.quality);
    qualities++;
    return attempts == 2 && test("quality");
}
static int optional(sensor_t *s, int v) { (void)s; (void)v; return fault("optional"); }
static int read_reg(sensor_t *s, int reg, int mask)
{
    assert(s && live && produced == returned);
    reads++;
    return (reg == 0x3821 ? 0x21 : reg == 0x471c ? 0x50 : 12) & mask;
}
static sensor_t *esp_camera_sensor_get(void)
{
    static sensor_t sensor = {{OV3660_PID}, set_format, set_quality, flip, optional, optional, optional, optional,
                              optional, optional, optional, optional, read_reg};
    return fault("sensor") ? NULL : &sensor;
}
static camera_sensor_info_t *esp_camera_sensor_get_info(void *id)
{
    static camera_sensor_info_t info = {"OV3660"};
    return id ? &info : NULL;
}
// Use distinct frame objects so returning the wrong buffer or returning one
// twice fails even if the aggregate number of outstanding frames looks right.
static camera_fb_t frames[8];
static bool outstanding[8];
static camera_fb_t *frame(bool valid)
{
    static uint8_t data[] = {0xff, 0xd8, 0xff, 0xe0, 0xff, 0xd9};
    unsigned slot = test("soak") ? produced % 4 : produced;
    assert(slot < sizeof(frames) / sizeof(frames[0]) && !outstanding[slot]);
    frames[slot] = (camera_fb_t){PIXFORMAT_JPEG, data, sizeof(data) - !valid, 640, 480};
    outstanding[slot] = true;
    produced++;
    return &frames[slot];
}
static void esp_camera_fb_return(camera_fb_t *fb)
{
    assert(live && fb >= frames && fb < frames + sizeof(frames) / sizeof(frames[0]) && outstanding[fb - frames]);
    outstanding[fb - frames] = false;
    returned++;
}

static camera_fb_t *esp_camera_fb_get(void)
{
    static unsigned step;
    assert(live && warmed);
    if (!passed) {
        if ((test("timeout") && attempts < 5) || fault("format") || fault("quality")) return NULL;
        camera_fb_t *fb = frame(!fault("truncated"));
        if (fault("short")) fb->len = 1;
        if (fault("soi")) { fb->buf++; fb->len--; }
        passed = !fault("truncated") && !fault("short") && !fault("soi");
        return fb;
    }
    assert(streams == 1);
    if (test("soak")) {
        // A sender that holds a frame for 80 ms while capture runs at 25 Hz.
        if (step && !(step % 2)) {
            if (sender) camera_frame_return(sender);
            sender = camera_frame_get();
            assert(sender == &frames[step % 4]);
        }
        if (step++ < 10000) return frame(true);
        camera_frame_return(sender);
    } else if (test("latest")) {
        switch (step++) {
            case 0: case 1: return frame(true);
            case 2: // First pending frame was superseded, not leaked.
                assert(!outstanding[1] && queue->pending == &frames[2]);
                return NULL;
            case 3: assert(!camera_frame_get() && !outstanding[2]); return frame(true);
            case 4: return frame(false); // Success reset the timeout streak.
            default: assert(!camera_frame_get() && !released);
        }
    } else if (test("peek")) {
        switch (step++) {
            case 0: return frame(true);
            case 1:
                assert(!camera_frame_get() && !lease->locked && !outstanding[1]);
                return frame(true);
            default:
                assert(camera_frame_get() == &frames[2]);
                camera_frame_return(&frames[2]);
        }
    } else if (test("runtime")) {
        switch (step++) {
            case 0: return frame(true);
            case 1:
                sender = camera_frame_get();
                assert(sender == &frames[1] && lease->locked);
                return frame(true);
            case 2: assert(!camera_frame_get()); return frame(true);
            case 3: assert(!outstanding[2] && outstanding[1]); return NULL;
            case 4: assert(!queue->pending && outstanding[1]); return frame(false);
            case 5: assert(waits == 1 && attempts == 2 && released == 1); return frame(true);
            default:
                assert(camera_frame_get() == &frames[6]);
                camera_frame_return(&frames[6]);
        }
    }
    longjmp(done, 1);
}

#include "platform/camera_init.c"
#define TAG runtime_tag
#include "app_runtime.c"

int main(int argc, char **argv)
{
    assert(argc == 3);
    scenario = argv[1];
    snprintf(config.mode, sizeof(config.mode), "%s", argv[2]);
    if (test("saved") || test("runtime") || test("quality")) config.quality = 18;
    if (setjmp(done) == 0) {
        app_runtime_startup();
        assert(false);
    }
    assert(streams == 1 && produced == returned && passed && !lease->locked && !queue->pending);
    assert(stream_delays == (unsigned)test("stream") && stream_tries == stream_delays + 1);
    assert(formats == attempts - 1 && qualities == formats - test("format"));
    printf("attempts=%u released=%u returned=%u reads=%u quick=%u slow=%u\n",
           attempts, released, returned, reads, quick, slow);
}
