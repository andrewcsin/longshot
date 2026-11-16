/* UPnP IGD mapping of one UDP port at the IPv4 default gateway (coop_upnp.h): SSDP to find the router, its description to find the
   WAN connection service, and three SOAP actions (GetExternalIPAddress, AddPortMapping, DeletePortMapping), as a bounded state
   machine on the stepping thread's clock, with sockets that never block it.

   Adapted from daurosk/oot-remake-multiplayer server/upnp.cpp at 866b2b86, used with the author's permission. That file has no notice of
   its own: it comes from his project, which is licensed under the GPL version 3 (its LICENSE file) and whose other files are marked
   GPL-3.0-or-later. Taken: the search targets, the order of preference of the WAN services, the shape of the SOAP requests, the
   handling of a chunked or length-counted reply, error 725 (only permanent leases) and 718 (the port is taken), the reading of
   the PC's own address from the connection, and the list of addresses that are not public. Translated to C and fitted to Longshot
   co-op's rules: the gateway is the only host this talks to, nothing blocks, the XML is scanned and never expanded. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "coop_upnp.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <ws2tcpip.h>
typedef SOCKET Sock;
#define SOCK_NONE INVALID_SOCKET
#define sock_close closesocket
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int Sock;
#define SOCK_NONE (-1)
#define sock_close close
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

void hos_log(const char *fmt, ...);

enum {
    HTTP_MAX = 65536,       /* a whole reply, head and body */
    HTTP_MS = 4000,         /* connect, request and reply of one exchange */
    TRIES = 3,              /* an exchange that timed out or failed is asked again twice */
    LOCATIONS = 3,
    LOCATION_MAX = 256,
    PENDING = 4,            /* external ports AddPortMapping was sent for that nothing has refused */
    PORT_TRIES = 3,         /* other external ports asked after error 718 */
    SEARCH_GAP_MS = 1000, SEARCH_UNICAST_MS = 2500, SEARCH_ALL_MS = 5000,
    XML_TOKENS = 20000, XML_DEPTH = 24
};
enum { U_SEARCH, U_DESC, U_ADDRESS, U_ADD, U_IDLE, U_DELETE, U_FAILED, U_DONE };
enum { H_IDLE, H_CONNECT, H_SEND, H_RECV };
enum { HP_PENDING, HP_DONE, HP_FAIL };

typedef struct {
    Sock s;
    int state;
    uint64_t deadline;
    uint8_t ip[4], local[4];
    uint16_t port;
    char out[2048];
    size_t out_n, out_at;
    char in[HTTP_MAX];
    size_t in_n, body_at, body_n;
    int status;
} Http;

struct CoopUpnp {
    CoopUpnpConfig cfg;
    uint8_t gw[4], local[4], external[4];
    CoopAddr to_gateway, to_group;
    CoopUdp *udp;
    int stage, mapped, renewing, started, saw_description, said_foreign, removed_all, fail, code;
    unsigned tries, max_tries, sends, port_tries, gen, nloc, iloc, npending;
    uint64_t due, began;
    char loc[LOCATIONS][LOCATION_MAX];
    uint8_t desc_ip[4];
    uint16_t desc_port, ext_port, mapped_port;   /* mapped_port: the external port of the last grant */
    char desc_path[256];
    CoopUpnpService svc;
    uint32_t lease, granted;   /* asked now (0 after error 725); held by the router (0: permanent) */
    uint16_t pending[PENDING];
    Http http;
};

/* ---- text */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int blank(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static int starts_nocase(const char *s, size_t n, const char *prefix) {
    const size_t m = strlen(prefix);
    if (n < m) return 0;
    for (size_t i = 0; i < m; i++)
        if (lower((unsigned char)s[i]) != lower((unsigned char)prefix[i])) return 0;
    return 1;
}
static int equals_nocase(const char *a, size_t n, const char *b) { return strlen(b) == n && starts_nocase(a, n, b); }
static int equals(const char *a, size_t n, const char *b) { return strlen(b) == n && !memcmp(a, b, n); }
static void trim(const char **s, size_t *n) {
    while (*n && blank((unsigned char)**s)) (*s)++, (*n)--;
    while (*n && blank((unsigned char)(*s)[*n - 1])) (*n)--;
}
static const char *find(const char *p, const char *end, const char *what) {
    const size_t m = strlen(what);
    for (; (size_t)(end - p) >= m; p++)
        if (!memcmp(p, what, m)) return p;
    return NULL;
}

static int ipv4_span(const char *s, size_t n, uint8_t ip[4]) {
    size_t i = 0;
    for (int part = 0; part < 4; part++) {
        unsigned v = 0, digits = 0;
        const size_t first = i;
        while (i < n && s[i] >= '0' && s[i] <= '9' && digits < 4) v = v * 10 + (unsigned)(s[i++] - '0'), digits++;
        if (!digits || digits > 3 || v > 255 || (digits > 1 && s[first] == '0')) return 0;   /* (no octal: 010 is no address) */
        ip[part] = (uint8_t)v;
        if (part < 3) {
            if (i >= n || s[i] != '.') return 0;
            i++;
        }
    }
    return i == n;
}
int coop_upnp_ipv4(const char *text, uint8_t ip[4]) {
    uint8_t out[4];
    if (!ipv4_span(text, strlen(text), out)) return 0;
    memcpy(ip, out, 4);
    return 1;
}

static int path_ok(const char *p, size_t n) {
    if (!n || n > 255 || p[0] != '/') return 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)p[i] <= 0x20 || (unsigned char)p[i] >= 0x7f || p[i] == '#') return 0;
    return 1;
}

