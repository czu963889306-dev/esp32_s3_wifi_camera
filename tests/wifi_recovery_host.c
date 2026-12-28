// Drive the real Wi-Fi event handler and retry task with scripted FreeRTOS waits.
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int esp_err_t, esp_event_base_t, esp_netif_t, nvs_handle_t;
typedef int BaseType_t, wifi_init_config_t;
typedef void *TaskHandle_t;
typedef unsigned EventBits_t, EventGroupHandle_t;
typedef struct { uint32_t addr; } esp_ip4_addr_t;
typedef struct { esp_ip4_addr_t ip, gw, netmask; } esp_netif_ip_info_t;
typedef struct { esp_netif_ip_info_t ip_info; } ip_event_got_ip_t;
typedef struct { unsigned reason; } wifi_event_sta_disconnected_t;
typedef struct { int rssi; unsigned primary; } wifi_ap_record_t;
typedef struct {
    struct { char ssid[32], password[64]; } sta;
    struct { char ssid[32]; int ssid_len, channel, max_connection, authmode; } ap;
} wifi_config_t;
enum { BIT0=1, BIT1=2, BIT2=4, BIT3=8, BIT4=16, BIT5=32 };
enum { pdFALSE, pdTRUE, pdPASS, ESP_FAIL, ESP_ERR_NO_MEM, ESP_ERR_NVS_NOT_FOUND,
       ESP_ERR_INVALID_ARG, ESP_ERR_WIFI_NOT_STARTED, ESP_ERR_WIFI_NOT_INIT,
       WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, WIFI_EVENT_STA_START, IP_EVENT,
       IP_EVENT_STA_GOT_IP, IP_EVENT_STA_LOST_IP, ESP_EVENT_ANY_ID,
       NVS_READONLY, NVS_READWRITE, WIFI_MODE_AP, WIFI_MODE_STA, WIFI_IF_STA,
       WIFI_IF_AP, WIFI_AUTH_OPEN, WIFI_PS_NONE, WIFI_BW_HT20, ESP_MAC_WIFI_STA };
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_OK 0
#define ESP_LOGI(tag, fmt, ...) do { (void)(tag); printf(fmt "\n", ##__VA_ARGS__); } while (0)
#define ESP_LOGW ESP_LOGI
#define ESP_ERROR_CHECK(call) assert((call) == ESP_OK)
#define ESP_ERROR_CHECK_WITHOUT_ABORT(call) ((void)(call))
#define ESP_RETURN_ON_ERROR(call, ...) do { int r = (call); if (r) return r; } while (0)
#define IPSTR "%u"
#define IP2STR(ip) ((ip)->addr)
#define WIFI_INIT_CONFIG_DEFAULT() 0
#define esp_err_to_name(e) "error"
#define esp_wifi_sta_get_ap_info(ap) ((ap)->rssi = 0, (ap)->primary = 1, ESP_OK)

// Unrelated NVS / interface initialization sections are discarded at link time.
int nvs_open(), nvs_get_str(), nvs_set_str(), nvs_commit(), nvs_erase_all(), nvs_close();
int esp_wifi_set_mode(), esp_wifi_set_config(), esp_wifi_start(), esp_wifi_stop(), esp_wifi_init();
int esp_wifi_set_ps(), esp_wifi_set_bandwidth(), esp_wifi_restore(), esp_event_handler_register();
int esp_netif_init(), esp_netif_str_to_ip4(), esp_netif_dhcps_stop(), esp_netif_dhcps_start();
int esp_netif_set_ip_info(), esp_netif_destroy_default_wifi(), esp_read_mac(), strlcpy();
esp_netif_t *esp_netif_create_default_wifi_sta(void), *esp_netif_create_default_wifi_ap(void);
int esp_event_loop_create_default(), xTaskCreate(), xEventGroupCreate(), vTaskDelay();

