/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* ws2_32.dll de MONE (Winsock 2): la red para los programas de Windows.
 * Cada función pide al kernel lo que necesita con las llamadas MNET_* (ver
 * kernel/src/monenet.h); el kernel hace el trabajo con su propia pila de
 * red y revisa todo lo que llega del programa.
 *
 * Por ahora: TCP de salida (connect, send, recv, select, shutdown), UDP
 * (sendto, recvfrom; cada socket recibe en un puerto al azar) y nombres
 * (getaddrinfo, gethostbyname). Además, MoneSocketTls (propia de MONE)
 * pide al kernel que cifre un socket TCP con TLS 1.3: así lo usan
 * winhttp.dll y wininet.dll para HTTPS. Sin IPv6 y sin servidores (bind a un
 * puerto fijo, listen y accept): MONE todavía no deja que los programas
 * escuchen conexiones de fuera. */
#define WINSOCK_API_LINKAGE
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "monenet.h"
#include "minic.h"

/* mone_net(código, petición): syscall 0x7f00 con rdx = código y r8 = arg. */
int32_t mone_net(uint32_t code, struct mnet_req *req);
__asm__(".text\n"
        ".globl mone_net\n"
        "mone_net:\n"
        "    movq %rdx, %r8\n"
        "    movl %ecx, %edx\n"
        "    movl $0x7f00, %eax\n"
        "    syscall\n"
        "    ret\n");

#define SOCK_BASE 0x10000

static struct {
    BOOL used, nonblock, connected, shut_recv, udp;
    DWORD rcv_timeout, snd_timeout;   /* ms; 0 = sin límite */
    int error;                        /* SO_ERROR */
    ULONG ip;                         /* Con quién está conectado. */
    USHORT port;
} socks[MNET_MAX_SOCKETS + 1];

static CRITICAL_SECTION lock;

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) InitializeCriticalSection(&lock);
    return TRUE;
}

static int map_error(int32_t e) {
    switch (e) {
    case MNET_ENONET:      return WSAENETUNREACH;
    case MNET_ENOTFOUND:   return WSAHOST_NOT_FOUND;
    case MNET_ETIMEOUT:    return WSAETIMEDOUT;
    case MNET_EBADNAME:    return WSAHOST_NOT_FOUND;
    case MNET_EREFUSED:    return WSAECONNREFUSED;
    case MNET_ERESET:      return WSAECONNRESET;
    case MNET_ENOMEM:      return WSAENOBUFS;
    case MNET_ECLOSED:     return WSAECONNABORTED;
    case MNET_EBADF:       return WSAENOTSOCK;
    case MNET_EWOULDBLOCK: return WSAEWOULDBLOCK;
    case MNET_EINVAL:      return WSAEINVAL;
    case MNET_EDENIED:     return WSAEACCES;
    case MNET_ENOTCONN:    return WSAENOTCONN;
    case MNET_EISCONN:     return WSAEISCONN;
    case MNET_ETOOMANY:    return WSAEMFILE;
    case MNET_EPROTO:      return WSAEPROTONOSUPPORT;
    case MNET_EINTR:       return WSAEINTR;
    case MNET_EFAULT:      return WSAEFAULT;
    case MNET_EMSGSIZE:    return WSAEMSGSIZE;
    default:               return WSAEINVAL;
    }
}

static int fail(int wsa) {
    SetLastError((DWORD)wsa);
    return SOCKET_ERROR;
}

/* SOCKET -> número del kernel (1..MNET_MAX_SOCKETS), o 0 si no es nuestro. */
static uint32_t sock_id(SOCKET s) {
    if (s < SOCK_BASE + 1 || s > SOCK_BASE + MNET_MAX_SOCKETS) return 0;
    uint32_t id = (uint32_t)(s - SOCK_BASE);
    return socks[id].used ? id : 0;
}

static void zero(void *p, size_t n) {
    unsigned char *c = p;
    while (n--) *c++ = 0;
}

/* ---- Inicio ---- */

