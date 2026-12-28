// Host fixture for the firmware's registered provisioning routes.
#include <arpa/inet.h>
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_ARG 1
#define ESP_ERR_NVS_NOT_FOUND 2
#define ESP_ERROR_CHECK(call) assert((call) == ESP_OK)
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGE(tag, ...) ((void)(tag))

#define CONFIG_CAMERA_ROS_AGENT_IP "192.168.31.69"
#define CONFIG_CAMERA_ROS_AGENT_PORT 8888
#define CONFIG_CAMERA_ROS_TOPIC "/camera/image"
#define CONFIG_CAMERA_ROS_FRAME_ID "camera"
#define CONFIG_CAMERA_ROS_DOMAIN_ID 0
#define CONFIG_CAMERA_ROS_FPS 25

#include "config/device_config.h"
static device_config_t stored;
static int video_writes, wifi_writes, reboots;
static const char *fault, *network;
typedef int nvs_handle_t;
enum { NVS_READONLY, NVS_READWRITE };
static int nvs_open(const char *name, int mode, int *handle) {
    *handle = mode;
    return strcmp(name, "camera_cfg") ? ESP_ERR_NVS_NOT_FOUND : ESP_OK;
}
static void nvs_close(int handle) { (void)handle; }
static int nvs_get_blob(int handle, const char *key, void *out, size_t *len) {
    if (!stored.version) return ESP_ERR_NVS_NOT_FOUND;
    assert(*len == sizeof(stored));
    memcpy(out, &stored, *len);
    return ESP_OK;
}
static int nvs_set_blob(int handle, const char *key, const void *in, size_t len) {
    ++video_writes;
    if (!strcmp(fault, "video")) return ESP_FAIL;
    assert(len == sizeof(stored));
    memcpy(&stored, in, len);
    return ESP_OK;
}
#define nvs_commit(handle) ESP_OK
static int nvs_get_str(int handle, const char *key, char *out, size_t *len) {
    return ESP_ERR_NVS_NOT_FOUND;
}
static int nvs_get_u16(int handle, const char *key, uint16_t *out) {
    return ESP_ERR_NVS_NOT_FOUND;
}
#include "config/device_config.c"

typedef unsigned char esp_ip4_addr_t;
#define IPSTR "%d.%d.%d.%d"
#define IP2STR(ip) 192, 168, 1, *(ip)
esp_ip4_addr_t wifi_manager_get_ip(void) { return !strcmp(network, "AP") ? 88 : 42; }
const char *wifi_manager_get_mode_name(void) { return network; }
const char *wifi_manager_get_device_name(void) { return "Maturo_CAM_Test"; }
bool wifi_manager_is_ap_mode(void) { return !strcmp(network, "AP"); }
esp_err_t wifi_manager_save_sta(const char *ssid, const char *password) {
    ++wifi_writes;
    if (getenv("EXPECTED_SSID")) assert(!strcmp(ssid, getenv("EXPECTED_SSID")));
    if (getenv("EXPECTED_KEY")) assert(!strcmp(password, getenv("EXPECTED_KEY")));
    return !strcmp(fault, "wifi") ? ESP_FAIL : ESP_OK;
}

typedef void *httpd_handle_t;
typedef struct {
    const char *body;
    size_t content_len, offset;
    int status;
} httpd_req_t;
typedef esp_err_t (*handler_t)(httpd_req_t *);
typedef struct { const char *uri; int method; handler_t handler; void *user_ctx; } httpd_uri_t;
typedef struct { int stack_size, max_uri_handlers, max_open_sockets; bool lru_purge_enable; } httpd_config_t;
enum { HTTP_GET, HTTP_POST, HTTPD_500_INTERNAL_SERVER_ERROR = 500 };
#define HTTPD_DEFAULT_CONFIG() ((httpd_config_t){0})
#define HTTPD_RESP_USE_STRLEN (-1)
#define HTTPD_SOCK_ERR_TIMEOUT (-2)
static handler_t get_page, post_form;
static int httpd_stop(httpd_handle_t server) { return ESP_OK; }
static int httpd_start(httpd_handle_t *server, httpd_config_t *cfg) {
    *server = &get_page;
    return ESP_OK;
}
static int httpd_register_uri_handler(httpd_handle_t server, const httpd_uri_t *route) {
    if (route->method == HTTP_GET && !strcmp(route->uri, "/"))
        get_page = route->handler;
    if (route->method == HTTP_POST && !strcmp(route->uri, "/web/cgi-bin/his3510/param.cgi"))
        post_form = route->handler;
    return ESP_OK;
}
static int httpd_req_recv(httpd_req_t *r, char *out, size_t len) {
    if (len > 13) len = 13;  // Split percent escapes and key/value pairs across reads.
    assert(r->offset + len <= r->content_len);
    memcpy(out, r->body + r->offset, len);
    r->offset += len;
    return (int)len;
}
static void httpd_resp_set_status(httpd_req_t *r, const char *status) { r->status = atoi(status); }
static void httpd_resp_set_type(httpd_req_t *r, const char *type) {}
static void httpd_resp_set_hdr(httpd_req_t *r, const char *name, const char *value) {}
static int httpd_resp_send(httpd_req_t *r, const char *data, int len) {
    fwrite(data, 1, len < 0 ? strlen(data) : (size_t)len, stdout);
    return ESP_OK;
}
static int httpd_resp_send_err(httpd_req_t *r, int status, const char *message) {
    r->status = status;
    return httpd_resp_send(r, message, -1);
}
static void esp_restart(void) { ++reboots; }
#define pdMS_TO_TICKS(ms) (ms)
static void vTaskDelay(int ms) { assert(ms > 0); }
#include "network/stream_url.c"
void captive_dns_start(void) {}
#include "tasks/network/provision/web_config.c"

int main(int argc, char **argv) {
    assert(argc >= 5);
    network = argv[1];
    fault = "";
    if (*argv[2]) {
        device_config_t initial;
        assert(device_config_load(&initial) == ESP_OK);
        assert(strlen(argv[2]) < sizeof(initial.mode));
        strcpy(initial.mode, argv[2]);
        assert(device_config_save(&initial) == ESP_OK);
    }
    assert(device_config_init() == ESP_OK);
    assert(start_config_webserver() && get_page && post_form);
    video_writes = 0;
    fault = argv[3];
    for (int i = 4; i < argc; ++i) {
        httpd_req_t req = {.body = argv[i], .content_len = strlen(argv[i]), .status = 200};
        handler_t handler = !strcmp(argv[i], "GET") ? get_page : post_form;
        assert(handler(&req) == ESP_OK);
        const device_config_t *saved = stored.version ? &stored : device_config_get();
        printf("\n%d %d %d %d %s %s %u %s%c", req.status, video_writes, wifi_writes, reboots,
               saved->mode, saved->agent_ip, (unsigned)saved->agent_port, saved->topic, 0);
        fault = "";  // A second submission retries against the same in-memory storage.
    }
}
