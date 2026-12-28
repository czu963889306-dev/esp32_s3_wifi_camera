#include "app_runtime.h"

#include "esp_err.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "config/device_config.h"
#include "network/udp_discovery.h"
#include "network/wifi_manager.h"
#include "platform/board_control.h"
#include "platform/camera_init.h"
#include "tasks/io/i2c_slave_comm.h"
#include "tasks/io/serial_config.h"
#include "tasks/network/http/web_mjpeg.h"
#include "tasks/network/microros/ros_camera.h"
#include "tasks/network/provision/web_config.h"
#include "tasks/network/rtsp/rtsp_server.h"

static const char *TAG = "APP_RUNTIME";

static esp_err_t start_stream(void)
{
    if (device_mode("http")) {
        return start_webserver() ? ESP_OK : ESP_FAIL;
    }
    if (device_mode("rtsp")) {
        return rtsp_server_start();
    }
    return ros_camera_start();
}

void app_runtime_startup(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    ESP_ERROR_CHECK(board_control_start());
    ret = device_config_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Camera config load failed (%s). Hold BOOT for factory reset", esp_err_to_name(ret));
        return;
    }
    ESP_ERROR_CHECK(serial_config_start());

    ESP_ERROR_CHECK(wifi_manager_start());
    ESP_ERROR_CHECK(i2c_slave_comm_start());

    if (!start_config_webserver()) {
        ESP_LOGW(TAG, "Wi-Fi config webserver not started");
    }

    ESP_ERROR_CHECK(udp_discovery_start());

    camera_start();
    while ((ret = start_stream()) != ESP_OK) {
        ESP_LOGW(TAG, "Stream startup failed (%s), retry in 5 s", esp_err_to_name(ret));
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
    camera_capture_loop();
}
