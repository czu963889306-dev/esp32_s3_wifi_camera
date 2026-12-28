#include "web_config.h"
#include "captive_dns.h"
#include "provision_page.h"
#include "network/stream_url.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "network/wifi_manager.h"
#include "config/device_config.h"

static const char *TAG = "WEB_CONFIG";

static esp_err_t captive_probe_handler(httpd_req_t *req)
{
    char location[64];
    snprintf(location, sizeof(location), "http://%s/", WIFI_MANAGER_AP_IP);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", location);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, "", 0);
}

typedef enum { FIELD_MISSING, FIELD_VALID, FIELD_INVALID } form_field_t;

static form_field_t form_get_value(const char *body, const char *key, char *value, size_t capacity)
{
    size_t key_len = strlen(key);
    for (const char *p = body; *p; ) {
        const char *end = p + strcspn(p, "&");
        if ((size_t)(end - p) > key_len && p[key_len] == '=' && !memcmp(p, key, key_len)) {
            size_t len = 0;
            for (p += key_len + 1; p < end; ++p) {
                char ch = *p;
                if (ch == '%') {
                    if (end - p < 3 || !isxdigit((unsigned char)p[1]) ||
                        !isxdigit((unsigned char)p[2])) {
                        value[0] = '\0';
                        return FIELD_INVALID;
                    }
                    char hex[] = {p[1], p[2], 0};
                    ch = (char)strtoul(hex, NULL, 16);
                    p += 2;
                } else if (ch == '+') {
                    ch = ' ';
                }
                if (!ch || len + 1 >= capacity) {
                    value[0] = '\0';
                    return FIELD_INVALID;
                }
                value[len++] = ch;
            }
            value[len] = '\0';
            return FIELD_VALID;
        }
        p = *end ? end + 1 : end;
    }
    return FIELD_MISSING;
}

typedef enum { COMBINED, VIDEO_ONLY, WIFI_ONLY } provision_command_t;
typedef enum { VALID, BAD_MODE, BAD_IP, BAD_PORT, BAD_TOPIC, BAD_ENABLE, BAD_SSID, BAD_KEY } input_error_t;

static const char *const input_messages[] = {
    [BAD_MODE] = "请选择支持的视频模式。",
    [BAD_IP] = "请输入有效的 Agent 单播 IPv4 地址。",
    [BAD_PORT] = "Agent UDP 端口应为 1 到 65535 的整数。",
    [BAD_TOPIC] = "请输入有效的 ROS 2 图像话题，最多 95 个字符。",
    [BAD_ENABLE] = "Wi-Fi 启用参数应为 1。",
    [BAD_SSID] = "请输入 1 到 32 字节的 Wi-Fi 名称。",
    [BAD_KEY] = "Wi-Fi 密码应为 8 到 64 字节，开放网络请留空。",
};

typedef struct {
    device_config_t video;
    char port[6];
    char ssid[33];
    char password[65];
    bool write_video;
} provision_form_t;

static esp_err_t load_form(provision_form_t *form)
{
    esp_err_t err = device_config_load(&form->video);
    if (err == ESP_OK) {
        snprintf(form->port, sizeof(form->port), "%u", (unsigned)form->video.agent_port);
    }
    return err;
}

// Callers reserve six bytes per input byte for HTML text and double-quoted attributes.
static void escape_html(char *out, const char *in)
{
    for (; *in; ++in) {
        const char *entity;
        switch (*in) {
            case '&': entity = "&amp;"; break;
            case '<': entity = "&lt;"; break;
            case '>': entity = "&gt;"; break;
            case '"': entity = "&quot;"; break;
            default: *out++ = *in; continue;
        }
        size_t len = strlen(entity);
        memcpy(out, entity, len);
        out += len;
    }
    *out = '\0';
}

__attribute__((format(printf, 2, 3)))
static esp_err_t send_html(httpd_req_t *req, const char *format, ...)
{
    char *html;
    va_list args;
    va_start(args, format);
    int len = vasprintf(&html, format, args);
    va_end(args);
    if (len < 0) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "页面生成失败");
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, html, len);
    free(html);
    return err;
}