int WSAAPI WSAStartup(WORD version, LPWSADATA data) {
    if (data == NULL) return WSAEFAULT;
    if (LOBYTE(version) < 1) return WSAVERNOTSUPPORTED;
    zero(data, sizeof(*data));
    data->wVersion = LOBYTE(version) >= 2 ? MAKEWORD(2, 2) : version;
    data->wHighVersion = MAKEWORD(2, 2);
    const char *d = "MONE Winsock 2.2";
    for (int i = 0; d[i]; i++) data->szDescription[i] = d[i];
    const char *st = "Lista";
    for (int i = 0; st[i]; i++) data->szSystemStatus[i] = st[i];
    data->iMaxSockets = MNET_MAX_SOCKETS;
    data->iMaxUdpDg = 0;
    return 0;
}

int WSAAPI WSACleanup(void) { return 0; }
int WSAAPI WSAGetLastError(void) { return (int)GetLastError(); }
void WSAAPI WSASetLastError(int e) { SetLastError((DWORD)e); }

/* ---- Bytes en el orden de la red ---- */

u_short WSAAPI htons(u_short v) { return (u_short)((v << 8) | (v >> 8)); }
u_short WSAAPI ntohs(u_short v) { return htons(v); }
u_long WSAAPI htonl(u_long v) {
    return ((v & 0xff) << 24) | ((v & 0xff00) << 8) | ((v >> 8) & 0xff00) | (v >> 24);
}
u_long WSAAPI ntohl(u_long v) { return htonl(v); }

/* ---- Direcciones escritas ---- */

static BOOL parse_ipv4(const char *s, ULONG *out) {
    ULONG ip = 0;
    for (int part = 0; part < 4; part++) {
        if (*s < '0' || *s > '9') return FALSE;
        unsigned v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (unsigned)(*s++ - '0');
            if (++digits > 3 || v > 255) return FALSE;
        }
        ip = (ip << 8) | v;
        if (part < 3) {
            if (*s++ != '.') return FALSE;
        }
    }
    if (*s != '\0') return FALSE;
    *out = ip;
    return TRUE;
}

static int format_ipv4(ULONG ip, char *out) {
    int n = 0;
    for (int i = 3; i >= 0; i--) {
        unsigned v = (ip >> (i * 8)) & 0xff;
        if (v >= 100) out[n++] = (char)('0' + v / 100);
        if (v >= 10) out[n++] = (char)('0' + (v / 10) % 10);
        out[n++] = (char)('0' + v % 10);
        if (i) out[n++] = '.';
    }
    out[n] = '\0';
    return n;
}

unsigned long WSAAPI inet_addr(const char *cp) {
    ULONG ip;
    if (cp == NULL || !parse_ipv4(cp, &ip)) return INADDR_NONE;
    return htonl(ip);
}

char *WSAAPI inet_ntoa(struct in_addr in) {
    static char buf[16];
    format_ipv4(ntohl(in.S_un.S_addr), buf);
    return buf;
}

INT WSAAPI InetPtonA(INT family, PCSTR s, PVOID out) {
    if (family != AF_INET) {
        SetLastError(WSAEAFNOSUPPORT);
        return -1;
    }
    ULONG ip;
    if (s == NULL || out == NULL || !parse_ipv4(s, &ip)) return 0;
    ((struct in_addr *)out)->S_un.S_addr = htonl(ip);
    return 1;
}

PCSTR WSAAPI InetNtopA(INT family, const VOID *addr, PSTR buf, size_t size) {
    if (family != AF_INET || addr == NULL || buf == NULL) {
        SetLastError(family != AF_INET ? WSAEAFNOSUPPORT : WSAEFAULT);
        return NULL;
    }
    char tmp[16];
    int n = format_ipv4(ntohl(((const struct in_addr *)addr)->S_un.S_addr), tmp);
    if ((size_t)n + 1 > size) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    for (int i = 0; i <= n; i++) buf[i] = tmp[i];
    return buf;
}

/* ---- Nombres ---- */

static int resolve(const char *name, ULONG *ip) {
    if (parse_ipv4(name, ip)) return 0;
    struct mnet_req r;
    zero(&r, sizeof(r));
    int len = 0;
    while (name[len]) len++;
    r.buf = (uint64_t)(uintptr_t)name;
    r.len = (uint32_t)len;
    int32_t e = mone_net(MNET_RESOLVE, &r);
    if (e < 0) return e;
    *ip = r.ip;
    return 0;
}

static int resolve_error(int32_t e) {
    if (e == MNET_ENOTFOUND || e == MNET_EBADNAME) return WSAHOST_NOT_FOUND;
    if (e == MNET_ETIMEOUT) return WSATRY_AGAIN;
    return map_error(e);
}