int coop_upnp_url(const char *text, uint8_t ip[4], uint16_t *port, char *path, size_t cap) {
    size_t n = strlen(text);
    trim(&text, &n);
    if (n > 300 || !starts_nocase(text, n, "http://")) return 0;
    const char *a = text + 7, *end = text + n;
    const char *slash = memchr(a, '/', (size_t)(end - a));
    const char *auth_end = slash ? slash : end;
    const char *colon = memchr(a, ':', (size_t)(auth_end - a));
    uint8_t host[4];
    if (!ipv4_span(a, (size_t)((colon ? colon : auth_end) - a), host)) return 0;
    unsigned p = 80;
    if (colon) {
        const size_t digits = (size_t)(auth_end - colon - 1);
        if (!digits || digits > 5) return 0;
        p = 0;
        for (const char *d = colon + 1; d < auth_end; d++) {
            if (*d < '0' || *d > '9') return 0;
            p = p * 10 + (unsigned)(*d - '0');
        }
        if (!p || p > 65535) return 0;
    }
    const char *q = slash ? slash : "/";
    const size_t qn = slash ? (size_t)(end - slash) : 1;
    if (!path_ok(q, qn) || qn >= cap) return 0;
    memcpy(ip, host, 4);
    *port = (uint16_t)p;
    memcpy(path, q, qn);
    path[qn] = 0;
    return 1;
}

int coop_upnp_ssdp_location(const char *d, size_t n, char *out, size_t cap) {
    if (!cap || !(starts_nocase(d, n, "HTTP/1.1 200") || starts_nocase(d, n, "HTTP/1.0 200"))) return 0;
    const char *end = d + n, *line = memchr(d, '\n', n);
    while (line) {
        line++;
        const char *eol = memchr(line, '\n', (size_t)(end - line));
        const char *stop = eol ? eol : end;
        const char *colon = memchr(line, ':', (size_t)(stop - line));
        if (colon) {
            const char *name = line;
            size_t name_n = (size_t)(colon - line);
            trim(&name, &name_n);
            if (equals_nocase(name, name_n, "location")) {
                const char *v = colon + 1;
                size_t vn = (size_t)(stop - v);
                trim(&v, &vn);
                if (!vn || vn >= cap) return 0;
                for (size_t i = 0; i < vn; i++)
                    if ((unsigned char)v[i] <= 0x20 || (unsigned char)v[i] >= 0x7f) return 0;
                memcpy(out, v, vn);
                out[vn] = 0;
                return 1;
            }
        }
        line = eol;
    }
    return 0;
}

/* ---- HTTP replies */

