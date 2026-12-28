#include "camera_init.h"
#include "config/board_config.h"
#include "config/device_config.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define CAMERA_FRAME_SIZE           FRAMESIZE_VGA
#define CAMERA_PIXEL_FORMAT         PIXFORMAT_JPEG
#define CAMERA_WARMUP_MS            200
#define CAMERA_STARTUP_ATTEMPTS     3
#define CAMERA_RETRY_MS             500
#define CAMERA_RECOVERY_MS          10000
#define FRAME_WAIT_MS               100
#define CAPTURE_FAILURE_LIMIT       2
#define CAPTURE_STATS_US            10000000

static const char *TAG = "APP_CAMERA";

// Only the capture task enqueues. The mutex protects the lifetime of a frame
// already removed by the stream, not DMA or the producer's next capture.
static QueueHandle_t s_latest;
static SemaphoreHandle_t s_frame_lease;

// esp32-camera discards NO-SOI frames before esp_camera_fb_get() returns.
// Read the sensor while SCCB is still available, before releasing the driver.
static void log_jpeg_registers(sensor_t *sensor)
{
    if (sensor->id.PID != OV3660_PID || !sensor->get_reg) {
        return;
    }

    // OV3660 TIMING_TC_REG21 bit 5, JPEG mode from sensor_fmt_jpeg, and QS.
    int timing = sensor->get_reg(sensor, 0x3821, 0xff);
    int mode = sensor->get_reg(sensor, 0x471c, 0xff);
    int quality = sensor->get_reg(sensor, 0x4407, 0x3f);
    ESP_LOGW(TAG, "OV3660 JPEG readback: 3821=0x%02x 471c=0x%02x QS=%d "
                  "(expected bit5=1, 0x50, QS=%u)",
             timing, mode, quality, (unsigned)device_config_get()->quality);
}

static bool valid_jpeg(const camera_fb_t *fb)
{
    return fb && fb->format == PIXFORMAT_JPEG && fb->buf && fb->len >= 5 &&
           fb->buf[0] == 0xff && fb->buf[1] == 0xd8 && fb->buf[2] == 0xff &&
           fb->buf[fb->len - 2] == 0xff && fb->buf[fb->len - 1] == 0xd9;
}

static esp_err_t camera_capture_self_test(void)
{
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) {
        ESP_LOGE(TAG, "Camera self-test timed out waiting for a JPEG frame");
        return ESP_ERR_TIMEOUT;
    }

    if (!valid_jpeg(fb)) {
        ESP_LOGE(TAG, "Unexpected camera frame, format=%d len=%u",
                 fb->format, (unsigned int)fb->len);
        if (fb->buf && fb->len) {
            ESP_LOG_BUFFER_HEX_LEVEL(TAG, fb->buf, fb->len < 16 ? fb->len : 16, ESP_LOG_WARN);
        }
        esp_camera_fb_return(fb);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Camera self-test passed: captured %ux%u frame, %u bytes",
             (unsigned int)fb->width,
             (unsigned int)fb->height,
             (unsigned int)fb->len);
    esp_camera_fb_return(fb);
    return ESP_OK;
}