static esp_err_t render_form(httpd_req_t *req, const provision_form_t *form, bool combined,
                             input_error_t error, const char *message)
{
    const char *invalid = " aria-invalid=\"true\" aria-describedby=\"feedback\" autofocus";
    const device_config_t *video = &form->video;
    char ssid[6 * sizeof(form->ssid)], agent_ip[6 * sizeof(video->agent_ip)];
    char topic[6 * sizeof(video->topic)], port[6 * sizeof(form->port)];
    escape_html(ssid, form->ssid);
    escape_html(agent_ip, video->agent_ip);
    escape_html(topic, video->topic);
    escape_html(port, form->port);
    esp_ip4_addr_t ip = wifi_manager_get_ip();
    char http_info[128] = "保存视频设置并重启后，可在此观看 HTTP 视频流。";
    if (device_mode("http")) {
        char url[64];
        stream_url_get(url, sizeof(url));
        snprintf(http_info, sizeof(http_info), "<a href=\"%s\">观看 HTTP 视频流</a>", url);
    }
    return send_html(req, provision_page_format,
        wifi_manager_get_mode_name(), device_config_get()->mode, IP2STR(&ip), message,
        combined ? "setprovision" : "setvideomode", error == BAD_MODE ? invalid : "",
        !strcmp(video->mode, "microros") ? " selected" : "",
        !strcmp(video->mode, "http") ? " selected" : "",
        !strcmp(video->mode, "rtsp") ? " selected" : "",
        !strcmp(video->mode, "http") ? "" : " hidden", http_info,
        !strcmp(video->mode, "rtsp") ? "" : " hidden", IP2STR(&ip),
        device_mode("rtsp") ? "" : "<br>保存视频设置并重启后可播放。",
        !strcmp(video->mode, "microros") ? "" : " hidden disabled",
        agent_ip, error == BAD_IP ? invalid : "", port, error == BAD_PORT ? invalid : "",
        topic, (unsigned)(sizeof(video->topic) - 1), error == BAD_TOPIC ? invalid : "",
        (unsigned long)video->domain_id, combined ? "" : separate_wifi_form,
        ssid, error == BAD_SSID ? invalid : "",
        form->password[0] ? "请重新输入" : "开放网络留空",
        form->password[0] ? " required" : "", error == BAD_KEY ? invalid : "",
        combined ? "保存 Wi-Fi 和视频设置并重启" : "保存 Wi-Fi 并重启");
}

static esp_err_t page_error(httpd_req_t *req, const char *status, const char *message)
{
    httpd_resp_set_status(req, status);
    return send_html(req, PAGE_HEAD "<title>配置未完成</title></head><body><p>%s</p>"
                     "<a href=\"/\">返回配置页重试</a></body></html>", message);
}

static esp_err_t wifi_page_handler(httpd_req_t *req)
{
    provision_form_t form = {0};
    if (load_form(&form) != ESP_OK) {
        return page_error(req, "500 Internal Server Error", "读取视频配置失败。");
    }
    return render_form(req, &form, wifi_manager_is_ap_mode(), VALID, "");
}

static input_error_t read_wifi_form(const char *body, provision_form_t *form)
{
    char enable[4];
    form_field_t enabled = form_get_value(body, "-wf_enable", enable, sizeof(enable));
    form_field_t ssid = form_get_value(body, "-wf_ssid", form->ssid, sizeof(form->ssid));
    form_field_t key = form_get_value(body, "-wf_key", form->password, sizeof(form->password));
    if (enabled != FIELD_MISSING && (enabled != FIELD_VALID || strcmp(enable, "1")))
        return BAD_ENABLE;
    if (ssid != FIELD_VALID || !*form->ssid)
        return BAD_SSID;
    if (key != FIELD_VALID || (*form->password && strlen(form->password) < 8))
        return BAD_KEY;
    return VALID;
}

static input_error_t read_video_form(const char *body, provision_command_t cmd, provision_form_t *form)
{
    device_config_t *video = &form->video;
    form->write_video = cmd != WIFI_ONLY;
    if (form->write_video &&
        (form_get_value(body, "mode", video->mode, sizeof(video->mode)) != FIELD_VALID ||
         !device_config_valid_mode(video->mode))) {
        return BAD_MODE;
    }
    if (strcmp(video->mode, "microros") != 0)
        return VALID;

    form_field_t ip = form_get_value(body, "agent_ip", video->agent_ip, sizeof(video->agent_ip));
    form_field_t port = form_get_value(body, "agent_port", form->port, sizeof(form->port));
    form_field_t topic = FIELD_MISSING;
    if (cmd != WIFI_ONLY)
        topic = form_get_value(body, "topic", video->topic, sizeof(video->topic));

    // Legacy commands can omit the Agent pair and setvideomode can omit the topic.
    if (cmd == COMBINED || ip != FIELD_MISSING || port != FIELD_MISSING) {
        if (ip != FIELD_VALID || !device_config_valid_agent_ip(video->agent_ip))
            return BAD_IP;
        if (port != FIELD_VALID || !*form->port || strspn(form->port, "0123456789") != strlen(form->port))
            return BAD_PORT;
        video->agent_port = strtoul(form->port, NULL, 10);
        if (video->agent_port < 1 || video->agent_port > 65535)
            return BAD_PORT;
        form->write_video = true;
    }
    if ((topic != FIELD_MISSING || cmd == COMBINED) &&
        (topic != FIELD_VALID || !device_config_valid_topic(video->topic)))
        return BAD_TOPIC;
    return VALID;
}