struct hostent *WSAAPI gethostbyname(const char *name) {
    static struct hostent h;
    static char hname[256];
    static ULONG addr;
    static char *addrs[2];
    static char *aliases[1];
    ULONG ip;
    if (name == NULL) {
        SetLastError(WSAEFAULT);
        return NULL;
    }
    int e = resolve(name, &ip);
    if (e < 0) {
        SetLastError((DWORD)resolve_error(e));
        return NULL;
    }
    int i = 0;
    for (; name[i] && i < 255; i++) hname[i] = name[i];
    hname[i] = '\0';
    addr = htonl(ip);
    addrs[0] = (char *)&addr;
    addrs[1] = NULL;
    aliases[0] = NULL;
    h.h_name = hname;
    h.h_aliases = aliases;
    h.h_addrtype = AF_INET;
    h.h_length = 4;
    h.h_addr_list = addrs;
    return &h;
}

int WSAAPI gethostname(char *name, int len) {
    const char *n = "mone";
    if (name == NULL || len < 5) return fail(WSAEFAULT);
    for (int i = 0; i < 5; i++) name[i] = n[i];
    return 0;
}

static int service_port(const char *s, USHORT *port) {
    if (s == NULL) { *port = 0; return 0; }
    unsigned v = 0;
    int digits = 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') { digits = -1; break; }
        v = v * 10 + (unsigned)(*p - '0');
        if (++digits > 5 || v > 65535) return WSATYPE_NOT_FOUND;
    }
    if (digits > 0) { *port = (USHORT)v; return 0; }
    static const struct { const char *name; USHORT port; } known[] = {
        { "http", 80 }, { "https", 443 }, { "ftp", 21 }, { "smtp", 25 }, { "pop3", 110 },
        { "imap", 143 }, { "domain", 53 }, { "telnet", 23 }, { "ssh", 22 },
    };
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        const char *a = s, *b = known[i].name;
        while (*a && (*a | 0x20) == *b) { a++; b++; }
        if (*a == '\0' && *b == '\0') { *port = known[i].port; return 0; }
    }
    return WSATYPE_NOT_FOUND;
}

/* Una sola respuesta: addrinfo y su sockaddr_in en el mismo bloque. */
struct ai_block {
    ADDRINFOA ai;
    struct sockaddr_in sa;
};

static int build_addrinfo(const char *node, const char *service, const ADDRINFOA *hints, ULONG *ip_out,
                          USHORT *port_out, int *socktype, int *protocol) {
    if (hints != NULL && hints->ai_family != AF_UNSPEC && hints->ai_family != AF_INET) return WSAEAFNOSUPPORT;
    if (node == NULL && service == NULL) return WSAHOST_NOT_FOUND;
    int e = service_port(service, port_out);
    if (e) return e;
    ULONG ip;
    if (node == NULL) {
        ip = hints != NULL && (hints->ai_flags & AI_PASSIVE) ? 0 : 0x7f000001;
    } else if (hints != NULL && (hints->ai_flags & AI_NUMERICHOST)) {
        if (!parse_ipv4(node, &ip)) return WSAHOST_NOT_FOUND;
    } else {
        int r = resolve(node, &ip);
        if (r < 0) return resolve_error(r);
    }
    *ip_out = ip;
    *socktype = hints != NULL && hints->ai_socktype ? hints->ai_socktype : SOCK_STREAM;
    *protocol = hints != NULL && hints->ai_protocol ? hints->ai_protocol
              : (*socktype == SOCK_DGRAM ? IPPROTO_UDP : IPPROTO_TCP);
    return 0;
}

INT WSAAPI getaddrinfo(PCSTR node, PCSTR service, const ADDRINFOA *hints, PADDRINFOA *res) {
    if (res == NULL) return WSAEFAULT;
    *res = NULL;
    ULONG ip;
    USHORT port;
    int socktype, protocol;
    int e = build_addrinfo(node, service, hints, &ip, &port, &socktype, &protocol);
    if (e) {
        SetLastError((DWORD)e);
        return e;
    }
    struct ai_block *b = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*b));
    if (b == NULL) return WSA_NOT_ENOUGH_MEMORY;
    b->sa.sin_family = AF_INET;
    b->sa.sin_port = htons(port);
    b->sa.sin_addr.S_un.S_addr = htonl(ip);
    b->ai.ai_family = AF_INET;
    b->ai.ai_socktype = socktype;
    b->ai.ai_protocol = protocol;
    b->ai.ai_addrlen = sizeof(b->sa);
    b->ai.ai_addr = (struct sockaddr *)&b->sa;
    *res = &b->ai;
    return 0;
}