static esp_err_t configure_sensor(sensor_t *sensor, bool retry)
{
    camera_sensor_info_t *info = esp_camera_sensor_get_info(&sensor->id);
    ESP_LOGI(TAG, "Camera sensor: %s (PID 0x%04x)", info ? info->name : "unknown", sensor->id.PID);

    // esp32-camera 2.1.6 does not propagate these two writes' return codes.
    // Reapply them explicitly on recovery without disturbing a normal boot.
    if (retry && sensor->id.PID == OV3660_PID) {
        if (!sensor->set_pixformat || sensor->set_pixformat(sensor, PIXFORMAT_JPEG) != 0) {
            ESP_LOGE(TAG, "OV3660 JPEG format write failed");
            return ESP_FAIL;
        }
        if (!sensor->set_quality || sensor->set_quality(sensor, device_config_get()->quality) != 0) {
            ESP_LOGE(TAG, "OV3660 JPEG quality write failed");
            return ESP_FAIL;
        }
    }

    // On OV3660 this also writes the compression-enable bit in register 0x3821.
    if (!sensor->set_vflip || sensor->set_vflip(sensor, 1) != 0) {
        ESP_LOGE(TAG, "Failed to set vertical flip and image options");
        return ESP_FAIL;
    }

    // Optional image adjustments should never prevent a working camera from streaming.
    const struct {
        const char *name;
        int (*set)(sensor_t *, int);
        int value;
    } settings[] = {
        {"white balance", sensor->set_whitebal, 1},
        {"white balance mode", sensor->set_wb_mode, 0},
        {"special effect", sensor->set_special_effect, 0},
        {"AE level", sensor->set_ae_level, 0},
        {"exposure control", sensor->set_exposure_ctrl, 1},
        {"gain control", sensor->set_gain_ctrl, 1},
        {"contrast", sensor->set_contrast, 0},
        {"saturation", sensor->set_saturation, 0},
    };
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); ++i) {
        if (!settings[i].set || settings[i].set(sensor, settings[i].value) != 0) {
            ESP_LOGW(TAG, "Failed to set %s", settings[i].name);
        }
    }
    return ESP_OK;
}

static void release_driver(void)
{
    esp_err_t err = esp_camera_deinit();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera deinit failed: %s", esp_err_to_name(err));
    }
}

static esp_err_t camera_try_init(bool retry)
{
    camera_config_t config = {
        .pin_pwdn       = CAM_PIN_PWDN,
        .pin_reset      = CAM_PIN_RESET,
        .pin_xclk       = CAM_PIN_XCLK,
        .pin_sccb_sda   = CAM_PIN_SIOD,
        .pin_sccb_scl   = CAM_PIN_SIOC,

        .pin_d7         = CAM_PIN_D7,
        .pin_d6         = CAM_PIN_D6,
        .pin_d5         = CAM_PIN_D5,
        .pin_d4         = CAM_PIN_D4,
        .pin_d3         = CAM_PIN_D3,
        .pin_d2         = CAM_PIN_D2,
        .pin_d1         = CAM_PIN_D1,
        .pin_d0         = CAM_PIN_D0,

        .pin_vsync      = CAM_PIN_VSYNC,
        .pin_href       = CAM_PIN_HREF,
        .pin_pclk       = CAM_PIN_PCLK,

        .xclk_freq_hz   = 20000000,
        .ledc_timer     = LEDC_TIMER_0,
        .ledc_channel   = LEDC_CHANNEL_0,

        .pixel_format   = CAMERA_PIXEL_FORMAT,
        .frame_size     = CAMERA_FRAME_SIZE,
        // JPEG is compressed by the OV3660 sensor before the frame reaches the ESP32-S3.
        .jpeg_quality   = device_config_get()->quality,
        // One each for the sender, latest pending frame, active DMA and next VSYNC.
        .fb_count       = 4,
        .fb_location    = CAMERA_FB_IN_PSRAM,
        .grab_mode      = CAMERA_GRAB_LATEST,
    };

    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_camera_init failed: 0x%x", err);
        return err;
    }

    sensor_t *sensor = esp_camera_sensor_get();
    if (!sensor) {
        ESP_LOGE(TAG, "Sensor unavailable after driver initialization");
        err = ESP_ERR_INVALID_STATE;
    } else {
        err = configure_sensor(sensor, retry);
        if (err == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(CAMERA_WARMUP_MS));
            err = camera_capture_self_test();
        }
        if (err != ESP_OK) {
            log_jpeg_registers(sensor);
        }
    }

    // esp_camera_init() cleans up its own failures. Only release a driver
    // we successfully initialized, after returning any self-test frame.
    if (err != ESP_OK) {
        release_driver();
    }
    return err;
}

