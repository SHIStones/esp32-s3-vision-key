/**
 * @file  llmnr.c
 * @brief 极简 LLMNR 应答器（UDP 5355，组播 224.0.0.252）
 *
 * 为什么需要它：板子已经开了 mDNS（http://esp32cam.local/），Chrome/Edge 能直接打开，
 * 但 Windows 的系统解析器默认不走 mDNS——在 ping、cmd 的 curl、其他程序里
 * "esp32cam.local" 一律"DNS 名称不存在"。Windows Vista 以后自带 LLMNR：
 * 单段主机名（不带点，例如 esp32cam）查 DNS 失败时会向 224.0.0.252:5355 组播询问。
 * 这里只要回一个 A 记录，系统层面就认这个名字了。
 *
 * 只做最小实现：回答 A 查询，不缓存、不转发、不做冲突检测。
 */
#include "llmnr.h"
#include "stream_server.h"

#include <string.h>
#include <strings.h>
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "llmnr";

#define LLMNR_PORT      5355
#define LLMNR_GROUP     "224.0.0.252"
#define LLMNR_PKT_MAX   512
#define LLMNR_TTL_S     30

/**
 * 解析查询名（从 DNS 头之后开始，逐段 label 拼接，段间用 '.'）。
 * @return 0 成功；-1 报文不合法（压缩指针、越界等）
 */
static int parse_qname(const uint8_t *pkt, int len, char *out, size_t out_sz, int *q_end)
{
    int off = 12;
    size_t o = 0;
    while (off < len) {
        const uint8_t l = pkt[off++];
        if (l == 0) {
            break;
        }
        if (l & 0xC0) {          /* 查询名前不该出现压缩指针 */
            return -1;
        }
        if ((size_t)l + 1 > out_sz - o) {
            return -1;
        }
        for (int i = 0; i < l; ++i) {
            if (off >= len) {
                return -1;
            }
            out[o++] = (char)pkt[off++];
        }
        out[o++] = '.';
    }
    if (o > 0) {
        o--;                     /* 去掉末尾的点 */
    }
    out[o] = '\0';
    if (off + 4 > len) {
        return -1;
    }
    *q_end = off + 4;            /* 跳过 QTYPE + QCLASS */
    return 0;
}

static void llmnr_task(void *arg)
{
    (void)arg;
    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGW(TAG, "创建 socket 失败，域名（无 .local 后缀）解析不可用");
        vTaskDelete(NULL);
        return;
    }
    int yes = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(LLMNR_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGW(TAG, "绑定 5355 失败，域名解析不可用");
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    struct ip_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.imr_multiaddr.s_addr = inet_addr(LLMNR_GROUP);
    const char *own_ip = stream_server_get_ip();
    mreq.imr_interface.s_addr = (own_ip[0] != '\0') ? inet_addr(own_ip) : htonl(INADDR_ANY);
    const int mr = setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
    if (mr != 0) {
        ESP_LOGW(TAG, "加入组播 %s 失败（网卡 %s），仅支持单播查询", LLMNR_GROUP, own_ip);
    }

    ESP_LOGI(TAG, "LLMNR 就绪: 局域网内可直接用主机名访问（如 http://%s/）",
             stream_server_get_host());

    static uint8_t buf[LLMNR_PKT_MAX];
    static uint8_t resp[LLMNR_PKT_MAX];

    while (true) {
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        const int n = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &flen);
        if (n < 12) {
            continue;
        }
        ESP_LOGD(TAG, "收到 %d 字节（来自 %s）", n, inet_ntoa(from.sin_addr));
        if (buf[2] & 0x80) {      /* QR=1：这是应答，不理会 */
            continue;
        }
        if (((buf[4] << 8) | buf[5]) == 0) {
            continue;
        }
        char name[64];
        int q_end = 0;
        if (parse_qname(buf, n, name, sizeof(name), &q_end) != 0) {
            continue;
        }
        const char *host = stream_server_get_host();
        if (host[0] == '\0' || strcasecmp(name, host) != 0) {
            continue;
        }
        /* 只回答 A(1) / ANY(255) */
        const uint16_t qtype = (uint16_t)((buf[q_end - 4] << 8) | buf[q_end - 3]);
        if (qtype != 1 && qtype != 255) {
            continue;
        }
        const char *ip = stream_server_get_ip();
        if (ip[0] == '\0' || strcmp(ip, "0.0.0.0") == 0) {
            continue;
        }

        memcpy(resp, buf, 12);
        resp[2] = 0x80;           /* QR=1 */
        resp[3] = 0x00;
        resp[4] = 0x00; resp[5] = 0x01;   /* QDCOUNT=1 */
        resp[6] = 0x00; resp[7] = 0x01;   /* ANCOUNT=1 */
        resp[8] = 0; resp[9] = 0; resp[10] = 0; resp[11] = 0;

        int r = 12;
        memcpy(resp + r, buf + 12, (size_t)(q_end - 12));
        r = q_end;

        resp[r++] = 0xC0; resp[r++] = 0x0C;   /* 名字指针指回查询名 */
        resp[r++] = 0x00; resp[r++] = 0x01;   /* TYPE=A */
        resp[r++] = 0x00; resp[r++] = 0x01;   /* CLASS=IN */
        resp[r++] = 0x00; resp[r++] = 0x00;
        resp[r++] = 0x00; resp[r++] = (uint8_t)LLMNR_TTL_S;
        resp[r++] = 0x00; resp[r++] = 0x04;   /* RDLENGTH=4 */
        const uint32_t ipaddr = inet_addr(ip);
        memcpy(resp + r, &ipaddr, 4);
        r += 4;

        const int snt = sendto(sock, resp, (size_t)r, 0, (struct sockaddr *)&from, flen);
        ESP_LOGD(TAG, "回应 %s -> %s（%d 字节，发送%s）", name, ip, r, (snt == r) ? "成功" : "失败");
    }
}

void llmnr_start(void)
{
    /* 栈只要放得下两个 512 字节报文 + 解析，4KB 足够 */
    if (xTaskCreate(llmnr_task, "llmnr", 4096, NULL, 3, NULL) != pdPASS) {
        ESP_LOGW(TAG, "LLMNR 任务创建失败");
    }
}