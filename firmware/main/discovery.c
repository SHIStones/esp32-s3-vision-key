/**
 * @file  discovery.c
 * @brief UDP 8099 广播应答：上位机问 "VISION?"，板子回一条设备信息 JSON
 */
#include "discovery.h"
#include "stream_server.h"
#include "config_store.h"

#include <string.h>
#include <stdio.h>
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "discovery";

#define DISC_PORT   8099
#define DISC_MAGIC  "VISION"     /* 前 6 字节匹配即认为是发现请求 */
#define FW_VERSION  "0.8.0"

static void discovery_task(void *arg)
{
    (void)arg;
    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGW(TAG, "创建 socket 失败，上位机将无法自动搜索到本机");
        vTaskDelete(NULL);
        return;
    }
    int yes = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(DISC_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGW(TAG, "绑定 %d 失败，上位机将无法自动搜索到本机", DISC_PORT);
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "设备发现就绪: UDP %d，上位机可自动搜索到本机", DISC_PORT);

    static uint8_t buf[128];
    static char resp[384];

    while (true) {
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        const int n = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &flen);
        if (n < 6 || memcmp(buf, DISC_MAGIC, 6) != 0) {
            continue;
        }

        app_config_t cfg;
        config_store_get(&cfg);
        const char *ip = stream_server_get_ip();
        const char *host = stream_server_get_host();
        if (ip[0] == '\0' || strcmp(ip, "0.0.0.0") == 0) {
            continue;   /* 还没拿到地址，回了也没用 */
        }

        const int len = snprintf(resp, sizeof(resp),
            "{\"evt\":\"discover\",\"dev\":\"esp32-s3-vision\",\"fw\":\"%s\","
            "\"ip\":\"%s\",\"host\":\"%s\",\"mode\":\"%s\",\"dhcp\":%s,"
            "\"ssid\":\"%s\",\"rssi\":%d,\"port\":80}",
            FW_VERSION, ip, host,
            stream_server_is_ap_mode() ? "AP" : "STA",
            cfg.net_dhcp ? "true" : "false",
            stream_server_get_target_ssid(), stream_server_get_rssi());

        sendto(sock, resp, (size_t)len, 0, (struct sockaddr *)&from, flen);
        ESP_LOGI(TAG, "回应发现请求 -> %s（%s）", inet_ntoa(from.sin_addr), ip);
    }
}

void discovery_start(void)
{
    if (xTaskCreate(discovery_task, "discovery", 4096, NULL, 3, NULL) != pdPASS) {
        ESP_LOGW(TAG, "发现任务创建失败");
    }
}