VOID WSAAPI freeaddrinfo(PADDRINFOA ai) {
    if (ai != NULL) HeapFree(GetProcessHeap(), 0, ai);
}

struct ai_block_w {
    ADDRINFOW ai;
    struct sockaddr_in sa;
};

static BOOL to_ascii(PCWSTR w, char *out, int size) {
    int i = 0;
    for (; w[i]; i++) {
        if (w[i] > 0x7e || i + 1 >= size) return FALSE;   /* Nombres con acentos (IDN): todavía no. */
        out[i] = (char)w[i];
    }
    out[i] = '\0';
    return TRUE;
}

INT WSAAPI GetAddrInfoW(PCWSTR node, PCWSTR service, const ADDRINFOW *hints, PADDRINFOW *res) {
    if (res == NULL) return WSAEFAULT;
    *res = NULL;
    char n[256], s[32];
    if ((node && !to_ascii(node, n, sizeof(n))) || (service && !to_ascii(service, s, sizeof(s)))) {
        SetLastError(WSAHOST_NOT_FOUND);
        return WSAHOST_NOT_FOUND;
    }
    ADDRINFOA ha;
    zero(&ha, sizeof(ha));
    if (hints) {
        ha.ai_flags = hints->ai_flags;
        ha.ai_family = hints->ai_family;
        ha.ai_socktype = hints->ai_socktype;
        ha.ai_protocol = hints->ai_protocol;
    }
    ULONG ip;
    USHORT port;
    int socktype, protocol;
    int e = build_addrinfo(node ? n : NULL, service ? s : NULL, hints ? &ha : NULL, &ip, &port, &socktype, &protocol);
    if (e) {
        SetLastError((DWORD)e);
        return e;
    }
    struct ai_block_w *b = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*b));
    if (b == NULL) return WSA_NOT_ENOUGH_MEMORY;
    b->sa.sin_family = AF_INET;
    b->sa.sin_port = htons(port);
    b->sa.sin_addr.S_un.S_addr = htonl(ip);
    b->ai.ai_family = AF_INET;
    b->ai.ai_socktype = socktype;
    b->ai.ai_protocol = protocol;
    b->ai.ai_addrlen = sizeof(b->sa);
    b->ai.ai_addr = (struct sockaddr *)&b->sa;
    *res = &b->ai;
    return 0;
}

VOID WSAAPI FreeAddrInfoW(PADDRINFOW ai) {
    if (ai != NULL) HeapFree(GetProcessHeap(), 0, ai);
}

/* ---- Sockets ---- */

SOCKET WSAAPI socket(int af, int type, int protocol) {
    if (af != AF_INET) {
        SetLastError(WSAEAFNOSUPPORT);
        return INVALID_SOCKET;
    }
    BOOL udp = type == SOCK_DGRAM;
    if ((type != SOCK_STREAM && type != SOCK_DGRAM)
     || (protocol != 0 && protocol != (udp ? IPPROTO_UDP : IPPROTO_TCP))) {
        SetLastError(WSAEPROTONOSUPPORT);   /* Sin sockets "raw": ni ping ni paquetes a mano. */
        return INVALID_SOCKET;
    }
    struct mnet_req r;
    zero(&r, sizeof(r));
    r.type = udp ? 2 : 1;
    int32_t id = mone_net(MNET_SOCKET, &r);
    if (id <= 0) {
        SetLastError((DWORD)map_error(id));
        return INVALID_SOCKET;
    }
    EnterCriticalSection(&lock);
    zero(&socks[id], sizeof(socks[id]));
    socks[id].used = TRUE;
    socks[id].udp = udp;
    LeaveCriticalSection(&lock);
    return SOCK_BASE + (SOCKET)id;
}

SOCKET WSAAPI WSASocketA(int af, int type, int protocol, LPWSAPROTOCOL_INFOA info, GROUP g, DWORD flags) {
    (void)info; (void)g; (void)flags;
    return socket(af, type, protocol);
}