static esp_err_t send_receipt(httpd_req_t *req, const provision_form_t *form, bool wrote_wifi)
{
    char ssid[6 * sizeof(form->ssid)], ros[256] = "";
    escape_html(ssid, form->ssid);
    if (form->write_video && !strcmp(form->video.mode, "microros")) {
        // These fields have passed the IPv4 and ROS path validators.
        snprintf(ros, sizeof(ros), "micro-ROS Agent %s，UDP 端口 %u，图像话题 %s。",
                 form->video.agent_ip, (unsigned)form->video.agent_port, form->video.topic);
    }
    return send_html(req, provision_receipt_format,
        wrote_wifi ? "已保存目标 Wi-Fi 名称和连接设置：" : "重启后沿用已保存的 Wi-Fi 设置。",
        ssid, form->write_video ? "已保存视频模式：" : "沿用视频模式：",
        form->video.mode, ros, wifi_manager_get_device_name());
}

static esp_err_t wifi_param_handler(httpd_req_t *req)
{
    // Even if every value byte is encoded as %HH, all combined fields fit in 800 bytes
    // (32-byte SSID, 64-byte key, 95-byte topic, IPv4, port, mode and command).
    char body[1024];
    if (req->content_len == 0 || req->content_len >= sizeof(body)) {
        return page_error(req, "400 Bad Request", "表单长度无效，本次未保存。");
    }
    size_t received = 0;
    while (received < req->content_len) {
        int ret = httpd_req_recv(req, body + received, req->content_len - received);
        if (ret == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (ret <= 0)
            return ESP_FAIL;
        received += ret;
    }
    body[received] = '\0';

    char command[32];
    provision_command_t cmd;
    if (memchr(body, '\0', received) ||
        form_get_value(body, "cmd", command, sizeof(command)) != FIELD_VALID) {
        return page_error(req, "400 Bad Request", "表单命令无效，本次未保存。");
    }
    if (!strcmp(command, "setprovision"))
        cmd = COMBINED;
    else if (!strcmp(command, "setvideomode"))
        cmd = VIDEO_ONLY;
    else if (!strcmp(command, "setwirelessattr"))
        cmd = WIFI_ONLY;
    else
        return page_error(req, "400 Bad Request", "未知表单命令，本次未保存。");

    provision_form_t form = {0};
    if (load_form(&form) != ESP_OK) {
        return page_error(req, "500 Internal Server Error", "读取视频配置失败，本次未保存。");
    }
    input_error_t wifi_error = cmd == VIDEO_ONLY ? VALID : read_wifi_form(body, &form);
    input_error_t video_error = read_video_form(body, cmd, &form);
    input_error_t error = wifi_error != VALID ? wifi_error : video_error;
    if (error != VALID) {
        char message[192];
        snprintf(message, sizeof(message), "本次未保存。%s%s", input_messages[error],
                 cmd == VIDEO_ONLY ? "" : "有密码的网络请重新输入密码。");
        httpd_resp_set_status(req, "400 Bad Request");
        return render_form(req, &form, cmd == COMBINED, error, message);
    }

    esp_err_t err = ESP_OK;
    const char *failure = NULL;
    if (form.write_video) {
        err = device_config_save(&form.video);
        if (err != ESP_OK)
            failure = "视频设置写入失败，Wi-Fi 设置未写入。相机尚未重启，请重新提交。";
    }
    if (err == ESP_OK && cmd != VIDEO_ONLY) {
        err = wifi_manager_save_sta(form.ssid, form.password);
        if (err != ESP_OK)
            failure = form.write_video
                ? "视频设置已保存，Wi-Fi 设置可能仅部分写入。相机尚未重启，请核对名称和密码并重新提交。"
                : "Wi-Fi 设置可能仅部分写入。相机尚未重启，请核对名称和密码并重新提交。";
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Save failed: %s", esp_err_to_name(err));
        httpd_resp_set_status(req, "500 Internal Server Error");
        return render_form(req, &form, cmd == COMBINED, VALID, failure);
    }

    esp_err_t response = send_receipt(req, &form, cmd != VIDEO_ONLY);
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
    return response;
}

static esp_err_t handshake_handler(httpd_req_t *req)
{
    const device_config_t *config = device_config_get();
    char json[1024];
    char resolved_topic[164];
    device_config_resolved_topic(config, resolved_topic, sizeof(resolved_topic));
    esp_ip4_addr_t ip = wifi_manager_get_ip();
    const char *device_name = wifi_manager_get_device_name();
    char stream_url[64];
    stream_url_get(stream_url, sizeof(stream_url));

    int len = snprintf(
        json,
        sizeof(json),
        "{"
        "\"ok\":true,"
        "\"name\":\"%s\","
        "\"ip\":\"" IPSTR "\","
        "\"mode\":\"%s\","
        "\"config_url\":\"http://" IPSTR "/\","
        "\"stream_url\":\"%s\","
        "\"video_mode\":\"%s\","
        "\"ros_topic\":\"%s\","
        "\"ros_namespace\":\"%s\","
        "\"ros_resolved_topic\":\"%s\","
        "\"ros_type\":\"sensor_msgs/msg/CompressedImage\","
        "\"ros_frame_id\":\"%s\","
        "\"ros_domain_id\":%d,"
        "\"agent_ip\":\"%s\","
        "\"agent_port\":%u"
        "}\n",
        device_name,
        IP2STR(&ip),
        wifi_manager_get_mode_name(),
        IP2STR(&ip),
        stream_url,
        config->mode,
        config->topic,
        config->ros_namespace,
        resolved_topic,
        config->frame_id,
        (int)config->domain_id,
        config->agent_ip,
        (unsigned)config->agent_port
    );

    if (len <= 0 || len >= sizeof(json)) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Handshake response too large");
    }

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}

