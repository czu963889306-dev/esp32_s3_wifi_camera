#pragma once

#include "network/stream_url.h"
#include "network/wifi_manager.h"

#define FORM_OPEN "<form method=\"post\" action=\"/web/cgi-bin/his3510/param.cgi\">"
#define PAGE_HEAD "<!doctype html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">" \
                  "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"

static const char provision_page_format[] =
    PAGE_HEAD
    "<title>Maturo图传相机配网页面</title>"
    "<style>"
    "body{margin:0;font-family:Arial,sans-serif;background:#f4f6f8;color:#1f2933;}"
    "main{max-width:560px;margin:40px auto;padding:24px;background:#fff;border:1px solid #d9e2ec;border-radius:8px;}"
    "h1{font-size:22px;margin:0 0 16px;}"
    "p{font-size:14px;line-height:1.5;color:#52606d;}"
    "label{display:block;font-size:14px;margin:16px 0 6px;}"
    "input,select{box-sizing:border-box;width:100%%;height:42px;padding:0 12px;border:1px solid #bcccdc;border-radius:6px;font-size:15px;}"
    "button{width:100%%;height:42px;margin-top:20px;border:0;border-radius:6px;background:#ff9800;color:white;font-size:15px;font-weight:700;}"
    "fieldset{border:0;padding:0;margin:0;min-width:0;}"
    ".meta{padding:10px 12px;background:#f0f4f8;border-radius:6px;}"
    "[role=alert]{color:#982c20;}[aria-invalid=true]{border-color:#982c20;}"
    "</style></head><body><main>"
    "<h1>Maturo图传相机配网页面</h1>"
    "<p class=\"meta\">网络模式: %s<br>当前视频模式: %s<br>配网地址: http://" IPSTR "/</p>"
    "<p id=\"feedback\" role=\"alert\">%s</p>"
    FORM_OPEN
    "<input type=\"hidden\" name=\"cmd\" value=\"%s\">"
    "<label for=\"mode\">视频模式</label><select id=\"mode\" name=\"mode\"%s>"
    "<option value=\"microros\"%s>micro-ROS (UDP)</option>"
    "<option value=\"http\"%s>HTTP 视频流 (MJPEG)</option>"
    "<option value=\"rtsp\"%s>RTSP</option></select>"
    "<p id=\"http-info\"%s>%s</p>"
    "<p id=\"rtsp-info\"%s>RTSP 播放地址（TCP）<br><code>" RTSP_URL_FORMAT "</code>%s</p>"
    "<fieldset id=\"ros\"%s>"
    "<label for=\"agent-ip\">micro-ROS Agent IPv4 地址</label>"
    "<input id=\"agent-ip\" name=\"agent_ip\" maxlength=\"15\" value=\"%s\" required%s>"
    "<label for=\"agent-port\">Agent UDP 端口</label>"
    "<input id=\"agent-port\" name=\"agent_port\" type=\"number\" min=\"1\" max=\"65535\" value=\"%s\" required%s>"
    "<label for=\"topic\">ROS 2 图像话题</label>"
    "<input id=\"topic\" name=\"topic\" value=\"%s\" maxlength=\"%u\" required%s "
    "pattern=\"/?[A-Za-z_][A-Za-z0-9_]*(/[A-Za-z_][A-Za-z0-9_]*)*\">"
    "<p>例如 /front_camera/image/compressed。用 / 分隔各段，每段以英文字母或下划线开头，后续可含数字。</p>"
    "<p>ROS Domain ID: %lu</p></fieldset>"
    "%s"
    "<label for=\"ssid\">Wi-Fi 名称</label><input id=\"ssid\" name=\"-wf_ssid\" maxlength=\"32\" value=\"%s\" required%s>"
    "<label for=\"password\">Wi-Fi 密码（%s）</label>"
    "<input id=\"password\" name=\"-wf_key\" type=\"password\" maxlength=\"64\"%s%s>"
    "<button type=\"submit\">%s</button></form>"
    "<p>连接路由器后使用路由器分配的 IP。配网热点地址为 http://" WIFI_MANAGER_AP_IP "/。</p>"
    "</main><script>(function(){"
    "const mode=document.getElementById('mode'),ros=document.getElementById('ros');"
    "function syncMode(){"
    "ros.hidden=ros.disabled=mode.value!=='microros';"
    "document.getElementById('http-info').hidden=mode.value!=='http';"
    "document.getElementById('rtsp-info').hidden=mode.value!=='rtsp';}"
    "mode.addEventListener('change',syncMode);window.addEventListener('pageshow',syncMode);syncMode();"
    "})();</script></body></html>";

static const char separate_wifi_form[] =
    "<button type=\"submit\">保存视频设置并重启</button></form>"
    FORM_OPEN "<input type=\"hidden\" name=\"cmd\" value=\"setwirelessattr\">";

static const char provision_receipt_format[] =
    PAGE_HEAD "<title>配置已保存</title></head><body><main>"
    "<h1>配置已保存，相机即将重启</h1>"
    "<p>%s%s</p><p>%s%s</p><p>%s</p>"
    "<p>相机加入目标 Wi-Fi 后，请将手机或电脑切换到同一网络。通过路由器的设备列表、"
    "设备发现或串口命令 <code>wifi get</code> 查询相机的新 IP，再打开该地址的配置页。</p>"
    "<p>如果相机仍在热点模式或连接失败后恢复热点，请重新连接相机热点 %s，打开 "
    "<a href=\"http://" WIFI_MANAGER_AP_IP "/\">http://" WIFI_MANAGER_AP_IP "/</a> 继续配置。</p>"
    "</main></body></html>";
