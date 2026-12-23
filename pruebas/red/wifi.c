/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Banco de pruebas del wifi (kernel/src/wifi.c) en Linux: una "tarjeta
 * falsa" que escribe lo que el wifi manda y recibe órdenes por la entrada.
 * pruebas/red/ap.py hace de punto de acceso (con hashlib y cryptography, no
 * con el código de MONE) y lo pone a prueba. Se compila con AddressSanitizer.
 *
 * Órdenes (una por línea; cada respuesta termina con una línea "."):
 *   rx <trama hex> <canal> <rssi>    llega una trama 802.11
 *   scandone                         la tarjeta terminó de buscar
 *   connect <ssid hex> <clave hex|-> conectar
 *   disconnect
 *   tick <pulsos>                    pasa el tiempo; se entregan tramas Ethernet
 *   send <trama Ethernet hex>        la pila de red manda algo
 *   state                            "state <estado> <resultado>"
 * Salidas: "tx <hex>", "scan", "chan <n>", "joined <aid>", "eth <hex>". */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include "wifi-copia.c"

static uint64_t ticks = 1000;
uint64_t timer_ticks(void) { return ticks; }
void timer_sleep_ms(int ms) { (void)ms; }
void random_bytes(void *p, size_t n) {
    if (getrandom(p, n, 0) != (ssize_t)n) abort();
}

static struct netif the_nif;
struct netif *net_register(const struct netif_ops *ops, void *driver, const char *model, const uint8_t mac[6]) {
    (void)model; (void)mac;
    the_nif.ops = ops;
    the_nif.driver = driver;
    strcpy(the_nif.name, "red0");
    return &the_nif;
}

static void hex(const char *tag, const uint8_t *p, size_t n) {
    printf("%s ", tag);
    for (size_t i = 0; i < n; i++) printf("%02x", p[i]);
    printf("\n");
}

static bool d_tx(void *drv, const uint8_t *f, size_t len) { (void)drv; hex("tx", f, len); return true; }
static bool d_scan(void *drv) { (void)drv; printf("scan\n"); return true; }
static bool d_chan(void *drv, int c) { (void)drv; printf("chan %d\n", c); return true; }
static void d_poll(void *drv) { (void)drv; }
static void d_joined(void *drv, const uint8_t b[6], int c, uint16_t aid) { (void)drv; (void)b; (void)c; printf("joined %u\n", aid); }
static const struct wifi_ops ops = { d_tx, d_scan, d_chan, d_poll, d_joined };

static size_t unhex(const char *h, uint8_t *out, size_t max) {
    size_t n = 0;
    while (h[0] && h[1] && h[0] != '\n' && h[0] != ' ' && n < max) {
        if (sscanf(h, "%2hhx", &out[n]) != 1) break;
        n++;
        h += 2;
    }
    return n;
}

int main(void) {
    static const uint8_t mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x02 };
    struct wifi *w = wifi_register(&ops, NULL, "Wifi de prueba", mac);
    if (w == NULL) return 1;
    static char line[20000];
    static uint8_t buf[8192];
    while (fgets(line, sizeof(line), stdin)) {
        char cmd[16] = { 0 }, a[10000] = { 0 }, b[200] = { 0 };
        int c = 0, r = 0;
        sscanf(line, "%15s %9999s %199s %d %d", cmd, a, b, &c, &r);
        if (!strcmp(cmd, "rx")) {
            size_t n = unhex(a, buf, sizeof(buf));
            /* La trama va en su propio búfer del tamaño justo: ASan avisa si se lee de más. */
            uint8_t *f = malloc(n ? n : 1);
            memcpy(f, buf, n);
            wifi_rx(w, f, n, atoi(b), c);
            free(f);
        } else if (!strcmp(cmd, "scandone")) {
            wifi_scan_done(w);
        } else if (!strcmp(cmd, "connect")) {
            uint8_t ssid[64];
            size_t sl = unhex(a, ssid, sizeof(ssid));
            char pass[100] = { 0 };
            if (strcmp(b, "-") != 0) unhex(b, (uint8_t *)pass, 99);
            printf("connect %d\n", wifi_connect(w, ssid, sl, pass));
        } else if (!strcmp(cmd, "disconnect")) {
            wifi_disconnect(w);
        } else if (!strcmp(cmd, "tick")) {
            ticks += (uint64_t)atoi(a);
            size_t n;
            while ((n = the_nif.ops->poll(&the_nif, buf)) != 0) hex("eth", buf, n);
        } else if (!strcmp(cmd, "send")) {
            size_t n = unhex(a, buf, sizeof(buf));
            the_nif.ops->send(&the_nif, buf, n);
        } else if (!strcmp(cmd, "state")) {
            enum wifi_result res;
            enum wifi_state s = wifi_state(w, &res);
            printf("state %d %d\n", s, res);
        }
        printf(".\n");
        fflush(stdout);
    }
    return 0;
}
