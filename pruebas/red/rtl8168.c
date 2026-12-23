/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Prueba en Linux del controlador RTL8111/8168 (kernel/src/rtl8168.c).
 * QEMU no emula esta tarjeta, así que aquí una "tarjeta falsa" hace lo que
 * haría la de verdad con los anillos de descriptores: deja tramas, toma las
 * que hay que mandar... y también se porta mal (largos imposibles, tramas
 * partidas, errores, basura al azar) para ver que el controlador no copia
 * de más ni se traba. Se compila con AddressSanitizer: cualquier lectura o
 * escritura fuera de lugar detiene la prueba.
 *
 *   make prueba-red */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rtl8168-copia.c"   /* Copia de kernel/src/rtl8168.c (ver make prueba-red). */

/* ---- El "resto del kernel", de mentira ---- */

static uint8_t regs[4096];
static struct pci_device dev = { .vendor = 0x10ec, .device = 0x8168, .bar = { 0x1000, 0, 0x2000 }, .bar_is_io = { 1, 0, 0 } };
static struct netif nif;
static uint8_t reg_mac[6];
static int registered;

struct netif *net_register(const struct netif_ops *ops, void *driver, const char *model, const uint8_t mac[6]) {
    nif.ops = ops;
    nif.driver = driver;
    memcpy(reg_mac, mac, 6);
    registered++;
    printf("registrada: %s\n", model);
    return &nif;
}
/* La tarjeta termina de reiniciarse mientras el controlador espera. */
void timer_sleep_ms(int ms) { (void)ms; regs[R_CMD] &= (uint8_t)~CMD_RESET; }
void netdrv_random_mac(uint8_t mac[6]) { memset(mac, 0x02, 6); }
int pci_device_count(void) { return 1; }
struct pci_device *pci_get(int index) { (void)index; return &dev; }
void pci_enable_bus_master(struct pci_device *d) { (void)d; }
uint64_t pmm_alloc_contiguous(uint64_t count, uint64_t limit) {
    (void)limit;
    return (uint64_t)(uintptr_t)aligned_alloc(PAGE_SIZE, count * PAGE_SIZE);
}
void *vmm_map_physical(uint64_t phys, uint64_t size, enum vmm_cache cache) {
    (void)size; (void)cache;
    if (phys != 0x2000) { printf("FALLO: uso el BAR equivocado\n"); exit(1); }
    return regs;
}

/* ---- La tarjeta falsa ---- */

static struct rtl8168 *R;
static unsigned dev_rx, dev_tx;
static int fails;

#define CHECK(c, ...) do { if (!(c)) { printf("FALLO (linea %d): ", __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static struct desc *ring_rx(void) { return (struct desc *)(uintptr_t)((uint64_t)r32(R, R_RXDESC_HI) << 32 | r32(R, R_RXDESC_LO)); }
static struct desc *ring_tx(void) { return (struct desc *)(uintptr_t)((uint64_t)r32(R, R_TXDESC_HI) << 32 | r32(R, R_TXDESC_LO)); }

/* La tarjeta recibe una trama (len sin CRC) y la deja en el anillo.
 * opts1_override != 0: escribe ese estado tal cual (tarjeta "mala"). */
static int dev_receive(const uint8_t *frame, size_t len, uint32_t opts1_override) {
    struct desc *d = &ring_rx()[dev_rx];
    if (!(d->opts1 & D_OWN)) return 0;   /* Anillo lleno. */
    uint32_t room = d->opts1 & D_LEN;
    uint8_t *b = (uint8_t *)(uintptr_t)d->addr;
    memcpy(b, frame, len < room ? len : room);
    bool eor = d->opts1 & D_EOR;
    d->opts1 = opts1_override ? (opts1_override & ~D_OWN) : (D_FS | D_LS | (eor ? D_EOR : 0) | (uint32_t)(len + 4));
    dev_rx = eor ? 0 : dev_rx + 1;
    return 1;
}

