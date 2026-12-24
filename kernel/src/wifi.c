/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Wifi sin depender de la tarjeta (ver wifi.h).
 *
 * Seguridad:
 *  - Solo WPA2-Personal con CCMP (AES), o redes abiertas. WEP, WPA1/TKIP,
 *    redes que exigen tramas de control protegidas (PMF) y WPA3 se
 *    rechazan con un mensaje claro en vez de conectarse a medias.
 *  - El saludo de 4 pasos revisa el MIC de cada mensaje, que el contador
 *    de repetición siempre suba, que el ANonce sea el del mensaje 1 y que
 *    el RSN del mensaje 3 sea igual al que la red anunció (así nadie puede
 *    bajarnos a un cifrado más débil).
 *  - Contra KRACK: una clave que ya está puesta no se vuelve a poner (ni se
 *    reinicia su contador), aunque llegue otra vez el mensaje 3.
 *  - Con las claves puestas, una trama sin cifrar se tira; cada trama
 *    cifrada debe traer un número (PN) mayor que la anterior.
 *  - Todo lo que llega del aire se mide antes de leerlo. */
#include "wifi.h"
#include "aead.h"
#include "console.h"
#include "crypto.h"
#include "heap.h"
#include "net.h"
#include "random.h"
#include "spinlock.h"
#include "timer.h"
#include "wpa.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#define MAX_WIFI 4
#define RXQ 16
#define FRAME_MAX 2400

/* Tipos de trama (byte 0 del control de trama: subtipo << 4 | tipo << 2). */
#define FT_ASSOC_REQ  0x00
#define FT_ASSOC_RESP 0x10
#define FT_PROBE_RESP 0x50
#define FT_BEACON     0x80
#define FT_DISASSOC   0xa0
#define FT_AUTH       0xb0
#define FT_DEAUTH     0xc0
#define FT_DATA       0x08
#define FT_QOS_DATA   0x88

#define FC_TODS      0x01
#define FC_FROMDS    0x02
#define FC_MOREFRAG  0x04
#define FC_PROTECTED 0x40

/* Mensajes EAPOL-Key (información de la clave). */
#define KI_VER2      0x0002
#define KI_PAIRWISE  0x0008
#define KI_INSTALL   0x0040
#define KI_ACK       0x0080
#define KI_MIC       0x0100
#define KI_SECURE    0x0200
#define KI_ENCDATA   0x1000

#define EAPOL_KEY_LEN 95   /* Sin los datos de la clave. */

/* Lo que MONE pide al unirse: RSN versión 1, grupo CCMP, par CCMP, PSK. */
static const uint8_t our_rsn[] = {
    0x30, 0x14, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
    0x01, 0x00, 0x00, 0x0f, 0xac, 0x02, 0x00, 0x00,
};
static const uint8_t llc_snap[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };

enum req { REQ_NONE, REQ_SCAN, REQ_CONNECT, REQ_DISCONNECT };

struct key {
    bool on;
    uint8_t key[16];
    uint32_t rk[44];
};

struct wifi {
    const struct wifi_ops *ops;
    void *drv;
    struct netif *nif;
    uint8_t mac[6];
    char model[48];

    struct spinlock lock;   /* Protege bss[], los pedidos y el estado. */
    struct wifi_bss bss[WIFI_MAX_BSS];
    int nbss;
    enum req req;
    uint8_t want_ssid[WIFI_SSID_MAX];
    size_t want_ssid_len;
    bool want_secure;
    uint8_t want_pmk[32];
    enum wifi_state state;
    enum wifi_result result;

    /* Lo siguiente solo lo toca el hilo de la red. */
    bool connect_after_scan;
    uint64_t deadline;
    int tries;
    struct wifi_bss cur;
    uint8_t pmk[32];
    bool secure;
    uint16_t seq;
    uint16_t aid;

    /* Saludo de 4 pasos. */
    bool have_anonce;
    uint8_t anonce[32], snonce[32];
    struct wpa_ptk tptk;     /* Calculada con el mensaje 1, aún sin confirmar. */
    struct wpa_ptk ptk;      /* La confirmada (mensaje 3 bueno). */
    bool ptk_ok;
    uint64_t replay;
    bool replay_valid;

    /* Cifrado de las tramas. */
    struct key tk;
    uint64_t tx_pn;
    uint64_t rx_pn[17];      /* Por TID (16 = tramas sin QoS). */
    struct key gtk[4];
    uint64_t gtk_rx_pn[4];

    /* Tramas Ethernet ya listas para la pila de red. */
    uint8_t rxq[RXQ][NET_FRAME_MAX];
    uint16_t rxq_len[RXQ];
    int rxq_head, rxq_count;

    uint8_t out[FRAME_MAX];  /* Para armar tramas que salen. */
    uint8_t tmp[FRAME_MAX];
};

static struct wifi *wifis[MAX_WIFI];
static int nwifi;

/* ---- Ayudas ---- */

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint64_t be64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = v << 8 | p[i];
    return v;
}
static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put_be64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (56 - 8 * i));
}

static void set_state(struct wifi *w, enum wifi_state s, enum wifi_result r) {
    uint64_t f = spin_lock(&w->lock);
    w->state = s;
    w->result = r;
    spin_unlock(&w->lock, f);
}