static int hex_digit(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* The chunks from `start`: 1 and the joined length when the last chunk and its trailers are all there, 0 when more is needed,
   -1 when it is no chunked body. With move the chunks are joined in place (only once the scan has said they are whole). */
static int chunked_body(char *raw, size_t start, size_t n, int eof, int move, size_t *joined) {
    size_t at = start, out = start;
    for (;;) {
        size_t size = 0;
        int digits = 0;
        while (at < n && hex_digit((unsigned char)raw[at]) >= 0) {
            size = size * 16 + (size_t)hex_digit((unsigned char)raw[at++]);
            if (size > HTTP_MAX) return -1;
            digits++;
        }
        if (at >= n) return eof ? -1 : 0;
        if (!digits) return -1;
        const char *eol = memchr(raw + at, '\n', n - at);   /* (chunk extensions are not read) */
        if (!eol) return eof ? -1 : 0;
        at = (size_t)(eol - raw) + 1;
        if (!size) {
            for (;;) {   /* trailers up to the empty line */
                if (at + 1 < n && raw[at] == '\r' && raw[at + 1] == '\n') {
                    *joined = out - start;
                    return 1;
                }
                if (at >= n) return eof ? -1 : 0;
                eol = memchr(raw + at, '\n', n - at);
                if (!eol) return eof ? -1 : 0;
                at = (size_t)(eol - raw) + 1;
            }
        }
        if (n - at < size + 2) return eof ? -1 : 0;
        if (move) memmove(raw + out, raw + at, size);
        out += size;
        at += size + 2;
    }
}

int coop_upnp_reply(char *raw, size_t n, int eof, int *status, size_t *body_at, size_t *body_n) {
    if (n >= 5 && memcmp(raw, "HTTP/", 5)) return -1;
    if (n < 12) return eof ? -1 : 0;
    if (raw[5] != '1' || raw[6] != '.' || (raw[7] != '0' && raw[7] != '1') || raw[8] != ' ') return -1;
    int code = 0;
    for (int i = 9; i < 12; i++) {
        if (raw[i] < '0' || raw[i] > '9') return -1;
        code = code * 10 + (raw[i] - '0');
    }
    const char *blank_line = find(raw, raw + n, "\r\n\r\n");
    if (!blank_line) return eof || n >= HTTP_MAX ? -1 : 0;
    const size_t head = (size_t)(blank_line - raw), start = head + 4;
    long length = -1;
    int chunked = 0;
    const char *eol = memchr(raw, '\n', head);
    while (eol && (size_t)(eol - raw) < head) {
        const char *line = eol + 1;
        eol = memchr(line, '\n', head - (size_t)(line - raw));
        const char *stop = eol ? eol : raw + head;
        const char *colon = memchr(line, ':', (size_t)(stop - line));
        if (!colon) continue;
        const char *name = line, *value = colon + 1;
        size_t name_n = (size_t)(colon - line), value_n = (size_t)(stop - value);
        trim(&name, &name_n);
        trim(&value, &value_n);
        if (equals_nocase(name, name_n, "content-length")) {
            if (!value_n || value_n > 6) return -1;
            length = 0;
            for (size_t i = 0; i < value_n; i++) {
                if (value[i] < '0' || value[i] > '9') return -1;
                length = length * 10 + (value[i] - '0');
            }
            if (length > HTTP_MAX) return -1;
        } else if (equals_nocase(name, name_n, "transfer-encoding")) {
            if (starts_nocase(value, value_n, "chunked")) chunked = 1;
        }
    }
    size_t joined = 0;
    if (chunked) {
        const int r = chunked_body(raw, start, n, eof, 0, &joined);
        if (r <= 0) return r;
        chunked_body(raw, start, n, eof, 1, &joined);
    } else if (length >= 0) {
        if (n - start < (size_t)length) return eof ? -1 : 0;
        joined = (size_t)length;
    } else {
        if (!eof) return 0;
        joined = n - start;
    }
    *status = code;
    *body_at = start;
    *body_n = joined;
    return 1;
}

/* ---- XML: scanned, never expanded (a document type or any other declaration refuses the whole text) */

typedef struct { const char *p, *end; int depth; } Xml;
typedef struct { const char *name, *text; size_t name_n, text_n; } XmlTok;
enum { X_END, X_OPEN, X_CLOSE, X_EMPTY, X_TEXT, X_BAD };

static int xml_next(Xml *x, XmlTok *t) {
    for (;;) {
        if (x->p >= x->end) return X_END;
        if (*x->p != '<') {
            const char *q = memchr(x->p, '<', (size_t)(x->end - x->p));
            if (!q) q = x->end;
            t->text = x->p, t->text_n = (size_t)(q - x->p), x->p = q;
            return X_TEXT;
        }
        const size_t left = (size_t)(x->end - x->p);
        if (left >= 2 && x->p[1] == '?') {
            const char *q = find(x->p + 2, x->end, "?>");
            if (!q) return X_BAD;
            x->p = q + 2;
            continue;
        }
        if (left >= 4 && !memcmp(x->p, "<!--", 4)) {
            const char *q = find(x->p + 4, x->end, "-->");
            if (!q) return X_BAD;
            x->p = q + 3;
            continue;
        }
        if (left >= 9 && !memcmp(x->p, "<![CDATA[", 9)) {
            const char *q = find(x->p + 9, x->end, "]]>");
            if (!q) return X_BAD;
            t->text = x->p + 9, t->text_n = (size_t)(q - x->p - 9), x->p = q + 3;
            return X_TEXT;
        }
        if (left >= 2 && x->p[1] == '!') return X_BAD;
        const char *q = x->p + 1;
        const int closing = q < x->end && *q == '/';
        if (closing) q++;
        const char *name = q;
        while (q < x->end && !blank((unsigned char)*q) && *q != '>' && *q != '/') q++;
        size_t name_n = (size_t)(q - name);
        if (!name_n) return X_BAD;
        char quote = 0, before = 0;
        for (unsigned i = 0;; i++) {
            if (q >= x->end || i > 2048) return X_BAD;
            if (quote) {
                if (*q == quote) quote = 0;
            } else if (*q == '"' || *q == '\'') {
                quote = *q;
            } else if (*q == '>') {
                break;
            }
            before = *q++;
        }
        x->p = q + 1;
        for (size_t i = name_n; i > 0; i--)
            if (name[i - 1] == ':') {
                name += i, name_n -= i;
                break;
            }
        t->name = name, t->name_n = name_n;
        if (closing) {
            if (--x->depth < 0) return X_BAD;
            return X_CLOSE;
        }
        if (before == '/') return X_EMPTY;
        if (++x->depth > XML_DEPTH) return X_BAD;
        return X_OPEN;
    }
}

/* Text with the five predefined entities decoded, appended to out; 0 when it does not fit. */
static int xml_append(char *out, size_t *len, size_t cap, const char *s, size_t n) {
    static const struct { const char *entity; char c; } map[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '&')
            for (unsigned k = 0; k < sizeof map / sizeof map[0]; k++) {
                const size_t m = strlen(map[k].entity);
                if (n - i >= m && !memcmp(s + i, map[k].entity, m)) {
                    c = map[k].c, i += m - 1;
                    break;
                }
            }
        if (*len + 1 >= cap) return 0;
        out[(*len)++] = c;
    }
    return 1;
}
static int trimmed(char *out, size_t len) {
    size_t a = 0;
    while (a < len && blank((unsigned char)out[a])) a++;
    while (len > a && blank((unsigned char)out[len - 1])) len--;
    memmove(out, out + a, len - a);
    out[len - a] = 0;
    return (int)(len - a);
}