SOCKET WSAAPI WSASocketW(int af, int type, int protocol, LPWSAPROTOCOL_INFOW info, GROUP g, DWORD flags) {
    (void)info; (void)g; (void)flags;
    return socket(af, type, protocol);
}

int WSAAPI closesocket(SOCKET s) {
    uint32_t id = sock_id(s);
    if (id == 0) return fail(WSAENOTSOCK);
    struct mnet_req r;
    zero(&r, sizeof(r));
    r.id = id;
    mone_net(MNET_CLOSE, &r);
    EnterCriticalSection(&lock);
    socks[id].used = FALSE;
    LeaveCriticalSection(&lock);
    return 0;
}

int WSAAPI bind(SOCKET s, const struct sockaddr *name, int namelen) {
    if (sock_id(s) == 0) return fail(WSAENOTSOCK);
    if (name == NULL || namelen < (int)sizeof(struct sockaddr_in)) return fail(WSAEFAULT);
    const struct sockaddr_in *sa = (const struct sockaddr_in *)name;
    /* Elegir un puerto propio todavía no: solo se acepta "cualquiera". */
    if (sa->sin_family != AF_INET) return fail(WSAEAFNOSUPPORT);
    if (sa->sin_port != 0) return fail(WSAEACCES);
    return 0;
}

int WSAAPI listen(SOCKET s, int backlog) {
    (void)backlog;
    if (sock_id(s) == 0) return fail(WSAENOTSOCK);
    return fail(WSAEOPNOTSUPP);   /* MONE no deja escuchar conexiones de fuera (todavía). */
}

SOCKET WSAAPI accept(SOCKET s, struct sockaddr *addr, int *addrlen) {
    (void)addr; (void)addrlen;
    SetLastError(sock_id(s) == 0 ? WSAENOTSOCK : WSAEOPNOTSUPP);
    return INVALID_SOCKET;
}

int WSAAPI connect(SOCKET s, const struct sockaddr *name, int namelen) {
    uint32_t id = sock_id(s);
    if (id == 0) return fail(WSAENOTSOCK);
    if (name == NULL || namelen < (int)sizeof(struct sockaddr_in)) return fail(WSAEFAULT);
    const struct sockaddr_in *sa = (const struct sockaddr_in *)name;
    if (socks[id].udp && sa->sin_family == AF_UNSPEC) {
        /* UDP: connect con AF_UNSPEC deshace la conexión. */
        struct mnet_req r;
        zero(&r, sizeof(r));
        r.id = id;
        int32_t e = mone_net(MNET_CONNECT, &r);
        if (e < 0) return fail(map_error(e));
        socks[id].connected = FALSE;
        return 0;
    }
    if (sa->sin_family != AF_INET) return fail(WSAEAFNOSUPPORT);
    struct mnet_req r;
    zero(&r, sizeof(r));
    r.id = id;
    r.ip = ntohl(sa->sin_addr.S_un.S_addr);
    r.port = ntohs(sa->sin_port);
    r.timeout_ms = 21000;   /* Como Windows: unos 21 segundos. */
    r.flags = socks[id].nonblock ? MNET_NONBLOCK : 0;
    socks[id].ip = r.ip;
    socks[id].port = r.port;
    int32_t e = mone_net(MNET_CONNECT, &r);
    if (e < 0) {
        int wsa = map_error(e);
        if (wsa != WSAEWOULDBLOCK) socks[id].error = wsa;
        return fail(wsa);
    }
    socks[id].connected = TRUE;
    socks[id].error = 0;
    return 0;
}

int WSAAPI send(SOCKET s, const char *buf, int len, int flags) {
    (void)flags;
    uint32_t id = sock_id(s);
    if (id == 0) return fail(WSAENOTSOCK);
    if (len < 0 || (buf == NULL && len > 0)) return fail(WSAEFAULT);
    struct mnet_req r;
    zero(&r, sizeof(r));
    r.id = id;
    r.buf = (uint64_t)(uintptr_t)buf;
    r.len = (uint32_t)len;
    r.flags = socks[id].nonblock ? MNET_NONBLOCK : 0;
    int32_t n = mone_net(MNET_SEND, &r);
    if (n < 0) return fail(map_error(n));
    return n;
}

