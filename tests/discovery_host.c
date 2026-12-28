// Drive the firmware discovery loop with simulated datagrams, no network I/O.
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

typedef int esp_err_t, BaseType_t, TaskHandle_t;
typedef struct { uint32_t addr; } esp_ip4_addr_t;
#define ESP_OK 0
#define ESP_ERR_NO_MEM 1
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) do { (void)(tag); ++warnings; } while (0)
#define ESP_LOGE ESP_LOGI
#define IPSTR "%u"
#define IP2STR(ip) ((ip)->addr)
#define pdMS_TO_TICKS(ms) (ms)
#define pdPASS 1
#define xTaskCreate(...) pdPASS
#define socket(...) (++opens)
#define setsockopt(...) 0
#define bind(...) 0
#define close(fd) assert((fd) == 1)
#define recvfrom(fd, buf, len, flags, addr, size) receive(buf, addr)
#define sendto(fd, data, len, flags, addr, size) transmit(data, len, addr)

#include "config/device_config.h"
static const device_config_t cfg = {.mode = "microros"};
const device_config_t *device_config_get(void) { return &cfg; }
bool device_mode(const char *mode) { return !strcmp(mode, cfg.mode); }
const char *wifi_manager_get_device_name(void) { return "camera"; }
static unsigned opens, step, ticks, sends, errors_left, warnings;
static int injected_error;
static uint8_t expected_sequence;
static int64_t now;
static jmp_buf done;
static uint8_t heartbeat[21];
unsigned wifi_manager_disconnect_count(void) { return step >= 7; }
esp_ip4_addr_t wifi_manager_get_ip(void) { return (esp_ip4_addr_t){.addr = step == 7 ? 0 : 123}; }
static int64_t esp_timer_get_time(void) { return now; }
static void vTaskDelay(int ms) {
    assert(ms == 1 || ms == 1000);
    if (ms == 1) ++ticks;
}

static int receive(uint8_t *buf, struct sockaddr *addr)
{
    static const unsigned times_ms[] = {0, 100, 200, 1200, 5200, 5300, 5400, 5600, 5700, 6700};
    if (step == sizeof(times_ms) / sizeof(times_ms[0])) longjmp(done, 1);
    now = times_ms[step++] * 1000LL;
    if (step == 2 || step == 3 || step == 6) {
        ((struct sockaddr_in *)addr)->sin_addr.s_addr = htonl(42);
        memcpy(buf, heartbeat, sizeof(heartbeat));
        if (step == 2) buf[20] ^= 1; // Corrupted checksum cannot select a peer.
        return sizeof(heartbeat);
    }
    errno = step == 9 ? ENETDOWN : EAGAIN;
    return -1;
}
static int transmit(const uint8_t *data, int len, const struct sockaddr *addr)
{
    const struct sockaddr_in *to = (const struct sockaddr_in *)addr;
    assert(ntohs(to->sin_port) == 33333 && len > 12);
    assert(data[4] == expected_sequence);
    ++sends;
    // Inject buffer exhaustion in STATUSTEXT after a valid heartbeat,
    // matching the device log. Simulate link loss on the heartbeat itself.
    if (errors_left && (data[7] == 253 || injected_error == ENETDOWN)) {
        --errors_left;
        errno = injected_error;
        return -1;
    }
    ++expected_sequence;
    if (!injected_error && !data[7]) printf("%lld %u\n", (long long)now / 1000, ntohl(to->sin_addr.s_addr));
    return len;
}

#include "network/udp_discovery.c"

static void verify_tx_pressure(void)
{
    struct sockaddr_in target = {.sin_port = htons(33333)};
    esp_ip4_addr_t ip = {.addr = 123};
    discovery_tx_t tx = {0};
    injected_error = ENOMEM;
    errors_left = 1;
    announce(1, &target, &ip, &tx);
    assert(tx.retries == 1 && !tx.skipped && tx.sequence == 7 && sends == 8 && ticks == 7);
    injected_error = ENOBUFS;
    errors_left = 2;
    announce(1, &target, &ip, &tx);
    assert(tx.retries == 2 && tx.skipped == 1 && tx.sequence == 8 && sends == 11 && ticks == 9);
    injected_error = ENETDOWN;
    errors_left = 1;
    announce(1, &target, &ip, &tx);
    assert(tx.retries == 2 && tx.skipped == 2 && tx.sequence == 8 && sends == 12 && ticks == 9);
    announce(1, &target, &ip, &tx);
    assert(tx.sequence == 15 && sends == 19 && ticks == 15);
    assert(warnings == 1);
    now = 10000000;
    errors_left = 1;
    announce(1, &target, &ip, &tx);
    assert(warnings == 2 && tx.skipped == 3 && tx.sequence == 15);
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "pressure")) {
        verify_tx_pressure();
        return 0;
    }
    assert(fread(heartbeat, 1, sizeof(heartbeat), stdin) == sizeof(heartbeat));
    for (int n = 0; n < (int)sizeof(heartbeat); n++) assert(!is_gcs_heartbeat(heartbeat, n));
    assert(is_gcs_heartbeat(heartbeat, sizeof(heartbeat)));
    if (!setjmp(done)) discovery_task(NULL);
    assert(opens == 2);
}