static void key_set(struct key *k, const uint8_t key[16]) {
    memcpy(k->key, key, 16);
    aes128_expand(k->rk, key);
    k->on = true;
}

static void key_wipe(struct key *k) { crypto_wipe(k, sizeof(*k)); }

static void forget_keys(struct wifi *w) {
    key_wipe(&w->tk);
    for (int i = 0; i < 4; i++) key_wipe(&w->gtk[i]);
    crypto_wipe(&w->ptk, sizeof(w->ptk));
    crypto_wipe(&w->tptk, sizeof(w->tptk));
    crypto_wipe(w->anonce, sizeof(w->anonce));
    crypto_wipe(w->snonce, sizeof(w->snonce));
    memset(w->rx_pn, 0, sizeof(w->rx_pn));
    memset(w->gtk_rx_pn, 0, sizeof(w->gtk_rx_pn));
    w->ptk_ok = false;
    w->have_anonce = false;
    w->replay_valid = false;
    w->replay = 0;
    w->tx_pn = 0;
    w->rxq_count = 0;
}

/* ---- Redes encontradas (balizas y respuestas) ---- */

/* RSN: ¿sirve para MONE? (grupo CCMP, par CCMP, PSK, sin PMF obligatorio). */
static enum wifi_security parse_rsn(const uint8_t *ie, size_t len) {
    if (len < 8 || le16(ie) != 1) return WIFI_UNSUPPORTED;
    static const uint8_t oui[3] = { 0x00, 0x0f, 0xac };
    if (memcmp(ie + 2, oui, 3) != 0 || ie[5] != 4) return WIFI_UNSUPPORTED;   /* Grupo: solo CCMP. */
    size_t p = 6;
    uint16_t n = le16(ie + p);
    p += 2;
    if (n == 0 || n > 8 || p + 4u * n > len) return WIFI_UNSUPPORTED;
    bool ccmp = false;
    for (uint16_t i = 0; i < n; i++, p += 4)
        if (memcmp(ie + p, oui, 3) == 0 && ie[p + 3] == 4) ccmp = true;
    if (!ccmp || p + 2 > len) return WIFI_UNSUPPORTED;
    n = le16(ie + p);
    p += 2;
    if (n == 0 || n > 8 || p + 4u * n > len) return WIFI_UNSUPPORTED;
    bool psk = false;
    for (uint16_t i = 0; i < n; i++, p += 4)
        if (memcmp(ie + p, oui, 3) == 0 && ie[p + 3] == 2) psk = true;
    if (!psk) return WIFI_UNSUPPORTED;   /* WPA3 (SAE) solo, o de empresa. */
    if (p + 2 <= len && (le16(ie + p) & 0x0040)) return WIFI_UNSUPPORTED;   /* Exige PMF. */
    return WIFI_WPA2;
}

static void got_bss(struct wifi *w, const uint8_t *f, size_t len, int channel, int rssi) {
    if (len < 24 + 12) return;
    const uint8_t *bssid = f + 16;
    uint16_t cap = le16(f + 24 + 10);
    if (!(cap & 0x0001)) return;   /* Solo redes con punto de acceso (no ad hoc). */
    struct wifi_bss b;
    memset(&b, 0, sizeof(b));
    memcpy(b.bssid, bssid, 6);
    b.channel = channel;
    b.rssi = rssi;
    b.security = (cap & 0x0010) ? WIFI_UNSUPPORTED : WIFI_OPEN;
    bool have_ssid = false;
    size_t p = 24 + 12;
    while (p + 2 <= len) {
        uint8_t id = f[p], l = f[p + 1];
        if (p + 2 + l > len) break;
        const uint8_t *d = f + p + 2;
        if (id == 0 && !have_ssid) {
            if (l > WIFI_SSID_MAX) return;
            memcpy(b.ssid, d, l);
            b.ssid_len = l;
            have_ssid = true;
        } else if (id == 3 && l == 1) {
            b.channel = d[0];
        } else if (id == 48 && (cap & 0x0010) && l + 2u <= sizeof(b.rsn_ie)) {
            memcpy(b.rsn_ie, f + p, l + 2u);
            b.rsn_ie_len = (uint8_t)(l + 2);
            b.security = parse_rsn(d, l);
        }
        p += 2u + l;
    }
    if (!have_ssid || b.ssid_len == 0) return;   /* Redes ocultas: todavía no. */
    bool zero = true;
    for (int i = 0; i < b.ssid_len; i++) if (b.ssid[i]) zero = false;
    if (zero) return;
    b.seen = timer_ticks();
    uint64_t fl = spin_lock(&w->lock);
    int slot = -1;
    for (int i = 0; i < w->nbss; i++)
        if (memcmp(w->bss[i].bssid, bssid, 6) == 0) slot = i;
    if (slot < 0 && w->nbss < WIFI_MAX_BSS) slot = w->nbss++;
    if (slot < 0) {   /* Lleno: reemplaza la más vieja. */
        slot = 0;
        for (int i = 1; i < w->nbss; i++) if (w->bss[i].seen < w->bss[slot].seen) slot = i;
    }
    w->bss[slot] = b;
    spin_unlock(&w->lock, fl);
}