int WSAAPI recv(SOCKET s, char *buf, int len, int flags) {
    uint32_t id = sock_id(s);
    if (id == 0) return fail(WSAENOTSOCK);
    if (len < 0 || (buf == NULL && len > 0)) return fail(WSAEFAULT);
    if (flags & MSG_PEEK) return fail(WSAEOPNOTSUPP);
    if (socks[id].shut_recv) return fail(WSAESHUTDOWN);
    struct mnet_req r;
    zero(&r, sizeof(r));
    r.id = id;
    r.buf = (uint64_t)(uintptr_t)buf;
    r.len = (uint32_t)len;
    r.timeout_ms = socks[id].rcv_timeout ? socks[id].rcv_timeout : MNET_FOREVER;
    r.flags = socks[id].nonblock ? MNET_NONBLOCK : 0;
    int32_t n = mone_net(MNET_RECV, &r);
    if (n < 0) return fail(map_error(n));
    return n;
}

int WSAAPI shutdown(SOCKET s, int how) {
    uint32_t id = sock_id(s);
    if (id == 0) return fail(WSAENOTSOCK);
    if (how == SD_RECEIVE || how == SD_BOTH) socks[id].shut_recv = TRUE;
    if (how == SD_SEND || how == SD_BOTH) {
        struct mnet_req r;
        zero(&r, sizeof(r));
        r.id = id;
        int32_t e = mone_net(MNET_SHUTDOWN, &r);
        if (e < 0) return fail(map_error(e));
    }
    return 0;
}

int WSAAPI ioctlsocket(SOCKET s, __LONG32 cmd, u_long *arg) {
    uint32_t id = sock_id(s);
    if (id == 0) return fail(WSAENOTSOCK);
    if (arg == NULL) return fail(WSAEFAULT);
    if (cmd == (__LONG32)FIONBIO) {
        socks[id].nonblock = *arg != 0;
        return 0;
    }
    if (cmd == (__LONG32)FIONREAD) {
        struct mnet_req r;
        zero(&r, sizeof(r));
        r.id = id;
        int32_t st = mone_net(MNET_POLL, &r);
        *arg = st > 0 && (st & MNET_POLL_READ) ? 1 : 0;   /* "Hay algo" (al menos 1 byte). */
        return 0;
    }
    return fail(WSAEINVAL);
}

int WSAAPI setsockopt(SOCKET s, int level, int name, const char *val, int len) {
    uint32_t id = sock_id(s);
    if (id == 0) return fail(WSAENOTSOCK);
    if (level == SOL_SOCKET && (name == SO_RCVTIMEO || name == SO_SNDTIMEO)) {
        if (val == NULL || len < (int)sizeof(DWORD)) return fail(WSAEFAULT);
        DWORD ms = *(const DWORD *)val;
        if (name == SO_RCVTIMEO) socks[id].rcv_timeout = ms; else socks[id].snd_timeout = ms;
    }
    /* TCP_NODELAY, SO_KEEPALIVE, SO_REUSEADDR, tamaños de búfer...: se aceptan sin más. */
    return 0;
}

int WSAAPI getsockopt(SOCKET s, int level, int name, char *val, int *len) {
    uint32_t id = sock_id(s);
    if (id == 0) return fail(WSAENOTSOCK);
    if (val == NULL || len == NULL || *len < (int)sizeof(int)) return fail(WSAEFAULT);
    int v = 0;
    if (level == SOL_SOCKET && name == SO_ERROR) {
        v = socks[id].error;
        socks[id].error = 0;
    } else if (level == SOL_SOCKET && name == SO_TYPE) {
        v = socks[id].udp ? SOCK_DGRAM : SOCK_STREAM;
    } else if (level == SOL_SOCKET && (name == SO_RCVBUF || name == SO_SNDBUF)) {
        v = name == SO_RCVBUF ? 65536 : 16384;
    } else if (level == SOL_SOCKET && name == SO_RCVTIMEO) {
        v = (int)socks[id].rcv_timeout;
    }
    *(int *)val = v;
    *len = sizeof(int);
    return 0;
}

