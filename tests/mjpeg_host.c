// Exercise the actual HTTP handler without a socket or camera.
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int esp_err_t, httpd_req_t;
typedef unsigned TickType_t;
typedef void *httpd_handle_t;
typedef esp_err_t (*handler_t)(httpd_req_t *);
typedef struct { const char *uri; int method; handler_t handler; void *user_ctx; } httpd_uri_t;
typedef struct {
    int server_port, ctrl_port, max_uri_handlers, max_open_sockets;
    int send_wait_timeout, stack_size;
    bool lru_purge_enable;
} httpd_config_t;
typedef struct { uint8_t *buf; size_t len; } camera_fb_t;
enum { ESP_OK = 0, ESP_FAIL = -1, SEND_ERROR = -2, HTTP_GET = 1 };
#define HTTPD_DEFAULT_CONFIG() ((httpd_config_t){0})
#define pdMS_TO_TICKS(ms) ((ms) / 10)
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGW ESP_LOGI
#define ESP_LOGE ESP_LOGI

#include "config/device_config.h"
#include "platform/camera_init.h"
static const device_config_t config = {.fps = 25};
const device_config_t *device_config_get(void) { return &config; }

static const char *scenario;
static bool active, borrowed;
static handler_t handler;
static int64_t now;
static unsigned frames, returned, chunks, misses;
static uint8_t jpeg[] = {0xff, 0xd8, 0xff, 0xe0, 0xff, 0xd9};
static camera_fb_t frame = {jpeg, sizeof(jpeg)};
static bool test(const char *name) { return !strcmp(scenario, name); }
static int64_t esp_timer_get_time(void) { return now; }
static void vTaskDelay(TickType_t ticks)
{
    assert(ticks && !borrowed);
    now += ticks * 10000;
}

camera_fb_t *camera_frame_get(void)
{
    assert(active && !borrowed);
    // Two gaps shorter than the inactivity limit, together longer than it.
    if (test("timeout") || (test("recover") && frames && misses < 80 * frames)) {
        now += 100000;
        ++misses;
        return NULL;
    }
    assert(++frames <= 4);
    borrowed = true;
    return &frame;
}

void camera_frame_return(camera_fb_t *fb)
{
    assert(fb == &frame && borrowed);
    borrowed = false;
    ++returned;
}

static int httpd_start(httpd_handle_t *server, const httpd_config_t *cfg)
{
    assert(!active && cfg->server_port == 81 && cfg->max_open_sockets == 1);
    assert(cfg->send_wait_timeout > 0);
    *server = &active;
    active = true;
    return ESP_OK;
}

static int httpd_stop(httpd_handle_t server)
{
    assert(server == &active && active && !borrowed);
    active = false;
    return ESP_OK;
}

static int httpd_register_uri_handler(httpd_handle_t server, const httpd_uri_t *uri)
{
    assert(active && server == &active && !strcmp(uri->uri, "/") && uri->method == HTTP_GET);
    if (test("registration")) return ESP_FAIL;
    handler = uri->handler;
    return ESP_OK;
}

static int httpd_resp_set_type(httpd_req_t *req, const char *type)
{
    assert(req && !strcmp(type, "multipart/x-mixed-replace;boundary=frame"));
    return ESP_OK;
}

static int httpd_resp_set_hdr(httpd_req_t *req, const char *key, const char *value)
{
    assert(req && key && value);
    return ESP_OK;
}

static int httpd_resp_send_chunk(httpd_req_t *req, const char *data, size_t len)
{
    assert(req && borrowed);
    if (++chunks % 2) {
        static const char header[] = "\r\n--frame\r\nContent-Type: image/jpeg\r\n\r\n";
        assert(len == sizeof(header) - 1 && !memcmp(data, header, len));
        printf("start_us=%lld\n", (long long)now);
        return test("header") ? SEND_ERROR : ESP_OK;
    }
    assert(data == (const char *)jpeg && len == sizeof(jpeg));
    if (test("slow") && frames == 1) now += 125000;
    return test("payload") || (test("recover") && frames == 3) || frames == 4
               ? SEND_ERROR : ESP_OK;
}

#include "tasks/network/http/web_mjpeg.c"

int main(int argc, char **argv)
{
    assert(argc == 2);
    scenario = argv[1];
    httpd_handle_t server = start_webserver();
    if (test("registration")) {
        assert(!server && !active && !handler);
        return 0;
    }
    assert(server && active && handler);
    httpd_req_t req = 1;
    int rc = handler(&req);
    assert(rc == (test("timeout") ? ESP_FAIL : SEND_ERROR));
    assert(!borrowed && returned == frames && active);
    printf("returned=%u chunks=%u misses=%u now=%lld\n",
           returned, chunks, misses, (long long)now);
}