int coop_upnp_xml_text(const char *xml, size_t n, const char *name, char *out, size_t cap) {
    if (!cap) return -1;
    Xml x = {xml, xml + n, 0};
    XmlTok t;
    int at = 0;
    size_t len = 0;
    for (unsigned tokens = 0;; tokens++) {
        const int k = xml_next(&x, &t);
        if (k == X_END || k == X_BAD || tokens > XML_TOKENS) return -1;
        if (!at) {
            if (k == X_OPEN && equals(t.name, t.name_n, name)) at = x.depth;
            else if (k == X_EMPTY && equals(t.name, t.name_n, name)) {
                out[0] = 0;
                return 0;
            }
        } else if (k == X_TEXT) {
            if (!xml_append(out, &len, cap, t.text, t.text_n)) return -1;
        } else if (k == X_CLOSE && x.depth < at) {
            break;
        }
    }
    return trimmed(out, len);
}

int coop_upnp_fault(const char *body, size_t n) {
    char text[8];
    if (coop_upnp_xml_text(body, n, "errorCode", text, sizeof text) <= 0) return 0;
    int v = 0;
    for (const char *p = text; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        v = v * 10 + (*p - '0');
    }
    return v;
}

static int service_rank(const char *type) {
    if (!strcmp(type, "urn:schemas-upnp-org:service:WANIPConnection:2")) return 3;
    if (!strcmp(type, "urn:schemas-upnp-org:service:WANIPConnection:1")) return 2;
    if (!strcmp(type, "urn:schemas-upnp-org:service:WANPPPConnection:1")) return 1;
    return 0;
}

/* One <service>: its control URL as a path on the gateway, or 0. */
static int control_url(const char *url, const uint8_t gateway[4], uint16_t base_port, const char *base_path, CoopUpnpService *s) {
    if (starts_nocase(url, strlen(url), "http://")) {
        uint8_t ip[4];
        uint16_t port;
        if (!coop_upnp_url(url, ip, &port, s->path, sizeof s->path) || memcmp(ip, gateway, 4)) return 0;
        memcpy(s->ip, ip, 4);
        s->port = port;
        return 1;
    }
    memcpy(s->ip, gateway, 4);
    s->port = base_port;
    if (url[0] == '/') {
        if (!path_ok(url, strlen(url)) || strlen(url) >= sizeof s->path) return 0;
        strcpy(s->path, url);
        return 1;
    }
    const char *slash = strrchr(base_path, '/');   /* (relative to the description's directory) */
    const size_t dir = slash ? (size_t)(slash - base_path) + 1 : 1;
    if (!*url || dir + strlen(url) >= sizeof s->path) return 0;
    memcpy(s->path, slash ? base_path : "/", dir);
    strcpy(s->path + dir, url);
    return path_ok(s->path, strlen(s->path));
}

int coop_upnp_find_service(const char *xml, size_t n, const uint8_t gateway[4], uint16_t base_port, const char *base_path,
                           CoopUpnpService *out) {
    Xml x = {xml, xml + n, 0};
    XmlTok t;
    char type[96], url[300];
    size_t type_n = 0, url_n = 0;
    int in_service = 0, field = 0, bad = 0, best = 0;
    for (unsigned tokens = 0;; tokens++) {
        const int k = xml_next(&x, &t);
        if (k == X_END) break;
        if (k == X_BAD || tokens > XML_TOKENS) return 0;
        if (k == X_OPEN) {
            if (!in_service && equals(t.name, t.name_n, "service")) {
                in_service = x.depth, field = bad = 0, type_n = url_n = 0;
            } else if (in_service && x.depth == in_service + 1) {
                field = equals(t.name, t.name_n, "serviceType") ? 1 : equals(t.name, t.name_n, "controlURL") ? 2 : 0;
            }
        } else if (k == X_TEXT) {
            if (field == 1 && !xml_append(type, &type_n, sizeof type, t.text, t.text_n)) bad = 1;
            if (field == 2 && !xml_append(url, &url_n, sizeof url, t.text, t.text_n)) bad = 1;
        } else if (k == X_CLOSE) {
            if (field && x.depth == in_service) field = 0;
            if (in_service && x.depth + 1 == in_service) {   /* (the service ends) */
                in_service = 0;
                if (bad) continue;
                type[type_n] = url[url_n] = 0;
                trimmed(type, type_n), trimmed(url, url_n);
                const int rank = service_rank(type);
                CoopUpnpService s;
                memset(&s, 0, sizeof s);
                if (rank <= best || !url[0] || !control_url(url, gateway, base_port, base_path, &s)) continue;
                s.rank = rank;
                snprintf(s.type, sizeof s.type, "%s", type);
                *out = s;
                best = rank;
            }
        }
    }
    return best > 0;
}

/* ---- sockets */

