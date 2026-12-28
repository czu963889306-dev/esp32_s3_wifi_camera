#include "web_mjpeg.h"
#include "config/device_config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "platform/camera_init.h"
#include "esp_timer.h"
#include "esp_err.h"
#include "esp_log.h"

static const char *TAG = "WEB_MJPEG";

#define STREAM_BOUNDARY "frame"

static const char *STREAM_CONTENT_TYPE =
    "multipart/x-mixed-replace;boundary=" STREAM_BOUNDARY;

static const char FRAME_HEADER[] =
    "\r\n--" STREAM_BOUNDARY "\r\nContent-Type: image/jpeg\r\n\r\n";

static esp_err_t stream_handler(httpd_req_t *req)
{
    esp_err_t res = httpd_resp_set_type(req, STREAM_CONTENT_TYPE);
    if (res != ESP_OK) {
        return res;
    }

    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    ESP_LOGI(TAG, "MJPEG client connected");

    const unsigned fps = device_config_get()->fps;
    const int64_t period_us = (1000000 + fps - 1) / fps;
    int64_t next_us = 0;
    int64_t last_ok_us = esp_timer_get_time();
    while (res == ESP_OK) {
        int64_t now = esp_timer_get_time();
        if (now < next_us) {
            TickType_t ticks = pdMS_TO_TICKS((next_us - now) / 1000);
            vTaskDelay(ticks ? ticks : 1);
            continue;
        }
        camera_fb_t *fb = camera_frame_get();
        if (!fb) {
            // Keep the client through a camera restart, but do not occupy
            // the only HTTP streaming connection indefinitely.
            if (esp_timer_get_time() - last_ok_us >= 15000000) {
                ESP_LOGW(TAG, "No video for 15 s, closing stream");
                return ESP_FAIL;
            }
            continue;
        }
        next_us = esp_timer_get_time() + period_us;
        res = httpd_resp_send_chunk(req, FRAME_HEADER, sizeof(FRAME_HEADER) - 1);
        if (res == ESP_OK) {
            res = httpd_resp_send_chunk(req, (const char *)fb->buf, fb->len);
        }
        camera_frame_return(fb);
        last_ok_us = esp_timer_get_time();
    }

    ESP_LOGW(TAG, "MJPEG client disconnected");
    return res;
}

httpd_handle_t start_webserver(void)
{
    httpd_handle_t server = NULL;

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 81;
    config.ctrl_port = 32769;
    config.max_uri_handlers = 1;
    config.max_open_sockets = 1;
    config.lru_purge_enable = true;
    config.send_wait_timeout = 2;
    config.stack_size = 8192;

    esp_err_t ret = httpd_start(&server, &config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: 0x%x", ret);
        return NULL;
    }

    httpd_uri_t root_stream_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = stream_handler,
        .user_ctx = NULL
    };

    ret = httpd_register_uri_handler(server, &root_stream_uri);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot register stream handler: %s", esp_err_to_name(ret));
        httpd_stop(server);
        return NULL;
    }

    ESP_LOGI(TAG, "HTTP MJPEG stream started: http://<ESP32_IP>:%d/", config.server_port);
    return server;
}