int WSAAPI getpeername(SOCKET s, struct sockaddr *name, int *namelen) {
    uint32_t id = sock_id(s);
    if (id == 0) return fail(WSAENOTSOCK);
    if (!socks[id].connected) return fail(WSAENOTCONN);
    if (name == NULL || namelen == NULL || *namelen < (int)sizeof(struct sockaddr_in)) return fail(WSAEFAULT);
    struct sockaddr_in *sa = (struct sockaddr_in *)name;
    zero(sa, sizeof(*sa));
    sa->sin_family = AF_INET;
    sa->sin_port = htons(socks[id].port);
    sa->sin_addr.S_un.S_addr = htonl(socks[id].ip);
    *namelen = sizeof(*sa);
    return 0;
}

int WSAAPI getsockname(SOCKET s, struct sockaddr *name, int *namelen) {
    uint32_t id = sock_id(s);
    if (id == 0) return fail(WSAENOTSOCK);
    if (name == NULL || namelen == NULL || *namelen < (int)sizeof(struct sockaddr_in)) return fail(WSAEFAULT);
    struct mnet_req r;
    zero(&r, sizeof(r));
    r.id = id;
    struct sockaddr_in *sa = (struct sockaddr_in *)name;
    zero(sa, sizeof(*sa));
    sa->sin_family = AF_INET;
    if (mone_net(MNET_INFO, &r) == 0) {
        sa->sin_port = htons(r.local_port);
        sa->sin_addr.S_un.S_addr = htonl(r.local_ip);
    }
    *namelen = sizeof(*sa);
    return 0;
}

/* ---- select ---- */

int WSAAPI __WSAFDIsSet(SOCKET s, fd_set *set) {
    for (u_int i = 0; set != NULL && i < set->fd_count; i++) {
        if (set->fd_array[i] == s) return 1;
    }
    return 0;
}

/* Deja en el conjunto solo los sockets que cumplen; devuelve cuántos. */
static int filter(fd_set *set, int want, BOOL commit) {
    if (set == NULL) return 0;
    int ready = 0;
    u_int keep = 0;
    for (u_int i = 0; i < set->fd_count && i < FD_SETSIZE; i++) {
        uint32_t id = sock_id(set->fd_array[i]);
        BOOL ok = FALSE;
        if (id != 0) {
            struct mnet_req r;
            zero(&r, sizeof(r));
            r.id = id;
            int32_t st = mone_net(MNET_POLL, &r);
            if (st >= 0) {
                if (want == 0) ok = (st & MNET_POLL_READ) != 0;
                else if (want == 1) ok = (st & MNET_POLL_WRITE) != 0;
                else ok = (st & MNET_POLL_ERROR) != 0 && !socks[id].connected && !socks[id].udp;
                if (want == 1 && ok && !socks[id].connected && !socks[id].udp) socks[id].connected = TRUE;   /* connect sin esperar terminó. */
                if (want == 2 && ok) socks[id].error = WSAECONNREFUSED;
            }
        }
        if (ok) {
            ready++;
            if (commit) set->fd_array[keep++] = set->fd_array[i];
        }
    }
    if (commit) set->fd_count = keep;
    return ready;
}

int WSAAPI select(int nfds, fd_set *rd, fd_set *wr, fd_set *ex, const struct timeval *timeout) {
    (void)nfds;
    DWORD start = GetTickCount();
    DWORD limit = timeout == NULL ? INFINITE : (DWORD)(timeout->tv_sec * 1000 + timeout->tv_usec / 1000);
    for (;;) {
        int n = filter(rd, 0, FALSE) + filter(wr, 1, FALSE) + filter(ex, 2, FALSE);
        if (n > 0 || (limit != INFINITE && GetTickCount() - start >= limit)) {
            return filter(rd, 0, TRUE) + filter(wr, 1, TRUE) + filter(ex, 2, TRUE);
        }
        Sleep(10);
    }
}

/* ---- Lo que todavía no hay ---- */

int WSAAPI WSAIoctl(SOCKET s, DWORD code, LPVOID in, DWORD in_len, LPVOID out, DWORD out_len,
                    LPDWORD ret, LPWSAOVERLAPPED ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cb) {
    (void)s; (void)code; (void)in; (void)in_len; (void)out; (void)out_len; (void)ret; (void)ov; (void)cb;
    return fail(WSAEOPNOTSUPP);
}