static void wait_until_ready(bool recovering)
{
    for (unsigned attempt = 1; ; ++attempt) {
        esp_err_t err = camera_try_init(recovering || attempt > 1);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Camera ready on attempt %u", attempt);
            return;
        }

        unsigned delay_ms = attempt < CAMERA_STARTUP_ATTEMPTS ? CAMERA_RETRY_MS : CAMERA_RECOVERY_MS;
        ESP_LOGW(TAG, "Camera attempt %u failed (%s), retry in %u ms",
                 attempt, esp_err_to_name(err), delay_ms);
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

void camera_start(void)
{
    static StaticQueue_t queue;
    static uint8_t slot[sizeof(camera_fb_t *)];
    static StaticSemaphore_t lease;
    s_latest = xQueueCreateStatic(1, sizeof(camera_fb_t *), slot, &queue);
    s_frame_lease = xSemaphoreCreateMutexStatic(&lease);
    wait_until_ready(false);
}

camera_fb_t *camera_frame_get(void)
{
    camera_fb_t *fb;
    // Wait without holding the lease so a disconnected sensor cannot starve
    // recovery. Only the pointer actually dequeued under the lease is usable.
    if (xQueuePeek(s_latest, &fb, pdMS_TO_TICKS(FRAME_WAIT_MS)) != pdTRUE ||
        xSemaphoreTake(s_frame_lease, 0) != pdTRUE) {
        return NULL;
    }
    if (xQueueReceive(s_latest, &fb, 0) != pdTRUE) {
        xSemaphoreGive(s_frame_lease);
        return NULL;
    }
    return fb;
}

void camera_frame_return(camera_fb_t *fb)
{
    esp_camera_fb_return(fb);
    xSemaphoreGive(s_frame_lease);
}

static bool discard_pending(void)
{
    camera_fb_t *old;
    if (xQueueReceive(s_latest, &old, 0) != pdTRUE) {
        return false;
    }
    esp_camera_fb_return(old);
    return true;
}

void camera_capture_loop(void)
{
    unsigned failures = 0;
    unsigned recoveries = 0;
    unsigned captured = 0, replaced = 0;
    int64_t start_us = esp_timer_get_time();
    for (;;) {
        int64_t now = esp_timer_get_time();
        if (now - start_us >= CAPTURE_STATS_US) {
            unsigned fps10 = (unsigned)(captured * 10000000LL / (now - start_us));
            ESP_LOGI(TAG, "capture_fps=%u.%u captured=%u replaced=%u recoveries=%u",
                     fps10 / 10, fps10 % 10, captured, replaced, recoveries);
            captured = replaced = 0;
            start_us = now;
        }
        camera_fb_t *fb = esp_camera_fb_get();
        if (valid_jpeg(fb)) {
            failures = 0;
            // Never overwrite a pointer without returning the old frame.
            ++captured;
            if (discard_pending()) {
                ++replaced;
            }
            if (xQueueSend(s_latest, &fb, 0) != pdTRUE) {
                esp_camera_fb_return(fb);
            }
            continue;
        }

        ++failures;
        ESP_LOGW(TAG, "Capture %s (%u/%u)", fb ? "invalid JPEG" : "timeout",
                 failures, CAPTURE_FAILURE_LIMIT);
        if (fb) {
            esp_camera_fb_return(fb);
        }
        discard_pending();
        if (failures < CAPTURE_FAILURE_LIMIT) {
            continue;
        }

        // No further enqueues until the self-test passes. Wait for a sender
        // still using PSRAM, including one that raced with discard_pending().
        ++recoveries;
        ESP_LOGW(TAG, "Recovering camera, count=%u", recoveries);
        xSemaphoreTake(s_frame_lease, portMAX_DELAY);
        sensor_t *sensor = esp_camera_sensor_get();
        if (sensor) {
            log_jpeg_registers(sensor);
        }
        release_driver();
        xSemaphoreGive(s_frame_lease);
        wait_until_ready(true);
        failures = 0;
    }
}