httpd_handle_t start_config_webserver(void)
{
    httpd_handle_t server = NULL;

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 24;
    config.max_open_sockets = 4;
    config.lru_purge_enable = true;
    config.stack_size = 8192;

    esp_err_t ret = httpd_start(&server, &config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: 0x%x", ret);
        return NULL;
    }

    httpd_uri_t index_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = wifi_page_handler,
        .user_ctx = NULL,
    };

    httpd_uri_t wifi_uri = {
        .uri = "/web/wifi.html",
        .method = HTTP_GET,
        .handler = wifi_page_handler,
        .user_ctx = NULL,
    };

    httpd_uri_t param_uri = {
        .uri = "/web/cgi-bin/his3510/param.cgi",
        .method = HTTP_POST,
        .handler = wifi_param_handler,
        .user_ctx = NULL,
    };

    httpd_uri_t handshake_uri = {
        .uri = "/handshake",
        .method = HTTP_GET,
        .handler = handshake_handler,
        .user_ctx = NULL,
    };

    httpd_uri_t api_handshake_uri = {
        .uri = "/api/handshake",
        .method = HTTP_GET,
        .handler = handshake_handler,
        .user_ctx = NULL,
    };

    // Captive-portal probe URLs used by Android, iOS, Windows and Linux.
    // Redirecting them to the root page makes the Wi-Fi settings page open
    // automatically after joining the provisioning AP.
    static const char *const probe_paths[] = {
        "/generate_204", "/gen_204", "/hotspot-detect.html", "/connecttest.txt",
        "/ncsi.txt", "/success.txt", "/canonical.html", "/fwlink",
        "/library/test/success.html", "/mobile/status.php", "/redirect",
        "/check_network_status.txt",
    };
    for (size_t i = 0; i < sizeof(probe_paths) / sizeof(probe_paths[0]); ++i) {
        httpd_uri_t probe_uri = {
            .uri = probe_paths[i],
            .method = HTTP_GET,
            .handler = captive_probe_handler,
            .user_ctx = NULL,
        };
        if (httpd_register_uri_handler(server, &probe_uri) != ESP_OK) {
            httpd_stop(server);
            return NULL;
        }
    }

    const httpd_uri_t *routes[] = {
        &index_uri, &wifi_uri, &param_uri, &handshake_uri, &api_handshake_uri
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        if (httpd_register_uri_handler(server, routes[i]) != ESP_OK) {
            httpd_stop(server);
            return NULL;
        }
    }
    captive_dns_start();

    ESP_LOGI(TAG, "Wi-Fi config webserver started, handshake API enabled");
    return server;
}