int WSAAPI sendto(SOCKET s, const char *buf, int len, int flags, const struct sockaddr *to, int tolen) {
    uint32_t id = sock_id(s);
    if (id == 0) return fail(WSAENOTSOCK);
    if (!socks[id].udp || to == NULL || tolen == 0) return send(s, buf, len, flags);   /* TCP: como send. */
    if (len < 0 || (buf == NULL && len > 0)) return fail(WSAEFAULT);
    if (tolen < (int)sizeof(struct sockaddr_in)) return fail(WSAEFAULT);
    const struct sockaddr_in *sa = (const struct sockaddr_in *)to;
    if (sa->sin_family != AF_INET) return fail(WSAEAFNOSUPPORT);
    if (len > MNET_UDP_MAX) return fail(WSAEMSGSIZE);
    struct mnet_req r;
    zero(&r, sizeof(r));
    r.id = id;
    r.ip = ntohl(sa->sin_addr.S_un.S_addr);
    r.port = ntohs(sa->sin_port);
    if (r.port == 0) return fail(WSAEADDRNOTAVAIL);
    r.buf = (uint64_t)(uintptr_t)buf;
    r.len = (uint32_t)len;
    int32_t n = mone_net(MNET_SENDTO, &r);
    if (n < 0) return fail(map_error(n));
    return n;
}

int WSAAPI recvfrom(SOCKET s, char *buf, int len, int flags, struct sockaddr *from, int *fromlen) {
    uint32_t id = sock_id(s);
    if (id == 0) return fail(WSAENOTSOCK);
    if (!socks[id].udp) {
        int n = recv(s, buf, len, flags);
        if (n >= 0 && from != NULL && fromlen != NULL) getpeername(s, from, fromlen);
        return n;
    }
    if (len < 0 || (buf == NULL && len > 0)) return fail(WSAEFAULT);
    if (from != NULL && (fromlen == NULL || *fromlen < (int)sizeof(struct sockaddr_in))) return fail(WSAEFAULT);
    if (flags & MSG_PEEK) return fail(WSAEOPNOTSUPP);
    if (socks[id].shut_recv) return fail(WSAESHUTDOWN);
    struct mnet_req r;
    zero(&r, sizeof(r));
    r.id = id;
    r.buf = (uint64_t)(uintptr_t)buf;
    r.len = (uint32_t)len;
    r.timeout_ms = socks[id].rcv_timeout ? socks[id].rcv_timeout : MNET_FOREVER;
    r.flags = socks[id].nonblock ? MNET_NONBLOCK : 0;
    int32_t n = mone_net(MNET_RECVFROM, &r);
    if ((n >= 0 || n == MNET_EMSGSIZE) && from != NULL) {
        struct sockaddr_in *sa = (struct sockaddr_in *)from;
        zero(sa, sizeof(*sa));
        sa->sin_family = AF_INET;
        sa->sin_port = htons(r.port);
        sa->sin_addr.S_un.S_addr = htonl(r.ip);
        *fromlen = sizeof(*sa);
    }
    if (n < 0) return fail(map_error(n));
    return n;
}

/* ---- HTTPS (propia de MONE) ---- */

/* Cifra un socket TCP ya conectado con TLS 1.3 y revisa que el certificado
 * sea de "host" y lo firme una autoridad de confianza. Desde ahí send y recv
 * van cifrados. Devuelve 0, o el error MNET_* (y *cert_why = MNET_CERT_* si
 * el certificado no sirve). No hay forma de saltarse la revisión. */
int WSAAPI MoneSocketTls(SOCKET s, const char *host, DWORD *cert_why) {
    if (cert_why != NULL) *cert_why = 0;
    uint32_t id = sock_id(s);
    if (id == 0 || socks[id].udp) {
        SetLastError(WSAENOTSOCK);
        return MNET_EBADF;
    }
    if (host == NULL) {
        SetLastError(WSAEFAULT);
        return MNET_EFAULT;
    }
    struct mnet_req r;
    zero(&r, sizeof(r));
    r.id = id;
    r.buf = (uint64_t)(uintptr_t)host;
    r.len = (uint32_t)strlen(host);
    int32_t e = mone_net(MNET_TLS, &r);
    if (e == MNET_ECERT && cert_why != NULL) *cert_why = r.flags;
    if (e < 0) SetLastError(e == MNET_ECERT || e == MNET_ETLS || e == MNET_ETLSOLD ? WSAECONNABORTED : (DWORD)map_error(e));
    return e < 0 ? e : 0;
}