/* ---- Tramas que salen ---- */

static size_t mgmt_header(struct wifi *w, uint8_t *f, uint8_t type, const uint8_t bssid[6]) {
    f[0] = type;
    f[1] = 0;
    put_le16(f + 2, 0);
    memcpy(f + 4, bssid, 6);
    memcpy(f + 10, w->mac, 6);
    memcpy(f + 16, bssid, 6);
    put_le16(f + 22, (uint16_t)(w->seq++ << 4));
    return 24;
}

static void send_auth(struct wifi *w) {
    uint8_t *f = w->out;
    size_t n = mgmt_header(w, f, FT_AUTH, w->cur.bssid);
    put_le16(f + n, 0);       /* Sistema abierto (WPA2 se hace después). */
    put_le16(f + n + 2, 1);   /* Paso 1. */
    put_le16(f + n + 4, 0);
    w->ops->tx(w->drv, f, n + 6);
}

static void send_assoc(struct wifi *w) {
    uint8_t *f = w->out;
    size_t n = mgmt_header(w, f, FT_ASSOC_REQ, w->cur.bssid);
    put_le16(f + n, (uint16_t)(0x0001 | (w->secure ? 0x0010 : 0)));   /* ESS (+ privacidad). */
    put_le16(f + n + 2, 10);   /* Intervalo de escucha. */
    n += 4;
    f[n++] = 0;
    f[n++] = w->cur.ssid_len;
    memcpy(f + n, w->cur.ssid, w->cur.ssid_len);
    n += w->cur.ssid_len;
    /* Velocidades: 1, 2, 5.5, 11, 6, 9, 12, 18 y 24, 36, 48, 54 Mbit/s. */
    static const uint8_t rates[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
    static const uint8_t ext[] = { 50, 4, 0x30, 0x48, 0x60, 0x6c };
    memcpy(f + n, rates, sizeof(rates));
    n += sizeof(rates);
    memcpy(f + n, ext, sizeof(ext));
    n += sizeof(ext);
    if (w->secure) {
        memcpy(f + n, our_rsn, sizeof(our_rsn));
        n += sizeof(our_rsn);
    }
    w->ops->tx(w->drv, f, n);
}

static void send_deauth(struct wifi *w, uint16_t reason) {
    uint8_t *f = w->out;
    size_t n = mgmt_header(w, f, FT_DEAUTH, w->cur.bssid);
    put_le16(f + n, reason);
    w->ops->tx(w->drv, f, n + 2);
}

/* Manda una trama de datos al punto de acceso (cifrada si hay clave). */
static bool send_data(struct wifi *w, const uint8_t dst[6], uint16_t ethertype, const uint8_t *payload, size_t len) {
    if (len > 2304 - 8 - 8 - 8) return false;
    uint8_t *f = w->out;
    f[0] = FT_DATA;
    f[1] = FC_TODS;
    put_le16(f + 2, 0);
    memcpy(f + 4, w->cur.bssid, 6);
    memcpy(f + 10, w->mac, 6);
    memcpy(f + 16, dst, 6);
    put_le16(f + 22, (uint16_t)(w->seq++ << 4));
    size_t n = 24;
    uint8_t *body = w->tmp;
    memcpy(body, llc_snap, 6);
    put_be16(body + 6, ethertype);
    memcpy(body + 8, payload, len);
    size_t blen = len + 8;
    if (!w->tk.on) {
        memcpy(f + n, body, blen);
        return w->ops->tx(w->drv, f, n + blen);
    }
    uint64_t pn = ++w->tx_pn;
    f[1] |= FC_PROTECTED;
    uint8_t *h = f + n;
    h[0] = (uint8_t)pn;
    h[1] = (uint8_t)(pn >> 8);
    h[2] = 0;
    h[3] = 0x20;   /* ExtIV, clave 0. */
    for (int i = 0; i < 4; i++) h[4 + i] = (uint8_t)(pn >> (16 + 8 * i));
    n += 8;
    /* AAD: control de trama sin los bits que cambian, las 3 direcciones y
     * el número de fragmento. */
    uint8_t aad[22];
    aad[0] = f[0] & 0x8f;
    aad[1] = (uint8_t)((f[1] & ~0x38) | FC_PROTECTED);
    memcpy(aad + 2, f + 4, 18);
    aad[20] = f[22] & 0x0f;
    aad[21] = 0;
    uint8_t nonce[13];
    nonce[0] = 0;
    memcpy(nonce + 1, w->mac, 6);
    for (int i = 0; i < 6; i++) nonce[7 + i] = (uint8_t)(pn >> (40 - 8 * i));
    ccm_seal(w->tk.rk, nonce, aad, sizeof(aad), body, blen, f + n, f + n + blen);
    return w->ops->tx(w->drv, f, n + blen + CCMP_MIC);
}

/* ---- Saludo de 4 pasos ---- */

static void send_eapol_key(struct wifi *w, uint8_t version, uint16_t info, uint64_t replay, const uint8_t *nonce,
                           const uint8_t *data, size_t data_len, const uint8_t kck[16]) {
    uint8_t m[4 + EAPOL_KEY_LEN + 64];
    size_t len = 4 + EAPOL_KEY_LEN + data_len;
    memset(m, 0, len);
    m[0] = version;
    m[1] = 3;   /* EAPOL-Key */
    put_be16(m + 2, (uint16_t)(len - 4));
    uint8_t *k = m + 4;
    k[0] = 2;   /* RSN */
    put_be16(k + 1, info);
    put_be64(k + 5, replay);
    if (nonce) memcpy(k + 13, nonce, 32);
    put_be16(k + 93, (uint16_t)data_len);
    if (data_len) memcpy(k + 95, data, data_len);
    wpa_eapol_mic(kck, m, len, k + 77);
    send_data(w, w->cur.bssid, 0x888e, m, len);
}

/* Busca la clave de grupo (GTK) en los datos ya descifrados. */
static bool find_gtk(const uint8_t *d, size_t len, int *keyid, const uint8_t **gtk, const uint8_t **rsn, size_t *rsn_len) {
    *gtk = NULL;
    if (rsn) *rsn = NULL;
    size_t p = 0;
    while (p + 2 <= len) {
        uint8_t id = d[p], l = d[p + 1];
        if (id == 0xdd && l == 0) break;   /* Relleno. */
        if (p + 2 + l > len) return false;
        if (id == 48 && rsn && *rsn == NULL) {
            *rsn = d + p;
            *rsn_len = l + 2u;
        } else if (id == 0xdd && l >= 6 && d[p + 2] == 0x00 && d[p + 3] == 0x0f && d[p + 4] == 0xac && d[p + 5] == 1) {
            if (l != 6 + 16 || *gtk != NULL) return false;   /* Solo GTK de CCMP, una sola. */
            *keyid = d[p + 6] & 3;
            *gtk = d + p + 8;
        }
        p += 2u + l;
    }
    return *gtk != NULL && *keyid != 0;
}

static void install_gtk(struct wifi *w, int keyid, const uint8_t gtk[16], const uint8_t rsc[8]) {
    struct key *k = &w->gtk[keyid];
    if (k->on && crypto_equal(k->key, gtk, 16)) return;   /* Ya está: no reiniciar (KRACK). */
    key_set(k, gtk);
    uint64_t pn = 0;
    for (int i = 5; i >= 0; i--) pn = pn << 8 | rsc[i];
    w->gtk_rx_pn[keyid] = pn;
}

static bool check_mic(const uint8_t kck[16], uint8_t *m, size_t len) {
    uint8_t got[16], want[16];
    memcpy(got, m + 4 + 77, 16);
    memset(m + 4 + 77, 0, 16);
    wpa_eapol_mic(kck, m, len, want);
    memcpy(m + 4 + 77, got, 16);
    return crypto_equal(got, want, 16);
}

static void handshake_failed(struct wifi *w, enum wifi_result r) {
    send_deauth(w, 15);   /* "El saludo de 4 pasos no terminó a tiempo". */
    if (w->ops->joined) w->ops->joined(w->drv, w->cur.bssid, w->cur.channel, 0);
    forget_keys(w);
    set_state(w, WIFI_IDLE, r);
}

static void eapol_rx(struct wifi *w, uint8_t *m, size_t len) {
    if (!w->secure || len < 4 + EAPOL_KEY_LEN || m[1] != 3) return;
    size_t body = be16(m + 2);
    if (body < EAPOL_KEY_LEN || body + 4 > len) return;
    len = body + 4;
    uint8_t *k = m + 4;
    if (k[0] != 2) return;
    uint16_t info = be16(k + 1);
    if ((info & 7) != 2) return;   /* Solo HMAC-SHA1 + AES. */
    uint64_t replay = be64(k + 5);
    size_t dlen = be16(k + 93);
    if (95 + dlen > body) return;
    uint8_t *data = k + 95;
    if (w->replay_valid && replay <= w->replay) return;   /* Repetido o viejo. */
    enum wifi_state st = w->state;

    if (info & KI_PAIRWISE) {
        if ((info & KI_ACK) && !(info & KI_MIC)) {
            /* Mensaje 1: ANonce. Sin MIC, así que no se cree en nada aún. */
            if (st != WIFI_HANDSHAKE && st != WIFI_CONNECTED) return;
            memcpy(w->anonce, k + 13, 32);
            w->have_anonce = true;
            random_bytes(w->snonce, 32);
            wpa_ptk(w->pmk, w->cur.bssid, w->mac, w->anonce, w->snonce, &w->tptk);
            send_eapol_key(w, m[0], KI_VER2 | KI_PAIRWISE | KI_MIC, replay, w->snonce, our_rsn, sizeof(our_rsn),
                           w->tptk.kck);
            return;
        }
        if ((info & (KI_ACK | KI_MIC | KI_INSTALL | KI_ENCDATA)) == (KI_ACK | KI_MIC | KI_INSTALL | KI_ENCDATA)) {
            /* Mensaje 3. */
            if (!w->have_anonce || !crypto_equal(k + 13, w->anonce, 32)) return;
            if (!check_mic(w->tptk.kck, m, len)) return;
            w->replay = replay;
            w->replay_valid = true;
            if (dlen < 24 || dlen % 8 || dlen > 256) { handshake_failed(w, WIFI_ERR_REFUSED); return; }
            uint8_t plain[256];
            if (!aes_unwrap(w->tptk.kek, data, dlen, plain)) { handshake_failed(w, WIFI_ERR_REFUSED); return; }
            int keyid = 0;
            const uint8_t *gtk, *rsn;
            size_t rsn_len = 0;
            bool ok = find_gtk(plain, dlen - 8, &keyid, &gtk, &rsn, &rsn_len)
                   && rsn != NULL && rsn_len == w->cur.rsn_ie_len && memcmp(rsn, w->cur.rsn_ie, rsn_len) == 0;
            if (!ok) {
                /* RSN distinto al anunciado: alguien quiere bajarnos el cifrado. */
                crypto_wipe(plain, sizeof(plain));
                handshake_failed(w, WIFI_ERR_REFUSED);
                return;
            }
            uint8_t rsc[8], ver = m[0];
            memcpy(rsc, k + 61, 8);   /* Mandar reusa el búfer donde llegó el mensaje. */
            send_eapol_key(w, ver, KI_VER2 | KI_PAIRWISE | KI_MIC | KI_SECURE, replay, NULL, NULL, 0, w->tptk.kck);
            /* Poner la clave solo si es nueva (un mensaje 3 repetido no la reinicia). */
            if (!w->tk.on || !crypto_equal(w->tk.key, w->tptk.tk, 16)) {
                w->ptk = w->tptk;
                w->ptk_ok = true;
                key_set(&w->tk, w->ptk.tk);
                w->tx_pn = 0;
                memset(w->rx_pn, 0, sizeof(w->rx_pn));
            }
            install_gtk(w, keyid, gtk, rsc);
            crypto_wipe(plain, sizeof(plain));
            if (st != WIFI_CONNECTED) {
                set_state(w, WIFI_CONNECTED, WIFI_OK);
            }
        }
        return;
    }
    /* Clave de grupo nueva (mensaje 1 de 2). */
    if (st != WIFI_CONNECTED || !w->ptk_ok) return;
    if ((info & (KI_ACK | KI_MIC | KI_SECURE | KI_ENCDATA)) != (KI_ACK | KI_MIC | KI_SECURE | KI_ENCDATA)) return;
    if (!check_mic(w->ptk.kck, m, len)) return;
    w->replay = replay;
    w->replay_valid = true;
    if (dlen < 24 || dlen % 8 || dlen > 256) return;
    uint8_t plain[256];
    if (!aes_unwrap(w->ptk.kek, data, dlen, plain)) return;
    int keyid = 0;
    const uint8_t *gtk;
    if (find_gtk(plain, dlen - 8, &keyid, &gtk, NULL, NULL)) {
        install_gtk(w, keyid, gtk, k + 61);
        send_eapol_key(w, m[0], KI_VER2 | KI_MIC | KI_SECURE, replay, NULL, NULL, 0, w->ptk.kck);
    }
    crypto_wipe(plain, sizeof(plain));
}

/* ---- Tramas que llegan ---- */

static void queue_eth(struct wifi *w, const uint8_t dst[6], const uint8_t src[6], uint16_t type, const uint8_t *p, size_t n) {
    if (n + 14 > NET_FRAME_MAX) return;
    if (w->rxq_count == RXQ) {
        w->nif->rx_dropped++;
        return;
    }
    int i = (w->rxq_head + w->rxq_count) % RXQ;
    uint8_t *e = w->rxq[i];
    memcpy(e, dst, 6);
    memcpy(e + 6, src, 6);
    put_be16(e + 12, type);
    memcpy(e + 14, p, n);
    w->rxq_len[i] = (uint16_t)(n + 14);
    w->rxq_count++;
}

static void data_rx(struct wifi *w, const uint8_t *f, size_t len) {
    if (w->state < WIFI_HANDSHAKE) return;
    if ((f[1] & (FC_TODS | FC_FROMDS)) != FC_FROMDS) return;   /* Solo del punto de acceso hacia nosotros. */
    if (f[1] & FC_MOREFRAG || (f[22] & 0x0f)) return;          /* Sin fragmentos. */
    const uint8_t *a1 = f + 4, *a2 = f + 10, *a3 = f + 16;
    if (memcmp(a2, w->cur.bssid, 6) != 0) return;
    bool group = a1[0] & 1;
    if (!group && memcmp(a1, w->mac, 6) != 0) return;
    if (group && memcmp(a3, w->mac, 6) == 0) return;           /* Nuestra propia difusión de vuelta. */
    bool qos = (f[0] & 0xf0) & 0x80;
    if (f[0] & 0x40) return;                                    /* "Null data": nada que entregar. */
    size_t hl = qos ? 26 : 24;
    if (len < hl) return;
    int tid = qos ? (f[24] & 0x0f) : 16;
    const uint8_t *body = f + hl;
    size_t blen = len - hl;
    if (f[1] & FC_PROTECTED) {
        if (blen < 8 + CCMP_MIC || !(body[3] & 0x20)) return;
        int keyid = body[3] >> 6;
        struct key *k = group ? &w->gtk[keyid] : (keyid == 0 ? &w->tk : NULL);
        if (k == NULL || !k->on) return;
        uint64_t pn = (uint64_t)body[0] | (uint64_t)body[1] << 8;
        for (int i = 0; i < 4; i++) pn |= (uint64_t)body[4 + i] << (16 + 8 * i);
        uint64_t *last = group ? &w->gtk_rx_pn[keyid] : &w->rx_pn[tid];
        if (pn <= *last) return;   /* Repetida. */
        uint8_t aad[30];
        aad[0] = f[0] & 0x8f;
        aad[1] = (uint8_t)((f[1] & ~0x38) | FC_PROTECTED);
        memcpy(aad + 2, f + 4, 18);
        aad[20] = f[22] & 0x0f;
        aad[21] = 0;
        size_t alen = 22;
        if (qos) {
            aad[22] = f[24] & 0x0f;
            aad[23] = 0;
            alen = 24;
        }
        uint8_t nonce[13];
        nonce[0] = qos ? (uint8_t)(f[24] & 0x0f) : 0;
        memcpy(nonce + 1, a2, 6);
        for (int i = 0; i < 6; i++) nonce[7 + i] = (uint8_t)(pn >> (40 - 8 * i));
        size_t clen = blen - 8 - CCMP_MIC;
        if (!ccm_open(k->rk, nonce, aad, alen, body + 8, clen, body + 8 + clen, w->tmp)) return;
        *last = pn;
        body = w->tmp;
        blen = clen;
    } else if (w->tk.on || (w->secure && w->state != WIFI_HANDSHAKE)) {
        return;   /* Con claves puestas no se acepta nada sin cifrar. */
    }
    if (blen < 8 || memcmp(body, llc_snap, 3) != 0 || body[3] != 0 || body[4] != 0 || (body[5] != 0 && body[5] != 0xf8))
        return;
    uint16_t type = be16(body + 6);
    if (type == 0x888e) {
        if (group) return;
        if (body != w->tmp) memcpy(w->tmp, body, blen);
        eapol_rx(w, w->tmp + 8, blen - 8);
        return;
    }
    if (w->state != WIFI_CONNECTED) return;
    queue_eth(w, a1, a3, type, body + 8, blen - 8);
}

static void mgmt_rx(struct wifi *w, const uint8_t *f, size_t len, int channel, int rssi) {
    uint8_t t = f[0] & 0xfc;
    if (t == FT_BEACON || t == FT_PROBE_RESP) {
        got_bss(w, f, len, channel, rssi);
        return;
    }
    if (memcmp(f + 4, w->mac, 6) != 0 || memcmp(f + 10, w->cur.bssid, 6) != 0) return;
    if (t == FT_AUTH && w->state == WIFI_AUTHENTICATING && len >= 24 + 6) {
        if (le16(f + 24) != 0 || le16(f + 26) != 2) return;
        if (le16(f + 28) != 0) {
            set_state(w, WIFI_IDLE, WIFI_ERR_REFUSED);
            return;
        }
        set_state(w, WIFI_ASSOCIATING, WIFI_OK);
        w->tries = 0;
        w->deadline = timer_ticks() + TIMER_HZ;
        send_assoc(w);
    } else if (t == FT_ASSOC_RESP && w->state == WIFI_ASSOCIATING && len >= 24 + 6) {
        if (le16(f + 26) != 0) {
            set_state(w, WIFI_IDLE, WIFI_ERR_REFUSED);
            return;
        }
        w->aid = le16(f + 28) & 0x3fff;
        if (w->ops->joined) w->ops->joined(w->drv, w->cur.bssid, w->cur.channel, w->aid);
        if (w->secure) {
            set_state(w, WIFI_HANDSHAKE, WIFI_OK);
            w->deadline = timer_ticks() + 5 * TIMER_HZ;
        } else {
            set_state(w, WIFI_CONNECTED, WIFI_OK);
        }
    } else if ((t == FT_DEAUTH || t == FT_DISASSOC) && w->state >= WIFI_AUTHENTICATING) {
        /* Sin PMF estas tramas no se pueden comprobar; se acepta salir. */
        bool was_handshake = w->state == WIFI_HANDSHAKE;
        if (w->ops->joined) w->ops->joined(w->drv, w->cur.bssid, w->cur.channel, 0);
        forget_keys(w);
        set_state(w, WIFI_IDLE, was_handshake ? WIFI_ERR_PASSWORD : WIFI_ERR_LOST);
    }
}

void wifi_rx(struct wifi *w, const uint8_t *frame, size_t len, int channel, int rssi) {
    if (w == NULL || frame == NULL || len < 24 || len > FRAME_MAX) return;
    if ((frame[0] & 0x03) != 0) return;   /* Versión 0 solamente. */
    uint8_t type = (frame[0] >> 2) & 3;
    if (type == 0) mgmt_rx(w, frame, len, channel, rssi);
    else if (type == 2) {
        memcpy(w->out, frame, len);   /* Copia propia: el controlador puede reusar su búfer. */
        data_rx(w, w->out, len);
    }
}

void wifi_scan_done(struct wifi *w) {
    if (w->state != WIFI_SCANNING) return;
    set_state(w, WIFI_IDLE, w->result);
}

/* ---- El hilo de la red ---- */

static bool start_connect(struct wifi *w) {
    int best = -1;
    uint64_t now = timer_ticks();
    uint64_t f = spin_lock(&w->lock);
    for (int i = 0; i < w->nbss; i++) {
        struct wifi_bss *b = &w->bss[i];
        if (b->ssid_len != w->want_ssid_len || memcmp(b->ssid, w->want_ssid, b->ssid_len) != 0) continue;
        if (now - b->seen > 60 * TIMER_HZ) continue;
        if (best < 0 || b->rssi > w->bss[best].rssi) best = i;
    }
    if (best >= 0) w->cur = w->bss[best];
    spin_unlock(&w->lock, f);
    if (best < 0) return false;
    if (w->cur.security == WIFI_UNSUPPORTED) {
        set_state(w, WIFI_IDLE, WIFI_ERR_UNSUPPORTED);
        return true;
    }
    if ((w->cur.security == WIFI_WPA2) != w->secure) {
        /* Contraseña para una red abierta o al revés. */
        set_state(w, WIFI_IDLE, w->secure ? WIFI_ERR_UNSUPPORTED : WIFI_ERR_PASSWORD);
        return true;
    }
    forget_keys(w);
    w->ops->set_channel(w->drv, w->cur.channel);
    set_state(w, WIFI_AUTHENTICATING, WIFI_OK);
    w->tries = 0;
    w->deadline = timer_ticks() + TIMER_HZ;
    send_auth(w);
    return true;
}

static void work(struct wifi *w) {
    uint64_t f = spin_lock(&w->lock);
    enum req r = w->req;
    w->req = REQ_NONE;
    if (r == REQ_CONNECT) {
        memcpy(w->pmk, w->want_pmk, 32);
        crypto_wipe(w->want_pmk, 32);
        w->secure = w->want_secure;
    }
    spin_unlock(&w->lock, f);
    uint64_t now = timer_ticks();

    if (r == REQ_DISCONNECT || r == REQ_CONNECT) {
        if (w->state >= WIFI_AUTHENTICATING) {
            send_deauth(w, 3);   /* "Me voy". */
            if (w->ops->joined) w->ops->joined(w->drv, w->cur.bssid, w->cur.channel, 0);
        }
        forget_keys(w);
        set_state(w, WIFI_IDLE, WIFI_OK);
    }
    if (r == REQ_SCAN || r == REQ_CONNECT) {
        w->connect_after_scan = false;
        if (r == REQ_CONNECT && start_connect(w)) return;
        set_state(w, WIFI_SCANNING, WIFI_OK);
        w->connect_after_scan = r == REQ_CONNECT;
        w->deadline = now + 15 * TIMER_HZ;
        if (!w->ops->scan(w->drv)) set_state(w, WIFI_IDLE, WIFI_ERR_TIMEOUT);
        return;
    }
    switch (w->state) {
    case WIFI_SCANNING:
        if (now >= w->deadline) set_state(w, WIFI_IDLE, WIFI_OK);
        break;
    case WIFI_IDLE:
        if (w->connect_after_scan) {
            w->connect_after_scan = false;
            if (!start_connect(w)) set_state(w, WIFI_IDLE, WIFI_ERR_NOT_FOUND);
        }
        break;
    case WIFI_AUTHENTICATING:
    case WIFI_ASSOCIATING:
        if (now >= w->deadline) {
            if (++w->tries >= 3) {
                set_state(w, WIFI_IDLE, WIFI_ERR_TIMEOUT);
                break;
            }
            w->deadline = now + TIMER_HZ;
            if (w->state == WIFI_AUTHENTICATING) send_auth(w); else send_assoc(w);
        }
        break;
    case WIFI_HANDSHAKE:
        if (now >= w->deadline) handshake_failed(w, WIFI_ERR_PASSWORD);   /* Casi siempre: contraseña mal. */
        break;
    case WIFI_CONNECTED:
        break;
    }
}

static size_t nif_poll(struct netif *nif, void *buf) {
    struct wifi *w = nif->driver;
    work(w);
    if (w->rxq_count == 0) w->ops->poll(w->drv);
    if (w->rxq_count == 0) return 0;
    int i = w->rxq_head;
    size_t n = w->rxq_len[i];
    memcpy(buf, w->rxq[i], n);
    w->rxq_head = (i + 1) % RXQ;
    w->rxq_count--;
    return n;
}

static bool nif_send(struct netif *nif, const void *frame, size_t len) {
    struct wifi *w = nif->driver;
    if (len < 14) return true;
    if (w->state != WIFI_CONNECTED) return true;   /* Sin red: se pierde, como sin cable. */
    const uint8_t *e = frame;
    if (memcmp(e + 6, w->mac, 6) != 0) return true;   /* Solo lo nuestro. */
    uint16_t type = be16(e + 12);
    if (type == 0x888e) return true;   /* EAPOL solo lo manda el wifi mismo. */
    return send_data(w, e, type, e + 14, len - 14);
}

static bool nif_link(struct netif *nif) {
    struct wifi *w = nif->driver;
    return w->state == WIFI_CONNECTED;
}

static const struct netif_ops wifi_netif_ops = {
    .send = nif_send,
    .poll = nif_poll,
    .link_up = nif_link,
};

/* ---- Para controladores y comandos ---- */

struct wifi *wifi_register(const struct wifi_ops *ops, void *drv, const char *model, const uint8_t mac[6]) {
    if (nwifi >= MAX_WIFI) return NULL;
    struct wifi *w = kzalloc(sizeof(*w));
    if (w == NULL) return NULL;
    w->ops = ops;
    w->drv = drv;
    memcpy(w->mac, mac, 6);
    size_t i = 0;
    for (; model[i] && i < sizeof(w->model) - 1; i++) w->model[i] = model[i];
    w->nif = net_register(&wifi_netif_ops, w, w->model, mac);
    if (w->nif == NULL) {
        kfree(w);
        return NULL;
    }
    wifis[nwifi++] = w;
    return w;
}

int wifi_count(void) { return nwifi; }
struct wifi *wifi_get(int index) { return index >= 0 && index < nwifi ? wifis[index] : NULL; }
const char *wifi_name(struct wifi *w) { return w->nif->name; }

static void request(struct wifi *w, enum req r) {
    uint64_t f = spin_lock(&w->lock);
    w->req = r;
    spin_unlock(&w->lock, f);
}

bool wifi_start_scan(struct wifi *w) {
    /* Buscar cambia de canal: no se puede mientras está unida a una red. */
    uint64_t f = spin_lock(&w->lock);
    bool ok = w->req == REQ_NONE && (w->state == WIFI_IDLE || w->state == WIFI_SCANNING);
    if (ok) w->req = REQ_SCAN;
    spin_unlock(&w->lock, f);
    return ok;
}

int wifi_results(struct wifi *w, struct wifi_bss *out, int max) {
    uint64_t f = spin_lock(&w->lock);
    int n = w->nbss < max ? w->nbss : max;
    for (int i = 0; i < n; i++) {
        out[i] = w->bss[i];
        memset(out[i].rsn_ie, 0, sizeof(out[i].rsn_ie));
    }
    spin_unlock(&w->lock, f);
    return n;
}

enum wifi_result wifi_connect(struct wifi *w, const uint8_t *ssid, size_t ssid_len, const char *pass) {
    if (ssid_len == 0 || ssid_len > WIFI_SSID_MAX) return WIFI_ERR_NOT_FOUND;
    uint8_t pmk[32];
    bool secure = pass != NULL && pass[0] != 0;
    if (secure) {
        size_t n = 0;
        while (pass[n] && n < 64) n++;
        if (!wpa_pmk(pass, n, ssid, ssid_len, pmk)) return WIFI_ERR_PASSWORD;
    }
    enum wifi_result r = wifi_connect_pmk(w, ssid, ssid_len, secure ? pmk : NULL);
    crypto_wipe(pmk, sizeof(pmk));
    return r;
}

enum wifi_result wifi_connect_pmk(struct wifi *w, const uint8_t *ssid, size_t ssid_len, const uint8_t pmk[32]) {
    if (ssid_len == 0 || ssid_len > WIFI_SSID_MAX) return WIFI_ERR_NOT_FOUND;
    uint64_t f = spin_lock(&w->lock);
    memcpy(w->want_ssid, ssid, ssid_len);
    w->want_ssid_len = ssid_len;
    w->want_secure = pmk != NULL;
    if (pmk != NULL) memcpy(w->want_pmk, pmk, 32); else crypto_wipe(w->want_pmk, 32);
    w->req = REQ_CONNECT;
    w->result = WIFI_OK;
    spin_unlock(&w->lock, f);
    return WIFI_OK;
}

bool wifi_current(struct wifi *w, struct wifi_bss *out) {
    uint64_t f = spin_lock(&w->lock);
    bool on = w->state == WIFI_CONNECTED && w->req == REQ_NONE;
    if (on) *out = w->cur;
    spin_unlock(&w->lock, f);
    return on;
}

void wifi_disconnect(struct wifi *w) { request(w, REQ_DISCONNECT); }

enum wifi_state wifi_state(struct wifi *w, enum wifi_result *last) {
    uint64_t f = spin_lock(&w->lock);
    enum wifi_state s = w->state;
    if (last) *last = w->result;
    if (w->req == REQ_CONNECT || w->req == REQ_SCAN) s = WIFI_SCANNING;   /* Pedido, aún sin empezar. */
    spin_unlock(&w->lock, f);
    return s;
}

const char *wifi_result_text(enum wifi_result r) {
    switch (r) {
    case WIFI_OK:              return "listo";
    case WIFI_ERR_NOT_FOUND:   return "no se encontro esa red";
    case WIFI_ERR_TIMEOUT:     return "la red no contesto";
    case WIFI_ERR_REFUSED:     return "la red no nos dejo entrar";
    case WIFI_ERR_PASSWORD:    return "la contrasena no es correcta (o la red no termino el saludo)";
    case WIFI_ERR_UNSUPPORTED: return "esa red usa una seguridad que MONE todavia no maneja (WEP, WPA1, WPA3 o de empresa)";
    case WIFI_ERR_LOST:        return "se perdio la conexion";
    }
    return "?";
}
