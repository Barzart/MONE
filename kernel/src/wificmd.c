/* SPDX-License-Identifier: GPL-2.0-or-later */
/* El comando "wifi" y las redes guardadas.
 *
 *  - Las contraseñas no se guardan: se guarda la PMK de cada red (ver
 *    wifisave.h), en /configuracion/wifi.txt, que ningún programa puede
 *    leer (vfs.c). La contraseña escrita se borra de la memoria al usarla.
 *  - Cualquier usuario puede conectarse a una red (queda guardada para la
 *    PC); solo un administrador puede olvidar una.
 *  - Un hilo ("wifi") se conecta solo a la red guardada que se oiga más
 *    fuerte, y vuelve a conectarse si se pierde. "wifi desconectar" lo
 *    detiene hasta el próximo "wifi conectar". Si una red guardada rechaza
 *    la clave, espera 5 minutos antes de probar otra vez, para no insistir. */
#include "wificmd.h"
#include "console.h"
#include "crypto.h"
#include "heap.h"
#include "sched.h"
#include "spinlock.h"
#include "timer.h"
#include "users.h"
#include "vfs.h"
#include "wifi.h"
#include "wifisave.h"
#include "wpa.h"

void *memcpy(void *dest, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#define SAVED_FILE "/configuracion/wifi.txt"
#define SAVED_DIR  "/configuracion"
#define MAX_CARDS  4

static struct wifi_saved saved[WIFI_SAVED_MAX];
static int nsaved;
static struct spinlock saved_lock;

/* Lo que hace el hilo automático con cada tarjeta. */
enum phase { P_WAIT, P_SCAN, P_CONNECTING, P_CONNECTED };
struct autoc {
    enum phase phase;
    uint64_t next;      /* No probar antes de este pulso. */
    uint64_t since;     /* Pulso en que empezó la fase. */
    bool off;           /* "wifi desconectar": no conectarse solo. */
    bool busy;          /* Un comando está usando la tarjeta. */
};
static struct autoc autos[MAX_CARDS];
static struct spinlock auto_lock;

/* ---- Redes guardadas ---- */

static bool find_saved(const uint8_t *ssid, size_t len, struct wifi_saved *out) {
    bool found = false;
    uint64_t f = spin_lock(&saved_lock);
    for (int i = 0; i < nsaved && !found; i++) {
        if (saved[i].ssid_len == len && memcmp(saved[i].ssid, ssid, len) == 0) {
            if (out) *out = saved[i];
            found = true;
        }
    }
    spin_unlock(&saved_lock, f);
    return found;
}

static bool write_file(void) {
    char *buf = kmalloc(WIFI_SAVED_TEXT_MAX);
    if (buf == NULL) return false;
    uint64_t f = spin_lock(&saved_lock);
    size_t len = wifisave_format(saved, nsaved, buf, WIFI_SAVED_TEXT_MAX);
    spin_unlock(&saved_lock, f);
    int err = -1;
    if (len > 0) {
        users_system_begin();
        vfs_mkdir(SAVED_DIR);
        err = vfs_write_all(SAVED_FILE, buf, len, false);
        users_system_end();
    }
    crypto_wipe(buf, WIFI_SAVED_TEXT_MAX);
    kfree(buf);
    return err == 0;
}

/* Guarda (o cambia) una red. La más vieja sale si ya no caben. */
static bool put_saved(const struct wifi_saved *e) {
    uint64_t f = spin_lock(&saved_lock);
    int at = 0;
    while (at < nsaved && !(saved[at].ssid_len == e->ssid_len && memcmp(saved[at].ssid, e->ssid, e->ssid_len) == 0)) at++;
    if (at == nsaved) {
        if (nsaved == WIFI_SAVED_MAX) {
            for (int i = 0; i + 1 < nsaved; i++) saved[i] = saved[i + 1];
            at = nsaved - 1;
        } else {
            nsaved++;
        }
    }
    saved[at] = *e;
    spin_unlock(&saved_lock, f);
    return write_file();
}

static bool forget_saved(const uint8_t *ssid, size_t len) {
    bool found = false;
    uint64_t f = spin_lock(&saved_lock);
    for (int i = 0; i < nsaved; i++) {
        if (saved[i].ssid_len == len && memcmp(saved[i].ssid, ssid, len) == 0) {
            for (int k = i; k + 1 < nsaved; k++) saved[k] = saved[k + 1];
            nsaved--;
            crypto_wipe(&saved[nsaved], sizeof(saved[nsaved]));
            found = true;
            break;
        }
    }
    spin_unlock(&saved_lock, f);
    if (found) write_file();
    return found;
}

/* ---- Mostrar nombres de redes ---- */

/* Un nombre de red son 32 bytes cualesquiera: se muestran solo letras
 * normales (y acentos de 2 bytes bien formados); lo demás sale como '?',
 * para que una red con un nombre raro no pueda ensuciar la pantalla. */
static void print_ssid(const uint8_t *s, size_t len) {
    kprintf("\"");
    for (size_t i = 0; i < len; i++) {
        uint8_t c = s[i];
        if (c >= 0x20 && c < 0x7f) {
            console_putc((char)c);
        } else if (c >= 0xc2 && c <= 0xdf && i + 1 < len && (s[i + 1] & 0xc0) == 0x80) {
            console_putc((char)c);
            console_putc((char)s[++i]);
        } else {
            console_putc('?');
        }
    }
    kprintf("\"");
}

static const char *bars(int rssi) {
    if (rssi >= -55) return "[####]";
    if (rssi >= -67) return "[### ]";
    if (rssi >= -78) return "[##  ]";
    return "[#   ]";
}

/* ---- El hilo automático ---- */

static struct wifi_bss *auto_buf;

/* La red guardada que más fuerte se oyó desde el pulso "since". */
static bool best_saved(struct wifi *w, struct wifi_bss *list, uint64_t since, struct wifi_bss *best,
                       struct wifi_saved *key) {
    int n = wifi_results(w, list, WIFI_MAX_BSS);
    bool found = false;
    for (int i = 0; i < n; i++) {
        struct wifi_bss *b = &list[i];
        if (b->seen < since || b->ssid_len == 0 || b->security == WIFI_UNSUPPORTED) continue;
        struct wifi_saved e;
        if (!find_saved(b->ssid, b->ssid_len, &e)) continue;
        if (e.open != (b->security == WIFI_OPEN)) {
            crypto_wipe(&e, sizeof(e));
            continue;
        }
        if (!found || b->rssi > best->rssi) {
            *best = *b;
            *key = e;
            found = true;
        }
        crypto_wipe(&e, sizeof(e));
    }
    return found;
}

static void auto_step(int i, struct wifi *w) {
    uint64_t now = timer_ticks();
    uint64_t f = spin_lock(&auto_lock);
    struct autoc a = autos[i];
    spin_unlock(&auto_lock, f);
    if (a.off || a.busy) return;

    enum wifi_result res;
    enum wifi_state st = wifi_state(w, &res);
    enum phase p = a.phase;
    switch (a.phase) {
    case P_WAIT:
        if (st == WIFI_CONNECTED) {
            p = P_CONNECTED;
        } else if (st == WIFI_IDLE && now >= a.next) {
            if (wifi_start_scan(w)) {
                p = P_SCAN;
                a.since = now;
            }
        }
        break;
    case P_SCAN:
        if (st == WIFI_IDLE) {
            struct wifi_bss b;
            struct wifi_saved key;
            if (best_saved(w, auto_buf, a.since, &b, &key)) {
                wifi_connect_pmk(w, key.ssid, key.ssid_len, key.open ? NULL : key.pmk);
                p = P_CONNECTING;
                a.since = now;
            } else {
                p = P_WAIT;
                a.next = now + 30 * TIMER_HZ;
            }
            crypto_wipe(&key, sizeof(key));
        } else if (now - a.since > 20 * TIMER_HZ) {
            p = P_WAIT;
            a.next = now + 30 * TIMER_HZ;
        }
        break;
    case P_CONNECTING:
        if (st == WIFI_CONNECTED) {
            p = P_CONNECTED;
        } else if ((st == WIFI_IDLE && res != WIFI_OK) || now - a.since > 30 * TIMER_HZ) {
            p = P_WAIT;
            a.next = now + (res == WIFI_ERR_PASSWORD ? 300 : 30) * TIMER_HZ;
        }
        break;
    case P_CONNECTED:
        if (st == WIFI_IDLE) {
            p = P_WAIT;
            a.next = now + 2 * TIMER_HZ;   /* Se perdió: probar de nuevo pronto. */
        }
        break;
    }
    f = spin_lock(&auto_lock);
    /* Un comando pudo empezar mientras tanto: él decide la fase. */
    if (!autos[i].busy && !autos[i].off) {
        autos[i].phase = p;
        autos[i].next = a.next;
        autos[i].since = a.since;
    }
    spin_unlock(&auto_lock, f);
}

static void auto_thread(void *arg) {
    (void)arg;
    for (;;) {
        thread_sleep_ms(1000);
        uint64_t f = spin_lock(&saved_lock);
        int count = nsaved;
        spin_unlock(&saved_lock, f);
        if (count == 0) continue;
        for (int i = 0; i < wifi_count() && i < MAX_CARDS; i++) auto_step(i, wifi_get(i));
    }
}

void wifi_saved_init(void) {
    void *data;
    size_t size;
    users_system_begin();
    bool ok = vfs_read_all(SAVED_FILE, &data, &size);
    users_system_end();
    if (ok) {
        uint64_t f = spin_lock(&saved_lock);
        nsaved = wifisave_parse(data, size, saved, WIFI_SAVED_MAX);
        spin_unlock(&saved_lock, f);
        crypto_wipe(data, size);
        kfree(data);
    }
    auto_buf = kmalloc(WIFI_MAX_BSS * sizeof(struct wifi_bss));
    if (auto_buf != NULL) thread_create("wifi", auto_thread, NULL, NULL);
}

/* ---- El comando ---- */

static void set_busy(int i, bool busy) {
    uint64_t f = spin_lock(&auto_lock);
    autos[i].busy = busy;
    spin_unlock(&auto_lock, f);
}

/* Al terminar un comando: qué hace después el hilo automático. */
static void set_after(int i, enum phase p, uint64_t delay, bool off) {
    uint64_t f = spin_lock(&auto_lock);
    autos[i].phase = p;
    autos[i].next = timer_ticks() + delay;
    autos[i].since = timer_ticks();
    autos[i].off = off;
    autos[i].busy = false;
    spin_unlock(&auto_lock, f);
}

/* Espera a que la tarjeta deje de buscar (como mucho 16 s). */
static void wait_scan(struct wifi *w) {
    for (int t = 0; t < 160; t++) {
        thread_sleep_ms(100);
        if (wifi_state(w, NULL) != WIFI_SCANNING) return;
    }
}

/* Busca una red por nombre entre lo oído desde "since". */
static bool find_bss(struct wifi *w, struct wifi_bss *list, uint64_t since, const uint8_t *ssid, size_t len,
                     struct wifi_bss *out) {
    int n = wifi_results(w, list, WIFI_MAX_BSS);
    bool found = false;
    for (int i = 0; i < n; i++) {
        struct wifi_bss *b = &list[i];
        if (b->seen < since || b->ssid_len != len || memcmp(b->ssid, ssid, len) != 0) continue;
        if (!found || b->rssi > out->rssi) *out = *b;
        found = true;
    }
    return found;
}

static void cmd_status(void) {
    if (wifi_count() == 0) {
        kprintf("No hay ninguna tarjeta wifi que MONE sepa manejar.\n");
        return;
    }
    for (int i = 0; i < wifi_count(); i++) {
        struct wifi *w = wifi_get(i);
        struct wifi_bss b;
        enum wifi_result res;
        enum wifi_state st = wifi_state(w, &res);
        kprintf("%s: ", wifi_name(w));
        if (wifi_current(w, &b)) {
            kprintf("conectada a ");
            print_ssid(b.ssid, b.ssid_len);
            kprintf(" %s canal %d, %d dBm\n", bars(b.rssi), b.channel, b.rssi);
            continue;
        }
        switch (st) {
        case WIFI_SCANNING:       kprintf("buscando redes\n"); break;
        case WIFI_AUTHENTICATING:
        case WIFI_ASSOCIATING:
        case WIFI_HANDSHAKE:      kprintf("conectandose\n"); break;
        default:
            kprintf("sin conexion");
            if (res != WIFI_OK) kprintf(" (la ultima vez: %s)", wifi_result_text(res));
            kprintf("\n");
        }
    }
    kprintf("Escribe 'wifi buscar' para ver las redes y 'wifi conectar <red>' para entrar.\n");
}

static void cmd_scan(struct wifi *w, struct wifi_bss *list) {
    uint64_t start = timer_ticks();
    if (wifi_start_scan(w)) {
        kprintf("Buscando redes...\n");
        wait_scan(w);
    } else {
        /* Conectada: buscar la desconectaría. Muestro lo oído en el último minuto. */
        kprintf("Estas conectada, asi que muestro las redes que se oyeron en el ultimo minuto.\n");
        start = start > 60 * TIMER_HZ ? start - 60 * TIMER_HZ : 0;
    }
    int n = wifi_results(w, list, WIFI_MAX_BSS);
    /* Una línea por nombre (la antena que más fuerte se oye), de más a menos fuerte. */
    int shown = 0, hidden = 0;
    for (int i = 0; i < n; i++) {
        if (list[i].seen < start) continue;
        if (list[i].ssid_len == 0 || list[i].ssid[0] == 0) {
            hidden++;
            continue;
        }
        bool dup = false;
        for (int k = 0; k < n && !dup; k++) {
            if (k == i || list[k].seen < start || list[k].ssid_len != list[i].ssid_len) continue;
            if (memcmp(list[k].ssid, list[i].ssid, list[i].ssid_len) != 0) continue;
            dup = list[k].rssi > list[i].rssi || (list[k].rssi == list[i].rssi && k < i);
        }
        if (dup) continue;
        list[shown++] = list[i];
    }
    for (int i = 1; i < shown; i++) {
        struct wifi_bss t = list[i];
        int k = i;
        while (k > 0 && list[k - 1].rssi < t.rssi) {
            list[k] = list[k - 1];
            k--;
        }
        list[k] = t;
    }
    if (shown == 0) kprintf("No encontre ninguna red.\n");
    for (int i = 0; i < shown; i++) {
        struct wifi_bss *b = &list[i];
        const char *sec = b->security == WIFI_WPA2 ? "WPA2" : b->security == WIFI_OPEN ? "abierta" : "no compatible";
        kprintf("  %s %s  ", bars(b->rssi), sec);
        print_ssid(b->ssid, b->ssid_len);
        if (find_saved(b->ssid, b->ssid_len, NULL)) kprintf("  (guardada)");
        kprintf("\n");
    }
    if (hidden > 0) kprintf("Y %d red(es) oculta(s), que no dicen su nombre.\n", hidden);
    if (shown > 0) kprintf("Las redes abiertas no tienen contrasena: cualquiera cerca puede ver lo que mandes sin https.\n");
}

/* Conecta y espera el resultado (como mucho 30 s). */
static enum wifi_result connect_wait(struct wifi *w, const uint8_t *ssid, size_t len, const uint8_t *pmk) {
    wifi_connect_pmk(w, ssid, len, pmk);
    for (int t = 0; t < 300; t++) {
        thread_sleep_ms(100);
        enum wifi_result res;
        enum wifi_state st = wifi_state(w, &res);
        if (st == WIFI_CONNECTED) return WIFI_OK;
        if (st == WIFI_IDLE && res != WIFI_OK) return res;
    }
    wifi_disconnect(w);
    return WIFI_ERR_TIMEOUT;
}

/* Pide la contraseña y calcula la clave. false si no sirve. */
static bool ask_key(const uint8_t *ssid, size_t len, uint8_t pmk[32]) {
    char pass[80];
    kprintf("Contrasena de ");
    print_ssid(ssid, len);
    kprintf(": ");
    users_read_line(pass, sizeof(pass), true);
    size_t n = 0;
    while (pass[n] != '\0') n++;
    bool ok = n >= 8 && n <= 63 && wpa_pmk(pass, n, ssid, len, pmk);
    crypto_wipe(pass, sizeof(pass));
    if (!ok) kprintf("La contrasena de una red WPA2 tiene de 8 a 63 letras (sin acentos ni ñ).\n");
    return ok;
}

static void cmd_connect(int idx, struct wifi *w, struct wifi_bss *list, const uint8_t *ssid, size_t len) {
    struct wifi_bss b;
    uint64_t recent = timer_ticks() > 60 * TIMER_HZ ? timer_ticks() - 50 * TIMER_HZ : 0;
    if (!find_bss(w, list, recent, ssid, len, &b)) {
        uint64_t start = timer_ticks();
        kprintf("Buscando ");
        print_ssid(ssid, len);
        kprintf("...\n");
        if (!wifi_start_scan(w)) {
            wifi_disconnect(w);   /* Conectada a otra red: hay que soltarla para buscar. */
            for (int t = 0; t < 20 && !wifi_start_scan(w); t++) thread_sleep_ms(100);
        }
        wait_scan(w);
        if (!find_bss(w, list, start, ssid, len, &b)) {
            kprintf("No encontre esa red. Revisa el nombre (mayusculas incluidas) con 'wifi buscar'.\n");
            set_after(idx, P_WAIT, 30 * TIMER_HZ, false);
            return;
        }
    }
    if (b.security == WIFI_UNSUPPORTED) {
        kprintf("No puedo entrar: %s.\n", wifi_result_text(WIFI_ERR_UNSUPPORTED));
        set_after(idx, P_WAIT, 30 * TIMER_HZ, false);
        return;
    }
    struct wifi_saved e = { 0 };
    memcpy(e.ssid, ssid, len);
    e.ssid_len = (uint8_t)len;
    e.open = b.security == WIFI_OPEN;
    bool from_saved = false;
    if (!e.open) {
        struct wifi_saved old;
        if (find_saved(ssid, len, &old) && !old.open) {
            memcpy(e.pmk, old.pmk, 32);
            from_saved = true;
        } else if (!ask_key(ssid, len, e.pmk)) {
            set_after(idx, P_WAIT, 30 * TIMER_HZ, false);
            crypto_wipe(&e, sizeof(e));
            return;
        }
        crypto_wipe(&old, sizeof(old));
    }
    kprintf("Conectando...\n");
    enum wifi_result r = connect_wait(w, ssid, len, e.open ? NULL : e.pmk);
    if (r == WIFI_ERR_PASSWORD && from_saved) {
        kprintf("La contrasena guardada ya no sirve.\n");
        if (ask_key(ssid, len, e.pmk)) {
            kprintf("Conectando...\n");
            r = connect_wait(w, ssid, len, e.pmk);
        }
    }
    if (r == WIFI_OK) {
        kprintf("Conectada a ");
        print_ssid(ssid, len);
        kprintf(". Escribe 'red' para ver la direccion IP.\n");
        if (put_saved(&e)) kprintf("La guarde: MONE se conectara sola a esta red.\n");
        else kprintf("(No la pude guardar: no hay disco donde escribir.)\n");
        set_after(idx, P_CONNECTED, 0, false);
    } else {
        kprintf("No pude conectarme: %s.\n", wifi_result_text(r));
        set_after(idx, P_WAIT, (r == WIFI_ERR_PASSWORD ? 300 : 30) * TIMER_HZ, false);
    }
    crypto_wipe(&e, sizeof(e));
}

static void cmd_saved(void) {
    uint64_t f = spin_lock(&saved_lock);
    int n = nsaved;
    struct { uint8_t s[32]; uint8_t len; bool open; } names[WIFI_SAVED_MAX];
    for (int i = 0; i < n; i++) {
        memcpy(names[i].s, saved[i].ssid, 32);
        names[i].len = saved[i].ssid_len;
        names[i].open = saved[i].open;
    }
    spin_unlock(&saved_lock, f);
    if (n == 0) {
        kprintf("No hay redes guardadas.\n");
        return;
    }
    kprintf("Redes guardadas (MONE se conecta sola a ellas):\n");
    for (int i = 0; i < n; i++) {
        kprintf("  ");
        print_ssid(names[i].s, names[i].len);
        kprintf(names[i].open ? "  (abierta)\n" : "\n");
    }
}

static bool word_is(const char *s, const char *a, const char *b) {
    for (const char *w = a; ; w = b) {
        int i = 0;
        while (w[i] != '\0' && s[i] == w[i]) i++;
        if (w[i] == '\0' && s[i] == '\0') return true;
        if (w == b) return false;
    }
}

/* El nombre de la red es el resto de la línea; puede ir entre comillas. */
static size_t ssid_arg(char *s, const uint8_t **out) {
    while (*s == ' ') s++;
    size_t n = 0;
    while (s[n] != '\0') n++;
    while (n > 0 && s[n - 1] == ' ') n--;
    if (n >= 2 && s[0] == '"' && s[n - 1] == '"') {
        s++;
        n -= 2;
    }
    *out = (const uint8_t *)s;
    return n;
}

void wifi_cmd(char *args) {
    while (*args == ' ') args++;
    char *verb = args;
    while (*args != '\0' && *args != ' ') args++;
    if (*args != '\0') *args++ = '\0';

    if (verb[0] == '\0') {
        cmd_status();
        return;
    }
    bool scan = word_is(verb, "buscar", "scan");
    bool connect = word_is(verb, "conectar", "connect");
    bool disconnect = word_is(verb, "desconectar", "disconnect");
    bool list = word_is(verb, "guardadas", "saved");
    bool forget = word_is(verb, "olvidar", "forget");
    if (!scan && !connect && !disconnect && !list && !forget) {
        kprintf("Uso: wifi [buscar | conectar <red> | desconectar | guardadas | olvidar <red>]\n");
        return;
    }
    if (list) {
        cmd_saved();
        return;
    }
    const uint8_t *ssid = NULL;
    size_t len = 0;
    if (connect || forget) {
        len = ssid_arg(args, &ssid);
        if (len == 0 || len > WIFI_SSID_MAX) {
            kprintf("Escribe el nombre de la red (de 1 a 32 letras), por ejemplo: wifi %s Casa\n", verb);
            return;
        }
    }
    if (forget) {
        if (!users_console()->admin) {
            kprintf("Solo un administrador puede olvidar una red.\n");
            return;
        }
        if (!forget_saved(ssid, len)) {
            kprintf("Esa red no estaba guardada.\n");
            return;
        }
        kprintf("Olvide ");
        print_ssid(ssid, len);
        kprintf(".\n");
        for (int i = 0; i < wifi_count() && i < MAX_CARDS; i++) {
            struct wifi_bss b;
            struct wifi *w = wifi_get(i);
            if (wifi_current(w, &b) && b.ssid_len == len && memcmp(b.ssid, ssid, len) == 0) {
                wifi_disconnect(w);
                kprintf("Y me desconecte de ella.\n");
            }
        }
        return;
    }
    if (wifi_count() == 0) {
        kprintf("No hay ninguna tarjeta wifi que MONE sepa manejar.\n");
        return;
    }
    /* Por ahora los comandos usan la primera tarjeta. */
    struct wifi *w = wifi_get(0);
    if (disconnect) {
        set_busy(0, true);
        wifi_disconnect(w);
        set_after(0, P_WAIT, 0, true);
        kprintf("Desconectada. MONE no se conectara sola hasta que escribas 'wifi conectar'.\n");
        return;
    }
    struct wifi_bss *buf = kmalloc(WIFI_MAX_BSS * sizeof(struct wifi_bss));
    if (buf == NULL) {
        kprintf("No hay memoria.\n");
        return;
    }
    set_busy(0, true);
    if (scan) {
        cmd_scan(w, buf);
        uint64_t f = spin_lock(&auto_lock);
        autos[0].busy = false;
        spin_unlock(&auto_lock, f);
    } else {
        cmd_connect(0, w, buf, ssid, len);
    }
    kfree(buf);
}