/* La tarjeta manda lo que haya; guarda la última trama. */
static uint8_t last_tx[BUF];
static size_t last_tx_len;
static int dev_transmit(void) {
    int n = 0;
    struct desc *t = ring_tx();
    while (t[dev_tx].opts1 & D_OWN) {
        uint32_t o = t[dev_tx].opts1;
        CHECK((o & (D_FS | D_LS)) == (D_FS | D_LS), "trama de envio partida");
        last_tx_len = o & D_LEN;
        CHECK(last_tx_len >= ETH_MIN && last_tx_len <= BUF, "largo de envio %zu", last_tx_len);
        memcpy(last_tx, (void *)(uintptr_t)t[dev_tx].addr, last_tx_len);
        bool eor = o & D_EOR;
        t[dev_tx].opts1 = o & ~D_OWN;
        dev_tx = eor ? 0 : dev_tx + 1;
        n++;
    }
    return n;
}

static void make_frame(uint8_t *f, size_t len, unsigned seed) {
    for (size_t i = 0; i < len; i++) f[i] = (uint8_t)(seed * 31 + i * 7);
}

int main(void) {
    regs[R_MAC0] = 0x52; regs[R_MAC0 + 1] = 0x54; regs[R_MAC0 + 5] = 0x99;
    regs[R_PHYSTATUS] = PHY_LINK;
    CHECK(rtl8168_init() == 1, "no se registro la tarjeta");
    if (registered != 1) return 1;
    R = nif.driver;
    CHECK(reg_mac[0] == 0x52 && reg_mac[5] == 0x99, "MAC equivocada");
    CHECK(rtl_link_up(&nif), "sin enlace");
    CHECK(r32(R, R_RXCFG) == RXCFG_VALUE && (r8(R, R_CMD) & (CMD_RX | CMD_TX)) == (CMD_RX | CMD_TX), "no se encendio");

    /* El búfer del poll mide exactamente NET_FRAME_MAX: ASan avisa si se pasa. */
    uint8_t *out = malloc(NET_FRAME_MAX);
    uint8_t f[BUF];

    /* 1. 300 tramas en orden, dando varias vueltas al anillo. */
    for (unsigned k = 0; k < 300; k++) {
        size_t len = 14 + (k * 97) % (NET_FRAME_MAX - 4 - 14 + 1);
        make_frame(f, len, k);
        CHECK(dev_receive(f, len, 0), "anillo lleno en la trama %u", k);
        size_t n = rtl_poll(&nif, out);
        CHECK(n == len && memcmp(out, f, len) == 0, "trama %u: %zu en vez de %zu", k, n, len);
    }
    CHECK(rtl_poll(&nif, out) == 0, "aparecio una trama de mas");
    printf("1. 300 tramas recibidas en orden\n");

    /* 2. Anillo lleno sin que nadie lea: llegan todas, en orden, y la 65 espera. */
    for (unsigned k = 0; k < RING; k++) {
        make_frame(f, 100, 1000 + k);
        CHECK(dev_receive(f, 100, 0), "anillo lleno antes de tiempo (%u)", k);
    }
    make_frame(f, 100, 9999);
    CHECK(!dev_receive(f, 100, 0), "la tarjeta escribio sobre un descriptor que no era suyo");
    for (unsigned k = 0; k < RING; k++) {
        make_frame(f, 100, 1000 + k);
        CHECK(rtl_poll(&nif, out) == 100 && memcmp(out, f, 100) == 0, "trama %u del anillo lleno", k);
    }
    printf("2. anillo lleno: correcto\n");

    /* 3. Una tarjeta "mala": todas estas se descartan sin copiar de más. */
    static const uint32_t malos[] = {
        D_FS | D_LS | 0,                      /* sin largo */
        D_FS | D_LS | 17,                     /* muy corta */
        D_FS | D_LS | (NET_FRAME_MAX + 5),    /* más que una trama Ethernet */
        D_FS | D_LS | D_LEN,                  /* el máximo del campo: más que el búfer */
        D_FS | 200,                           /* falta el último trozo */
        D_LS | 200,                           /* falta el primero */
        D_FS | D_LS | RX_RES | 200,           /* con error */
    };
    uint64_t dropped = nif.rx_dropped;
    for (unsigned k = 0; k < sizeof(malos) / sizeof(malos[0]); k++) {
        make_frame(f, 200, k);
        dev_receive(f, 200, malos[k]);
        CHECK(rtl_poll(&nif, out) == 0, "se acepto el descriptor malo %u", k);
    }
    CHECK(nif.rx_dropped - dropped == sizeof(malos) / sizeof(malos[0]), "no se contaron los descartes");
    /* Una buena después de las malas: el anillo sigue sano. */
    make_frame(f, 64, 77);
    dev_receive(f, 64, 0);
    CHECK(rtl_poll(&nif, out) == 64 && memcmp(out, f, 64) == 0, "el anillo quedo roto tras los malos");
    printf("3. descriptores malos descartados\n");

    /* 4. Basura al azar en los descriptores (la tarjeta los devuelve con
     * cualquier cosa): nunca más de NET_FRAME_MAX, y nunca se traba. */
    srand(1234);
    for (unsigned k = 0; k < 200000; k++) {
        uint32_t o = ((uint32_t)rand() << 16) ^ (uint32_t)rand();
        if ((o & D_OWN) == 0 && (k & 3)) o |= D_FS | D_LS;
        dev_receive(f, 60, o | (k & 1 ? 0 : 1));
        size_t n = rtl_poll(&nif, out);
        CHECK(n <= NET_FRAME_MAX, "largo imposible %zu", n);
        if (fails > 10) break;
    }
    /* Que el anillo siga funcionando: vaciarlo y mandar una buena. */
    while (rtl_poll(&nif, out) != 0) {}
    for (unsigned k = 0; k < RING; k++) {
        if (ring_rx()[k].opts1 & D_OWN) continue;
        CHECK(0, "el descriptor %u quedo sin devolver a la tarjeta", k);
    }
    make_frame(f, 300, 5);
    dev_receive(f, 300, 0);
    CHECK(rtl_poll(&nif, out) == 300 && memcmp(out, f, 300) == 0, "el anillo quedo roto tras la basura");
    printf("4. 200000 descriptores al azar: sin problemas\n");

    /* 5. Mandar: en orden, con relleno de ceros, y "lleno" cuando corresponde. */
    make_frame(f, 1500, 1);
    CHECK(rtl_send(&nif, f, 1500), "no se mando");
    CHECK(dev_transmit() == 1 && last_tx_len == 1500 && memcmp(last_tx, f, 1500) == 0, "trama de 1500 mal");
    for (unsigned k = 0; k < RING - 1; k++) CHECK(rtl_send(&nif, f, 100), "envio %u", k);
    make_frame(f, 1500, 2);
    for (unsigned k = 0; k < RING - 1; k++) rtl_send(&nif, f, 1500);   /* llena el anillo, pasando por el búfer 0 */
    dev_transmit();
    for (unsigned k = 0; k < RING; k++) CHECK(rtl_send(&nif, f, 1500), "envio de relleno %u", k);
    CHECK(!rtl_send(&nif, f, 100), "se mando con el anillo lleno");
    dev_transmit();
    uint8_t small[20];
    make_frame(small, 20, 3);
    CHECK(rtl_send(&nif, small, 20), "trama corta");
    CHECK(dev_transmit() == 1 && last_tx_len == ETH_MIN, "la trama corta no se relleno");
    bool zeros = memcmp(last_tx, small, 20) == 0;
    for (size_t i = 20; i < ETH_MIN; i++) zeros = zeros && last_tx[i] == 0;
    CHECK(zeros, "el relleno no son ceros (salen restos de otra trama)");
    CHECK(!rtl_send(&nif, f, NET_FRAME_MAX), "se acepto una trama demasiado larga");
    CHECK(!rtl_send(&nif, f, 5), "se acepto una trama sin cabecera");
    printf("5. envios correctos\n");

    free(out);
    if (fails) {
        printf("FALLARON %d comprobaciones\n", fails);
        return 1;
    }
    printf("Todas las pruebas del controlador RTL8168 salieron bien.\n");
    return 0;
}