static jmp_buf done;
static unsigned bits, connects, disconnects, fail_connects;
static unsigned xEventGroupWaitBits(unsigned, unsigned, int, int, unsigned);
static unsigned xEventGroupGetBits(unsigned group) { return bits; }
static unsigned xEventGroupSetBits(unsigned group, unsigned mask) { return bits |= mask; }
static unsigned xEventGroupClearBits(unsigned group, unsigned mask)
{
    unsigned previous = bits;
    bits &= ~mask;
    return previous;
}
static int esp_wifi_connect(void) { return ++connects <= fail_connects ? ESP_FAIL : ESP_OK; }
static int esp_wifi_disconnect(void) { ++disconnects; return ESP_OK; }

#include "network/wifi_manager.c"

static void event(char code)
{
    ip_event_got_ip_t address = {.ip_info.ip.addr = 123};
    switch (code) {
    case 'G': wifi_event_handler(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &address); break;
    case 'L': wifi_event_handler(NULL, IP_EVENT, IP_EVENT_STA_LOST_IP, NULL); break;
    case 'D': wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, NULL); break;
    case 'A':
        s_config_mode_requested = true;
        bits |= WIFI_CONFIG_BIT;
        break;
    default: assert(false);
    }
}

typedef struct { unsigned ms; const char *events; } step_t;
static const step_t *script;
static unsigned xEventGroupWaitBits(unsigned group, unsigned mask, int clear, int all, unsigned ms)
{
    assert(group && !all);
    if (!(bits & mask)) {
        if (!script->ms) {
            assert(ms == 30000);
            longjmp(done, 1);
        }
        if (script->ms != ms)
            fprintf(stderr, "Expected wait of %u ms, observed %u ms\n", script->ms, ms);
        assert(script->ms == ms);
        // Simulate events arriving just after the wait timed out: the task
        // receives a stale result but should still check the live flags.
        unsigned previous = bits;
        for (const char *p = script->events; *p; ++p)
            event(*p);
        ++script;
        return previous;
    }
    return clear ? xEventGroupClearBits(group, mask) : bits;
}

static void simulate(const char *initial, const step_t *steps, unsigned failures,
                     unsigned attempts, unsigned forced, unsigned outages)
{
    bits = connects = disconnects = 0;
    s_config_mode_requested = s_ap_mode = false;
    s_disconnects = 0;
    fail_connects = failures;
    script = steps;
    event('G');
    for (const char *p = initial; *p; ++p)
        event(*p);
    assert(!wifi_manager_is_connected() && !wifi_manager_get_ip().addr);
    if (!setjmp(done))
        wifi_status_log_task(NULL);
    assert(!script->ms && connects == attempts && disconnects == forced);
    assert(wifi_manager_disconnect_count() == outages);
    assert(s_config_mode_requested || (wifi_manager_is_connected() && wifi_manager_get_ip().addr == 123));
}

int main(void)
{
    s_wifi_event_group = 1;
    for (unsigned i = 0; i < 6; ++i)
        event('D');
    assert(connects == 5 && bits == WIFI_FAIL_BIT); // initial fallback remains bounded

    simulate("D", (step_t[]){{1000,""}, {15000,""}, {2000,""}, {15000,"G"}, {0}}, 0, 2, 1, 1);
    simulate("LL", (step_t[]){{15000,"G"}, {0}}, 0, 0, 0, 1);
    simulate("L", (step_t[]){{15000,""}, {1000,""}, {15000,"G"}, {0}}, 0, 1, 1, 1);
    simulate("L", (step_t[]){{15000,"D"}, {1000,"G"}, {0}}, 0, 0, 0, 1);
    simulate("DL", (step_t[]){{1000,""}, {15000,"GD"}, {1000,"G"}, {0}}, 0, 1, 0, 2);
    simulate("D", (step_t[]){{1000,""}, {2000,""}, {4000,""}, {8000,""}, {8000,""},
                               {15000,"G"}, {0}}, 4, 5, 0, 1);
    simulate("D", (step_t[]){{1000,"AGD"}, {0}}, 0, 0, 0, 1);
    simulate("D", (step_t[]){{1000,""}, {15000,"A"}, {0}}, 0, 1, 0, 1);
    s_config_mode_requested = false;
    s_ap_mode = true;
    s_current_ip = 42;
    bits = 0;
    event('D'); event('G'); event('L');
    assert(bits == 0 && wifi_manager_get_ip().addr == 42);
}