#ifdef _WIN32
static int sock_nonblocking(Sock s) { u_long on = 1; return ioctlsocket(s, FIONBIO, &on) == 0; }
static int sock_in_progress(void) { const int e = WSAGetLastError(); return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
static int sock_again(void) { return WSAGetLastError() == WSAEWOULDBLOCK; }
static int sock_ready(Sock s, int write, uint32_t ms) {   /* (a refused connect shows as an exception: the caller reads SO_ERROR) */
    fd_set r, w, e;
    FD_ZERO(&r);
    FD_ZERO(&w);
    FD_ZERO(&e);
    if (write) {
        FD_SET(s, &w);
        FD_SET(s, &e);
    } else {
        FD_SET(s, &r);
    }
    struct timeval tv = {(long)(ms / 1000), (long)(ms % 1000) * 1000};
    return select(0, &r, &w, &e, &tv) > 0;
}
#else
static int sock_nonblocking(Sock s) { return fcntl(s, F_SETFL, O_NONBLOCK) == 0; }
static int sock_in_progress(void) { return errno == EINPROGRESS || errno == EINTR; }
static int sock_again(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
static int sock_ready(Sock s, int write, uint32_t ms) {
    struct pollfd pf = {s, (short)(write ? POLLOUT : POLLIN), 0};
    return poll(&pf, 1, (int)ms) > 0;
}
#endif

static void http_close(Http *h) {
    if (h->state != H_IDLE) sock_close(h->s);
    h->s = SOCK_NONE;
    h->state = H_IDLE;
}

/* h->out, h->ip and h->port are ready. 0 when the connection cannot even be begun. */
static int http_start(Http *h, uint64_t now) {
    h->in_n = h->out_at = 0;
    h->status = 0;
    h->s = socket(AF_INET, SOCK_STREAM, 0);
    if (h->s == SOCK_NONE) return 0;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(h->port);
    memcpy(&sa.sin_addr, h->ip, 4);
    if (!sock_nonblocking(h->s) || (connect(h->s, (struct sockaddr *)&sa, sizeof sa) != 0 && !sock_in_progress())) {
        sock_close(h->s);
        h->s = SOCK_NONE;
        return 0;
    }
    h->state = H_CONNECT;
    h->deadline = now + HTTP_MS;
    return 1;
}

/* Never blocks longer than wait_ms (0: not at all). */
static int http_poll(Http *h, uint64_t now, uint32_t wait_ms) {
    if (h->state == H_IDLE || now >= h->deadline) return HP_FAIL;
    if (h->state == H_CONNECT) {
        if (!sock_ready(h->s, 1, wait_ms)) return HP_PENDING;
        int err = 0;
        socklen_t len = sizeof err;
        if (getsockopt(h->s, SOL_SOCKET, SO_ERROR, (char *)&err, &len) || err) return HP_FAIL;
        struct sockaddr_in me;
        socklen_t ml = sizeof me;
        memset(h->local, 0, 4);
        if (!getsockname(h->s, (struct sockaddr *)&me, &ml) && me.sin_family == AF_INET) memcpy(h->local, &me.sin_addr, 4);
        h->state = H_SEND;
    }
    if (h->state == H_SEND) {
        while (h->out_at < h->out_n) {
            const int k = (int)send(h->s, h->out + h->out_at, (int)(h->out_n - h->out_at), MSG_NOSIGNAL);
            if (k < 0) return sock_again() ? HP_PENDING : HP_FAIL;
            h->out_at += (size_t)k;
        }
        h->state = H_RECV;
    }
    if (wait_ms) sock_ready(h->s, 0, wait_ms);
    for (unsigned i = 0; i < 64; i++) {
        if (h->in_n >= HTTP_MAX) return HP_FAIL;
        const int k = (int)recv(h->s, h->in + h->in_n, (int)(HTTP_MAX - h->in_n), 0);
        if (k < 0) return sock_again() ? HP_PENDING : HP_FAIL;
        h->in_n += (size_t)k;
        const int r = coop_upnp_reply(h->in, h->in_n, k == 0, &h->status, &h->body_at, &h->body_n);
        if (r > 0) return HP_DONE;
        if (r < 0 || k == 0) return HP_FAIL;
    }
    return HP_PENDING;
}

/* ---- the mapper */

static void say(const CoopUpnp *u, const char *fmt, ...) {
    char text[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    hos_log("coop: %s: %s", u->cfg.who, text);
}

CoopUpnp *coop_upnp_new(const CoopUpnpConfig *config) {
    static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    if (!config || memcmp(config->gateway.ip, mapped, 12) || !config->port) return NULL;
    CoopUpnp *u = calloc(1, sizeof *u);
    if (!u) return NULL;
    u->cfg = *config;
    if (!u->cfg.lease) u->cfg.lease = COOP_UPNP_LEASE;
    if (!u->cfg.who) u->cfg.who = "hosting";
    memcpy(u->gw, config->gateway.ip + 12, 4);
    u->to_gateway = config->gateway;
    memcpy(u->to_group.ip, mapped, 12);
    u->to_group.ip[12] = 239, u->to_group.ip[13] = 255, u->to_group.ip[14] = 255, u->to_group.ip[15] = 250;
    u->to_group.port = 1900;
    u->udp = coop_udp_open(0);   /* (which also brings Winsock up before the first TCP socket) */
    if (!u->udp) {
        free(u);
        return NULL;
    }
    u->http.s = SOCK_NONE;
    u->stage = U_SEARCH;
    u->removed_all = 1;
    u->max_tries = TRIES;
    u->lease = u->cfg.lease;
    u->ext_port = config->port;
    return u;
}

static void fail(CoopUpnp *u, int reason, int code) {
    http_close(&u->http);
    u->stage = U_FAILED;
    u->fail = reason, u->code = code;
}

static int soap(CoopUpnp *u, const char *action, const char *args) {
    Http *h = &u->http;
    char body[1024];
    const int bn = snprintf(body, sizeof body,
        "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:%s xmlns:u=\"%s\">%s</u:%s></s:Body></s:Envelope>\r\n",
        action, u->svc.type, args, action);
    if (bn <= 0 || (size_t)bn >= sizeof body) return 0;
    const int n = snprintf(h->out, sizeof h->out,
        "POST %s HTTP/1.1\r\nHost: %u.%u.%u.%u:%u\r\nUser-Agent: Longshot-coop UPnP/1.0\r\n"
        "Content-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"%s#%s\"\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
        u->svc.path, u->svc.ip[0], u->svc.ip[1], u->svc.ip[2], u->svc.ip[3], (unsigned)u->svc.port, u->svc.type, action, bn, body);
    if (n <= 0 || (size_t)n >= sizeof h->out) return 0;
    h->out_n = (size_t)n;
    memcpy(h->ip, u->svc.ip, 4);
    h->port = u->svc.port;
    return 1;
}

static void pending_add(CoopUpnp *u, uint16_t port) {
    for (unsigned i = 0; i < u->npending; i++)
        if (u->pending[i] == port) return;
    if (u->npending < PENDING) u->pending[u->npending++] = port;
}
static void pending_drop(CoopUpnp *u, uint16_t port) {
    for (unsigned i = 0; i < u->npending; i++)
        if (u->pending[i] == port) {
            memmove(u->pending + i, u->pending + i + 1, (u->npending - i - 1) * sizeof u->pending[0]);
            u->npending--;
            return;
        }
}

/* The request of the present stage; 0 when it cannot be made. */
static int begin(CoopUpnp *u, uint64_t now) {
    Http *h = &u->http;
    char args[640];
    int ok = 0;
    switch (u->stage) {
    case U_DESC:
        ok = snprintf(h->out, sizeof h->out, "GET %s HTTP/1.1\r\nHost: %u.%u.%u.%u:%u\r\nUser-Agent: Longshot-coop UPnP/1.0\r\n"
                      "Accept: text/xml\r\nConnection: close\r\n\r\n", u->desc_path, u->desc_ip[0], u->desc_ip[1], u->desc_ip[2],
                      u->desc_ip[3], (unsigned)u->desc_port) > 0;
        h->out_n = ok ? strlen(h->out) : 0;
        memcpy(h->ip, u->desc_ip, 4);
        h->port = u->desc_port;
        break;
    case U_ADDRESS:
        ok = soap(u, "GetExternalIPAddress", "");
        break;
    case U_ADD:
        if (!(u->local[0] | u->local[1] | u->local[2] | u->local[3])) return 0;
        snprintf(args, sizeof args,
            "<NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort><NewProtocol>UDP</NewProtocol>"
            "<NewInternalPort>%u</NewInternalPort><NewInternalClient>%u.%u.%u.%u</NewInternalClient><NewEnabled>1</NewEnabled>"
            "<NewPortMappingDescription>Longshot co-op</NewPortMappingDescription><NewLeaseDuration>%u</NewLeaseDuration>",
            (unsigned)u->ext_port, (unsigned)u->cfg.port, u->local[0], u->local[1], u->local[2], u->local[3], (unsigned)u->lease);
        ok = soap(u, "AddPortMapping", args);
        if (ok) pending_add(u, u->ext_port);   /* (a lost answer may still have left it: removal asks for it) */
        break;
    case U_DELETE:
        snprintf(args, sizeof args, "<NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort><NewProtocol>UDP</NewProtocol>",
                 (unsigned)u->pending[0]);
        ok = soap(u, "DeletePortMapping", args);
        break;
    default:
        return 0;
    }
    return ok && http_start(h, now);
}

static void start_location(CoopUpnp *u, uint64_t now) {
    uint16_t port;
    char path[256];
    uint8_t ip[4];
    if (!coop_upnp_url(u->loc[u->iloc], ip, &port, path, sizeof path)) {   /* (it passed once: never fails) */
        fail(u, COOP_UPNP_ERROR, 0);
        return;
    }
    memcpy(u->desc_ip, ip, 4), u->desc_port = port;
    snprintf(u->desc_path, sizeof u->desc_path, "%s", path);
    u->stage = U_DESC, u->tries = 0, u->due = now;
}

static void next_location(CoopUpnp *u, uint64_t now) {
    if (++u->iloc < u->nloc) start_location(u, now);
    else fail(u, u->saw_description ? COOP_UPNP_NO_SERVICE : COOP_UPNP_TIMEOUT, 0);
}

static void start_delete(CoopUpnp *u, uint64_t now) {
    http_close(&u->http);
    u->max_tries = 1, u->tries = 0, u->due = now;
    u->stage = u->npending ? U_DELETE : U_DONE;
}

/* The exchange of the present stage ended without an answer: asked again after a pause, then given up. */
static void exchange_failed(CoopUpnp *u, uint64_t now) {
    http_close(&u->http);
    if (++u->tries < u->max_tries) {
        u->due = now + 300u * u->tries;
        return;
    }
    switch (u->stage) {
    case U_DESC: next_location(u, now); break;
    case U_DELETE:
        u->removed_all = 0;
        u->npending--;
        memmove(u->pending, u->pending + 1, u->npending * sizeof u->pending[0]);
        u->tries = 0, u->due = now;
        if (!u->npending) u->stage = U_DONE;
        break;
    default: fail(u, COOP_UPNP_TIMEOUT, 0);
    }
}

static void answered(CoopUpnp *u, uint64_t now) {
    Http *h = &u->http;
    const char *body = h->in + h->body_at;
    const size_t body_n = h->body_n;
    const int status = h->status;
    if ((h->local[0] | h->local[1] | h->local[2] | h->local[3]) && u->stage != U_DELETE) memcpy(u->local, h->local, 4);
    http_close(h);
    switch (u->stage) {
    case U_DESC: {
        u->saw_description = 1;   /* (the gateway answered; a redirect or any other status is not followed) */
        if (status == 200 && coop_upnp_find_service(body, body_n, u->gw, u->desc_port, u->desc_path, &u->svc)) {
            u->stage = U_ADDRESS, u->tries = 0, u->due = now;
        } else {
            next_location(u, now);
        }
        break;
    }
    case U_ADDRESS: {
        char text[32];
        uint8_t ip[4];
        if (status != 200 || coop_upnp_xml_text(body, body_n, "NewExternalIPAddress", text, sizeof text) <= 0 ||
            !coop_upnp_ipv4(text, ip) || !(ip[0] | ip[1] | ip[2] | ip[3])) {
            fail(u, COOP_UPNP_NO_ADDRESS, coop_upnp_fault(body, body_n) ? coop_upnp_fault(body, body_n) : status);
            break;
        }
        memcpy(u->external, ip, 4);
        if (u->cfg.is_public && !u->cfg.is_public(ip)) {   /* (behind another router: nothing is asked of this one) */
            fail(u, COOP_UPNP_NOT_PUBLIC, 0);
            break;
        }
        u->stage = U_ADD, u->tries = 0, u->due = now;
        break;
    }
    case U_ADD: {
        if (status == 200) {
            u->granted = u->lease;
            u->mapped = 1, u->renewing = 0, u->mapped_port = u->ext_port;
            u->gen++;
            u->stage = U_IDLE;
            u->due = u->lease ? now + (uint64_t)u->lease * 500 : UINT64_MAX;   /* (renewed at half; a permanent one is not) */
            break;
        }
        const int e = coop_upnp_fault(body, body_n);
        /* A refusal made nothing, and a port that is taken (718) is not ours; but a port this PC was granted stays its own until the lease runs out: its removal still asks. */
        if (e == 718 || !(u->mapped && u->mapped_port == u->ext_port)) pending_drop(u, u->ext_port);
        if (e == 725 && u->lease) {
            say(u, "UPnP: the router only keeps mappings until they are removed; asking for one of those");
            u->lease = 0, u->tries = 0, u->due = now;
        } else if (e == 718 && u->port_tries < PORT_TRIES) {
            uint16_t r = 0;
            u->port_tries++;
            if (!coop_random(&r, sizeof r)) r = (uint16_t)(u->ext_port + 1);
            u->ext_port = (uint16_t)(49152u + r % 16384u);
            say(u, "UPnP: the router already forwards that port; asking for another");
            u->tries = 0, u->due = now;
        } else {
            say(u, "UPnP: the router refused the mapping (%s %d)", e ? "error" : "HTTP", e ? e : status);
            fail(u, COOP_UPNP_REFUSED, e ? e : status);
        }
        break;
    }
    case U_DELETE: {
        const int e = coop_upnp_fault(body, body_n);
        if (status != 200 && e != 714) u->removed_all = 0;   /* (714: nothing was there to remove) */
        u->npending--;
        memmove(u->pending, u->pending + 1, u->npending * sizeof u->pending[0]);
        u->tries = 0, u->due = now;
        if (!u->npending) u->stage = U_DONE;
        break;
    }
    default:
        break;
    }
}

static void step_http(CoopUpnp *u, uint64_t now, uint32_t wait_ms) {
    if (u->http.state == H_IDLE) {
        if (now < u->due) return;
        if (!begin(u, now)) {
            exchange_failed(u, now);
            return;
        }
    }
    const int r = http_poll(&u->http, now, wait_ms);
    if (r == HP_PENDING) return;
    if (r == HP_FAIL) exchange_failed(u, now);
    else answered(u, now);
}

static void send_round(CoopUpnp *u, int multicast) {
    static const char *targets[] = {"urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                                    "urn:schemas-upnp-org:service:WANIPConnection:1",
                                    "urn:schemas-upnp-org:service:WANPPPConnection:1"};
    for (unsigned i = 0; i < sizeof targets / sizeof targets[0]; i++) {
        char text[256];
        const int n = snprintf(text, sizeof text, "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: %s\r\n\r\n",
                               targets[i]);
        coop_udp_send(u->udp, multicast ? &u->to_group : &u->to_gateway, text, (size_t)n);
    }
}

static void step_search(CoopUpnp *u, uint64_t now) {
    if (!u->started) u->started = 1, u->began = now;
    uint8_t bytes[1500];
    CoopAddr from;
    for (unsigned i = 0; i < 8; i++) {
        const int n = coop_udp_recv(u->udp, bytes, sizeof bytes, &from, 0);
        if (n <= 0) break;
        if (memcmp(from.ip, u->to_gateway.ip, 16)) continue;   /* (only the gateway answers) */
        char loc[LOCATION_MAX], path[256];
        uint8_t ip[4];
        uint16_t port;
        if (!coop_upnp_ssdp_location((const char *)bytes, (size_t)n, loc, sizeof loc)) continue;
        if (!coop_upnp_url(loc, ip, &port, path, sizeof path) || memcmp(ip, u->gw, 4)) {
            if (!u->said_foreign) say(u, "UPnP: the gateway's answer names another host; ignored");   /* (once: it can repeat as fast as it likes) */
            u->said_foreign = 1;
            continue;
        }
        unsigned known = 0;
        for (unsigned k = 0; k < u->nloc; k++) known |= !strcmp(u->loc[k], loc);
        if (!known && u->nloc < LOCATIONS) snprintf(u->loc[u->nloc++], LOCATION_MAX, "%s", loc);
    }
    if (u->nloc) {
        u->iloc = 0;
        start_location(u, now);
        if (u->stage == U_DESC) say(u, "UPnP: the gateway answered the search");
        return;
    }
    const uint64_t t = now - u->began;
    const unsigned want = !u->cfg.multicast ? (t >= SEARCH_GAP_MS ? 2 : 1)
                        : t >= SEARCH_UNICAST_MS + SEARCH_GAP_MS ? 4 : t >= SEARCH_UNICAST_MS ? 3 : t >= SEARCH_GAP_MS ? 2 : 1;
    while (u->sends < want) {
        send_round(u, u->sends >= 2);
        u->sends++;
    }
    if (t >= (u->cfg.multicast ? SEARCH_ALL_MS : SEARCH_UNICAST_MS)) fail(u, COOP_UPNP_NO_GATEWAY, 0);
}

void coop_upnp_step(CoopUpnp *u, uint64_t now) {
    if (!u) return;
    switch (u->stage) {
    case U_SEARCH: step_search(u, now); break;
    case U_DESC: case U_ADDRESS: case U_ADD: case U_DELETE: step_http(u, now, 0); break;
    case U_IDLE:
        if (now >= u->due) {   /* the lease is half over: the address again, then the same mapping */
            u->renewing = 1, u->port_tries = 0;
            u->stage = U_ADDRESS, u->tries = 0, u->max_tries = TRIES, u->due = now;
        }
        break;
    default: break;
    }
}

int coop_upnp_state(const CoopUpnp *u) {
    if (!u || u->stage == U_DONE) return COOP_UPNP_DONE;
    if (u->stage == U_FAILED) return COOP_UPNP_FAILED;
    return u->mapped && u->stage != U_DELETE ? COOP_UPNP_MAPPED : COOP_UPNP_WORKING;
}

unsigned coop_upnp_mapping(const CoopUpnp *u, uint8_t ip[4], uint16_t *port, uint32_t *lease) {
    if (!u || !u->gen) return 0;
    memcpy(ip, u->external, 4);
    *port = u->ext_port;
    *lease = u->granted;
    return u->gen;
}

int coop_upnp_failure(const CoopUpnp *u, int *code, uint8_t ip[4]) {
    if (!u || u->stage != U_FAILED) return COOP_UPNP_OK;
    *code = u->code;
    memcpy(ip, u->external, 4);
    return u->fail;
}

void coop_upnp_release(CoopUpnp *u, uint64_t now) {
    if (!u || u->stage == U_DELETE || u->stage == U_DONE) return;
    start_delete(u, now);
}

int coop_upnp_done(const CoopUpnp *u) { return !u || u->stage == U_DONE; }
int coop_upnp_removed(const CoopUpnp *u) { return !u || (u->removed_all && !u->npending); }

void coop_upnp_finish(CoopUpnp *u, uint32_t budget_ms) {
    if (!u || u->stage == U_DONE) return;
    const uint64_t end = coop_now_ms() + budget_ms;
    start_delete(u, coop_now_ms());   /* (again, on this clock, when a release was begun on the caller's) */
    for (unsigned i = 0; u->stage != U_DONE && i < 1000; i++) {
        const uint64_t now = coop_now_ms();
        if (now >= end) break;
        step_http(u, now, (uint32_t)(end - now > 20 ? 20 : end - now));
    }
    http_close(&u->http);
    u->stage = U_DONE;
}

void coop_upnp_free(CoopUpnp *u) {
    if (!u) return;
    http_close(&u->http);
    coop_udp_close(u->udp);
    free(u);
}
