/*
 * bentrix_client.c - the implementation of bentrix_client.h: a JSON value of its own, loopback HTTP over the platform's
 * sockets, MCP revision 2026-07-28 (every request its own POST carrying the protocol version, the client's identity and its
 * empty capabilities in _meta - the wire of the Python, JavaScript and C++ clients, field for field), pairing and discovery.
 *
 * The JSON reader is our own (a few hundred lines) rather than a vendored library: the replies are the engine's own, written by
 * serde_json, and what a client needs is a tree it can walk, plus a writer for arguments. See the commit that introduced it
 * for the measurement against cJSON.
 */
/* The POSIX calls it makes (nanosleep, clock_gettime, kill) are declared under a strict -std=c11 only when asked for: a program that
 * adds this file to its build needs no -D of its own. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "bentrix_client.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <process.h>
#else
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#endif

#if defined(_MSC_VER)
#define BX_TLS __declspec(thread)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_THREADS__)
#define BX_TLS _Thread_local
#else
#define BX_TLS __thread
#endif

#define BX_PROTOCOL_VERSION "2026-07-28"
#define BX_CLIENT_NAME "bentrix-c-sdk"
#define BX_CLIENT_VERSION "0.1.0"
/* A call that asks the server to wait is given that long and this much more. */
#define BX_LONG_POLL_MARGIN_MS 15000
#define BX_DEFAULT_TIMEOUT_MS 60000
/* Busy, try again: the JSON-RPC code Bentrix answers when it refused a request before doing anything with it. */
#define BX_BUSY_CODE (-40001)
#define BX_BUSY_RETRIES 10
#define BX_BUSY_WAIT_MAX_MS 5000
#define BX_JSON_MAX_DEPTH 256

/* ---- the words of a failure ------------------------------------------------------------------------------------ */

static BX_TLS char bx_err[1024];
static BX_TLS char bx_kind[96];

static void set_error_kind(const char *kind, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(bx_err, sizeof bx_err, fmt, ap);
    va_end(ap);
    snprintf(bx_kind, sizeof bx_kind, "%s", kind ? kind : "");
}

static BxStatus fail(BxStatus s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(bx_err, sizeof bx_err, fmt, ap);
    va_end(ap);
    bx_kind[0] = 0;
    return s;
}

static BxStatus fail_memory(void) {
    return fail(BX_MEMORY, "out of memory");
}

BxStatus bx_client_fail(BxStatus status, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(bx_err, sizeof bx_err, fmt, ap);
    va_end(ap);
    bx_kind[0] = 0;
    return status;
}

BxStatus bx_client_fail_kind(BxStatus status, const char *kind, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(bx_err, sizeof bx_err, fmt, ap);
    va_end(ap);
    snprintf(bx_kind, sizeof bx_kind, "%s", kind ? kind : "");
    return status;
}

const char *bx_client_last_error(void) {
    return bx_err;
}
const char *bx_client_last_error_kind(void) {
    return bx_kind;
}

const char *bx_status_str(BxStatus s) {
    switch (s) {
        case BX_OK: return "BX_OK";
        case BX_REFUSED: return "BX_REFUSED";
        case BX_RPC: return "BX_RPC";
        case BX_NOT_RUNNING: return "BX_NOT_RUNNING";
        case BX_PAIRING_REFUSED: return "BX_PAIRING_REFUSED";
        case BX_INCOMPATIBLE: return "BX_INCOMPATIBLE";
        case BX_TIMEOUT: return "BX_TIMEOUT";
        case BX_ARGUMENT: return "BX_ARGUMENT";
        case BX_MEMORY: return "BX_MEMORY";
        case BX_IO: return "BX_IO";
        case BX_DONE: return "BX_DONE";
    }
    return "BX_?";
}

void bx_string_free(char *p) {
    free(p);
}

static char *dup_str(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* ---- a growable text buffer ------------------------------------------------------------------------------------ */

typedef struct Buf {
    char *p;
    size_t n, cap;
    int bad;
} Buf;

static void buf_reserve(Buf *b, size_t more) {
    if (b->bad) return;
    if (b->n + more + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->n + more + 1) cap *= 2;
        char *p = (char *)realloc(b->p, cap);
        if (!p) {
            b->bad = 1;
            return;
        }
        b->p = p;
        b->cap = cap;
    }
}
static void buf_add(Buf *b, const char *s, size_t n) {
    buf_reserve(b, n);
    if (b->bad) return;
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void buf_str(Buf *b, const char *s) {
    buf_add(b, s, strlen(s));
}
static void buf_ch(Buf *b, char c) {
    buf_add(b, &c, 1);
}
static void buf_fmt(Buf *b, const char *fmt, ...) {
    char tmp[64];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0 && (size_t)n < sizeof tmp) buf_add(b, tmp, (size_t)n);
    else b->bad = 1;
}
static void buf_free(Buf *b) {
    free(b->p);
    b->p = NULL;
    b->n = b->cap = 0;
}
/* The text, handed over: the caller frees it. */
static char *buf_take(Buf *b) {
    if (b->bad) {
        buf_free(b);
        return NULL;
    }
    if (!b->p) return dup_str("");
    char *p = b->p;
    b->p = NULL;
    b->n = b->cap = 0;
    return p;
}

/* ---- JSON ------------------------------------------------------------------------------------------------------ */

struct BxJson {
    BxJsonType type;
    union {
        int b;
        int64_t i;
        double d;
        char *s;
        struct {
            BxJson **v;
            size_t n, cap;
        } a;
        struct {
            char **k;
            BxJson **v;
            size_t n, cap;
        } o;
    } u;
};

static BxJson *json_new(BxJsonType t) {
    BxJson *j = (BxJson *)calloc(1, sizeof *j);
    if (j) j->type = t;
    return j;
}

void bx_json_free(BxJson *j) {
    if (!j) return;
    switch (j->type) {
        case BX_JSON_STRING: free(j->u.s); break;
        case BX_JSON_ARRAY:
            for (size_t i = 0; i < j->u.a.n; i++) bx_json_free(j->u.a.v[i]);
            free(j->u.a.v);
            break;
        case BX_JSON_OBJECT:
            for (size_t i = 0; i < j->u.o.n; i++) {
                free(j->u.o.k[i]);
                bx_json_free(j->u.o.v[i]);
            }
            free(j->u.o.k);
            free(j->u.o.v);
            break;
        default: break;
    }
    free(j);
}

BxJson *bx_json_new_null(void) {
    return json_new(BX_JSON_NULL);
}
BxJson *bx_json_new_bool(int b) {
    BxJson *j = json_new(BX_JSON_BOOL);
    if (j) j->u.b = b != 0;
    return j;
}
BxJson *bx_json_new_int(int64_t i) {
    BxJson *j = json_new(BX_JSON_INT);
    if (j) j->u.i = i;
    return j;
}
BxJson *bx_json_new_number(double d) {
    BxJson *j = json_new(BX_JSON_DOUBLE);
    if (j) j->u.d = d;
    return j;
}
BxJson *bx_json_new_string(const char *s) {
    if (!s) return NULL;
    BxJson *j = json_new(BX_JSON_STRING);
    if (!j) return NULL;
    j->u.s = dup_str(s);
    if (!j->u.s) {
        free(j);
        return NULL;
    }
    return j;
}
BxJson *bx_json_clone(const BxJson *j) {
    if (!j) return NULL;
    switch (j->type) {
        case BX_JSON_NULL: return bx_json_new_null();
        case BX_JSON_BOOL: return bx_json_new_bool(j->u.b);
        case BX_JSON_INT: return bx_json_new_int(j->u.i);
        case BX_JSON_DOUBLE: return bx_json_new_number(j->u.d);
        case BX_JSON_STRING: return bx_json_new_string(j->u.s);
        case BX_JSON_ARRAY: {
            BxJson *a = bx_json_new_array();
            for (size_t i = 0; a && i < j->u.a.n; i++) {
                BxJson *v = bx_json_clone(j->u.a.v[i]);
                if (!v || bx_json_push(a, v) != BX_OK) {
                    bx_json_free(a);
                    return NULL;
                }
            }
            return a;
        }
        case BX_JSON_OBJECT: {
            BxJson *o = bx_json_new_object();
            for (size_t i = 0; o && i < j->u.o.n; i++) {
                BxJson *v = bx_json_clone(j->u.o.v[i]);
                if (!v || bx_json_set(o, j->u.o.k[i], v) != BX_OK) {
                    bx_json_free(o);
                    return NULL;
                }
            }
            return o;
        }
    }
    return NULL;
}
BxJson *bx_json_new_strings(const char *const *items, size_t count) {
    BxJson *a = bx_json_new_array();
    for (size_t i = 0; a && i < count; i++) {
        BxJson *v = items[i] ? bx_json_new_string(items[i]) : bx_json_new_null();
        if (!v || bx_json_push(a, v) != BX_OK) {
            bx_json_free(a);
            return NULL;
        }
    }
    return a;
}
BxJson *bx_json_new_ints(const int64_t *items, size_t count) {
    BxJson *a = bx_json_new_array();
    for (size_t i = 0; a && i < count; i++) {
        BxJson *v = bx_json_new_int(items[i]);
        if (!v || bx_json_push(a, v) != BX_OK) {
            bx_json_free(a);
            return NULL;
        }
    }
    return a;
}
BxJson *bx_json_new_numbers(const double *items, size_t count) {
    BxJson *a = bx_json_new_array();
    for (size_t i = 0; a && i < count; i++) {
        BxJson *v = bx_json_new_number(items[i]);
        if (!v || bx_json_push(a, v) != BX_OK) {
            bx_json_free(a);
            return NULL;
        }
    }
    return a;
}
BxJson *bx_json_new_object(void) {
    return json_new(BX_JSON_OBJECT);
}
BxJson *bx_json_new_array(void) {
    return json_new(BX_JSON_ARRAY);
}

BxStatus bx_json_set(BxJson *j, const char *key, BxJson *value) {
    if (!j || j->type != BX_JSON_OBJECT || !key || !value) {
        bx_json_free(value);
        return fail(BX_ARGUMENT, "bx_json_set needs an object, a key and a value");
    }
    for (size_t i = 0; i < j->u.o.n; i++) {
        if (strcmp(j->u.o.k[i], key) == 0) {
            bx_json_free(j->u.o.v[i]);
            j->u.o.v[i] = value;
            return BX_OK;
        }
    }
    if (j->u.o.n == j->u.o.cap) {
        size_t cap = j->u.o.cap ? j->u.o.cap * 2 : 4;
        char **k = (char **)realloc(j->u.o.k, cap * sizeof *k);
        if (!k) {
            bx_json_free(value);
            return fail_memory();
        }
        j->u.o.k = k;
        BxJson **v = (BxJson **)realloc(j->u.o.v, cap * sizeof *v);
        if (!v) {
            bx_json_free(value);
            return fail_memory();
        }
        j->u.o.v = v;
        j->u.o.cap = cap;
    }
    char *kd = dup_str(key);
    if (!kd) {
        bx_json_free(value);
        return fail_memory();
    }
    j->u.o.k[j->u.o.n] = kd;
    j->u.o.v[j->u.o.n] = value;
    j->u.o.n++;
    return BX_OK;
}

BxStatus bx_json_push(BxJson *j, BxJson *value) {
    if (!j || j->type != BX_JSON_ARRAY || !value) {
        bx_json_free(value);
        return fail(BX_ARGUMENT, "bx_json_push needs an array and a value");
    }
    if (j->u.a.n == j->u.a.cap) {
        size_t cap = j->u.a.cap ? j->u.a.cap * 2 : 4;
        BxJson **v = (BxJson **)realloc(j->u.a.v, cap * sizeof *v);
        if (!v) {
            bx_json_free(value);
            return fail_memory();
        }
        j->u.a.v = v;
        j->u.a.cap = cap;
    }
    j->u.a.v[j->u.a.n++] = value;
    return BX_OK;
}

BxStatus bx_json_set_string(BxJson *j, const char *key, const char *s) {
    BxJson *v = bx_json_new_string(s);
    if (!v) return s ? fail_memory() : fail(BX_ARGUMENT, "bx_json_set_string needs a string");
    return bx_json_set(j, key, v);
}
BxStatus bx_json_set_number(BxJson *j, const char *key, double d) {
    BxJson *v = bx_json_new_number(d);
    if (!v) return fail_memory();
    return bx_json_set(j, key, v);
}
BxStatus bx_json_set_int(BxJson *j, const char *key, int64_t i) {
    BxJson *v = bx_json_new_int(i);
    if (!v) return fail_memory();
    return bx_json_set(j, key, v);
}
BxStatus bx_json_set_bool(BxJson *j, const char *key, int b) {
    BxJson *v = bx_json_new_bool(b);
    if (!v) return fail_memory();
    return bx_json_set(j, key, v);
}

BxJsonType bx_json_type(const BxJson *j) {
    return j ? j->type : BX_JSON_NULL;
}
const BxJson *bx_json_get(const BxJson *j, const char *key) {
    if (!j || j->type != BX_JSON_OBJECT || !key) return NULL;
    for (size_t i = 0; i < j->u.o.n; i++)
        if (strcmp(j->u.o.k[i], key) == 0) return j->u.o.v[i];
    return NULL;
}
const BxJson *bx_json_at(const BxJson *j, size_t i) {
    if (!j || j->type != BX_JSON_ARRAY || i >= j->u.a.n) return NULL;
    return j->u.a.v[i];
}
size_t bx_json_len(const BxJson *j) {
    if (!j) return 0;
    if (j->type == BX_JSON_ARRAY) return j->u.a.n;
    if (j->type == BX_JSON_OBJECT) return j->u.o.n;
    return 0;
}
const char *bx_json_key_at(const BxJson *j, size_t i) {
    if (!j || j->type != BX_JSON_OBJECT || i >= j->u.o.n) return NULL;
    return j->u.o.k[i];
}
double bx_json_number(const BxJson *j) {
    if (!j) return NAN;
    if (j->type == BX_JSON_INT) return (double)j->u.i;
    if (j->type == BX_JSON_DOUBLE) return j->u.d;
    return NAN;
}
int64_t bx_json_int(const BxJson *j, int *ok) {
    if (ok) *ok = 0;
    if (!j) return 0;
    if (j->type == BX_JSON_INT) {
        if (ok) *ok = 1;
        return j->u.i;
    }
    if (j->type == BX_JSON_DOUBLE && isfinite(j->u.d) && j->u.d == floor(j->u.d) && j->u.d >= -9.2e18 && j->u.d <= 9.2e18) {
        if (ok) *ok = 1;
        return (int64_t)j->u.d;
    }
    return 0;
}
const char *bx_json_string(const BxJson *j) {
    return j && j->type == BX_JSON_STRING ? j->u.s : NULL;
}
int bx_json_bool(const BxJson *j, int def) {
    return j && j->type == BX_JSON_BOOL ? j->u.b : def;
}

/* -- writing -- */

static void quote_to(Buf *b, const char *s) {
    buf_ch(b, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') {
            buf_ch(b, '\\');
            buf_ch(b, (char)c);
        } else if (c == '\n') {
            buf_str(b, "\\n");
        } else if (c == '\r') {
            buf_str(b, "\\r");
        } else if (c == '\t') {
            buf_str(b, "\\t");
        } else if (c < 0x20) {
            char t[8];
            snprintf(t, sizeof t, "\\u%04x", c);
            buf_str(b, t);
        } else {
            buf_ch(b, (char)c);
        }
    }
    buf_ch(b, '"');
}

/* **A number is written and read with a point, whatever the program's locale** (setlocale: a window's toolkit sets the person's own): under one
 * that writes 1,5 the C library's printf writes "1,5", which is no JSON number and two in an array, and its strtod reads 1.5 as 1. */
void bx_number_print(char *out, size_t cap, const char *format, double d) {
    snprintf(out, cap, format, d);
    const char *point = localeconv()->decimal_point;
    if (!point || !*point || strcmp(point, ".") == 0) return;
    char *at = strstr(out, point);
    if (!at) return;
    size_t n = strlen(point);
    *at = '.';
    memmove(at + 1, at + n, strlen(at + n) + 1);
}
double bx_number_scan(const char *text) {
    const char *point = localeconv()->decimal_point;
    const char *at = strchr(text, '.');
    if (!at || !point || !*point || strcmp(point, ".") == 0) return strtod(text, NULL);
    char t[128];
    size_t before = (size_t)(at - text), n = strlen(point), after = strlen(at + 1);
    if (before + n + after >= sizeof t) return strtod(text, NULL);
    memcpy(t, text, before);
    memcpy(t + before, point, n);
    memcpy(t + before + n, at + 1, after + 1);
    return strtod(t, NULL);
}

/* The shortest of 15 or 17 significant digits that reads back as the same double. */
static int number_to(Buf *b, double d) {
    if (!isfinite(d)) return 0;
    char t[40];
    bx_number_print(t, sizeof t, "%.15g", d);
    if (bx_number_scan(t) != d) bx_number_print(t, sizeof t, "%.17g", d);
    buf_str(b, t);
    return 1;
}

static int json_write(Buf *b, const BxJson *j) {
    switch (j ? j->type : BX_JSON_NULL) {
        case BX_JSON_NULL: buf_str(b, "null"); return 1;
        case BX_JSON_BOOL: buf_str(b, j->u.b ? "true" : "false"); return 1;
        case BX_JSON_INT: buf_fmt(b, "%lld", (long long)j->u.i); return 1;
        case BX_JSON_DOUBLE: return number_to(b, j->u.d);
        case BX_JSON_STRING: quote_to(b, j->u.s); return 1;
        case BX_JSON_ARRAY:
            buf_ch(b, '[');
            for (size_t i = 0; i < j->u.a.n; i++) {
                if (i) buf_ch(b, ',');
                if (!json_write(b, j->u.a.v[i])) return 0;
            }
            buf_ch(b, ']');
            return 1;
        case BX_JSON_OBJECT: {
            buf_ch(b, '{');
            int first = 1;
            for (size_t i = 0; i < j->u.o.n; i++) {
                if (j->u.o.v[i]->type == BX_JSON_NULL) continue; /* an argument not given is absent, never null */
                if (!first) buf_ch(b, ',');
                first = 0;
                quote_to(b, j->u.o.k[i]);
                buf_ch(b, ':');
                if (!json_write(b, j->u.o.v[i])) return 0;
            }
            buf_ch(b, '}');
            return 1;
        }
    }
    return 0;
}

BxStatus bx_json_dump(const BxJson *j, char **out) {
    if (out) *out = NULL;
    if (!out) return fail(BX_ARGUMENT, "bx_json_dump needs an out-parameter");
    Buf b = {0};
    if (!json_write(&b, j)) {
        buf_free(&b);
        return b.bad ? fail_memory() : fail(BX_ARGUMENT, "a number that is not finite cannot be written as JSON");
    }
    *out = buf_take(&b);
    return *out ? BX_OK : fail_memory();
}

/* -- reading -- */

typedef struct Reader {
    const char *s;
    size_t i;
    int depth;
    int oom;
    const char *why;
} Reader;

static void skip_space(Reader *r) {
    while (r->s[r->i] == ' ' || r->s[r->i] == '\n' || r->s[r->i] == '\r' || r->s[r->i] == '\t') r->i++;
}

static void utf8_to(Buf *b, unsigned cp) {
    if (cp < 0x80) {
        buf_ch(b, (char)cp);
    } else if (cp < 0x800) {
        buf_ch(b, (char)(0xC0 | (cp >> 6)));
        buf_ch(b, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        buf_ch(b, (char)(0xE0 | (cp >> 12)));
        buf_ch(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        buf_ch(b, (char)(0x80 | (cp & 0x3F)));
    } else {
        buf_ch(b, (char)(0xF0 | (cp >> 18)));
        buf_ch(b, (char)(0x80 | ((cp >> 12) & 0x3F)));
        buf_ch(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        buf_ch(b, (char)(0x80 | (cp & 0x3F)));
    }
}

static int hex4(const char *p, unsigned *out) {
    unsigned v = 0;
    for (int k = 0; k < 4; k++) {
        char c = p[k];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return 0;
    }
    *out = v;
    return 1;
}

/* A string at r->s[r->i] == '"': the text, malloc'd, or NULL (r->why / r->oom say why). */
static char *read_string(Reader *r) {
    Buf b = {0};
    r->i++;
    {
        /* the common case: no escape before the closing quote - one copy */
        const unsigned char *start = (const unsigned char *)r->s + r->i;
        const unsigned char *q = start;
        while (*q && *q != '"' && *q != '\\' && *q >= 0x20) q++;
        if (*q == '"') {
            size_t n = (size_t)(q - start);
            char *out = (char *)malloc(n + 1);
            if (!out) {
                r->oom = 1;
                return NULL;
            }
            memcpy(out, start, n);
            out[n] = 0;
            r->i += n + 1;
            return out;
        }
    }
    for (;;) {
        unsigned char c = (unsigned char)r->s[r->i];
        if (c == 0) {
            r->why = "an unterminated string";
            buf_free(&b);
            return NULL;
        }
        r->i++;
        if (c == '"') break;
        if (c < 0x20) {
            r->why = "a control character in a string";
            buf_free(&b);
            return NULL;
        }
        if (c != '\\') {
            buf_ch(&b, (char)c);
            continue;
        }
        char e = r->s[r->i++];
        switch (e) {
            case 'n': buf_ch(&b, '\n'); break;
            case 't': buf_ch(&b, '\t'); break;
            case 'r': buf_ch(&b, '\r'); break;
            case 'b': buf_ch(&b, '\b'); break;
            case 'f': buf_ch(&b, '\f'); break;
            case '"': buf_ch(&b, '"'); break;
            case '\\': buf_ch(&b, '\\'); break;
            case '/': buf_ch(&b, '/'); break;
            case 'u': {
                unsigned cp;
                if (!hex4(r->s + r->i, &cp)) {
                    r->why = "a bad \\u escape";
                    buf_free(&b);
                    return NULL;
                }
                r->i += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    unsigned lo;
                    if (r->s[r->i] == '\\' && r->s[r->i + 1] == 'u' && hex4(r->s + r->i + 2, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                        r->i += 6;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    } else {
                        r->why = "an unpaired surrogate";
                        buf_free(&b);
                        return NULL;
                    }
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    r->why = "an unpaired surrogate";
                    buf_free(&b);
                    return NULL;
                }
                utf8_to(&b, cp);
                break;
            }
            default:
                r->why = "a bad escape";
                buf_free(&b);
                return NULL;
        }
    }
    char *s = buf_take(&b);
    if (!s) r->oom = 1;
    return s;
}

static BxJson *read_value(Reader *r);

static BxJson *read_container(Reader *r, int object) {
    char close = object ? '}' : ']';
    BxJson *j = json_new(object ? BX_JSON_OBJECT : BX_JSON_ARRAY);
    if (!j) {
        r->oom = 1;
        return NULL;
    }
    if (++r->depth > BX_JSON_MAX_DEPTH) {
        r->why = "nested too deeply";
        bx_json_free(j);
        return NULL;
    }
    r->i++;
    skip_space(r);
    if (r->s[r->i] == close) {
        r->i++;
        r->depth--;
        return j;
    }
    for (;;) {
        skip_space(r);
        char *key = NULL;
        if (object) {
            if (r->s[r->i] != '"') {
                r->why = "an object key is not a string";
                bx_json_free(j);
                return NULL;
            }
            key = read_string(r);
            if (!key) {
                bx_json_free(j);
                return NULL;
            }
            skip_space(r);
            if (r->s[r->i] != ':') {
                r->why = "a missing ':'";
                free(key);
                bx_json_free(j);
                return NULL;
            }
            r->i++;
        }
        BxJson *v = read_value(r);
        if (!v) {
            free(key);
            bx_json_free(j);
            return NULL;
        }
        BxStatus st = object ? bx_json_set(j, key, v) : bx_json_push(j, v);
        free(key);
        if (st != BX_OK) {
            r->oom = 1;
            bx_json_free(j);
            return NULL;
        }
        skip_space(r);
        if (r->s[r->i] == ',') {
            r->i++;
            continue;
        }
        if (r->s[r->i] == close) {
            r->i++;
            break;
        }
        r->why = object ? "an object that is not closed" : "an array that is not closed";
        bx_json_free(j);
        return NULL;
    }
    r->depth--;
    return j;
}

static BxJson *read_value(Reader *r) {
    skip_space(r);
    char c = r->s[r->i];
    if (c == '{') return read_container(r, 1);
    if (c == '[') return read_container(r, 0);
    if (c == '"') {
        char *s = read_string(r);
        if (!s) return NULL;
        BxJson *j = json_new(BX_JSON_STRING);
        if (!j) {
            free(s);
            r->oom = 1;
            return NULL;
        }
        j->u.s = s;
        return j;
    }
    if (strncmp(r->s + r->i, "true", 4) == 0) {
        r->i += 4;
        BxJson *j = bx_json_new_bool(1);
        if (!j) r->oom = 1;
        return j;
    }
    if (strncmp(r->s + r->i, "false", 5) == 0) {
        r->i += 5;
        BxJson *j = bx_json_new_bool(0);
        if (!j) r->oom = 1;
        return j;
    }
    if (strncmp(r->s + r->i, "null", 4) == 0) {
        r->i += 4;
        BxJson *j = bx_json_new_null();
        if (!j) r->oom = 1;
        return j;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        const char *start = r->s + r->i;
        const char *p = start;
        int integral = 1;
        if (*p == '-') p++;
        if (*p < '0' || *p > '9') {
            r->why = "not a value";
            return NULL;
        }
        while (*p >= '0' && *p <= '9') p++;
        if (*p == '.') {
            integral = 0;
            p++;
            if (*p < '0' || *p > '9') {
                r->why = "a bad number";
                return NULL;
            }
            while (*p >= '0' && *p <= '9') p++;
        }
        if (*p == 'e' || *p == 'E') {
            integral = 0;
            p++;
            if (*p == '+' || *p == '-') p++;
            if (*p < '0' || *p > '9') {
                r->why = "a bad number";
                return NULL;
            }
            while (*p >= '0' && *p <= '9') p++;
        }
        size_t n = (size_t)(p - start);
        char tmp[80];
        if (n >= sizeof tmp) {
            r->why = "a number that is too long";
            return NULL;
        }
        memcpy(tmp, start, n);
        tmp[n] = 0;
        r->i += n;
        BxJson *j;
        if (integral) {
            errno = 0;
            long long v = strtoll(tmp, NULL, 10);
            if (errno == 0) {
                j = bx_json_new_int((int64_t)v);
            } else {
                j = bx_json_new_number(bx_number_scan(tmp));
            }
        } else {
            j = bx_json_new_number(bx_number_scan(tmp));
        }
        if (!j) r->oom = 1;
        return j;
    }
    r->why = c ? "not a value" : "an unexpected end";
    return NULL;
}

BxStatus bx_json_parse(const char *text, BxJson **out) {
    if (out) *out = NULL;
    if (!text || !out) return fail(BX_ARGUMENT, "bx_json_parse needs text and an out-parameter");
    Reader r = {text, 0, 0, 0, "bad JSON"};
    BxJson *j = read_value(&r);
    if (j) {
        skip_space(&r);
        if (r.s[r.i] != 0) {
            bx_json_free(j);
            j = NULL;
            r.why = "trailing text";
        }
    }
    if (!j) return r.oom ? fail_memory() : fail(BX_IO, "JSON: %s (at byte %lu)", r.why, (unsigned long)r.i);
    *out = j;
    return BX_OK;
}

/* ---- sockets and HTTP ------------------------------------------------------------------------------------------ */

#ifdef _WIN32
typedef SOCKET Socket;
#define BX_BAD_SOCKET INVALID_SOCKET
static void close_socket(Socket s) {
    closesocket(s);
}
static int winsock_users = 0;
static int winsock_up(void) {
    if (winsock_users == 0) {
        WSADATA d;
        if (WSAStartup(MAKEWORD(2, 2), &d) != 0) return 0;
    }
    winsock_users++;
    return 1;
}
static void winsock_down(void) {
    if (winsock_users > 0 && --winsock_users == 0) WSACleanup();
}
static void sleep_ms(int64_t ms) {
    Sleep((DWORD)ms);
}
static int64_t now_ms(void) {
    return (int64_t)GetTickCount64();
}
#else
typedef int Socket;
#define BX_BAD_SOCKET (-1)
static void close_socket(Socket s) {
    close(s);
}
static int winsock_up(void) {
    return 1;
}
static void winsock_down(void) {
}
static void sleep_ms(int64_t ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000);
    ts.tv_nsec = (long)((ms % 1000) * 1000000L);
    nanosleep(&ts, NULL);
}
static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
#endif

typedef struct Response {
    int status;
    char content_type[96];
    char *body;
} Response;

static void response_free(Response *r) {
    free(r->body);
    r->body = NULL;
}

static char *lower_dup(const char *s, size_t n) {
    char *p = (char *)malloc(n + 1);
    if (!p) return NULL;
    for (size_t i = 0; i < n; i++) p[i] = (char)tolower((unsigned char)s[i]);
    p[n] = 0;
    return p;
}

/* One POST to http://127.0.0.1:<port>/<path>: the server closes after its answer, so the body is everything to the close,
 * cut at a Content-Length when one is given. headers is a NULL-ended list of "Name: value" lines. */
static BxStatus http_post(const char *url, const char *body, const char *const *headers, int64_t timeout_ms, Response *out) {
    memset(out, 0, sizeof *out);
    const char *prefix = "http://";
    if (strncmp(url, prefix, strlen(prefix)) != 0) return fail(BX_ARGUMENT, "%s is not an http:// URL", url);
    const char *rest = url + strlen(prefix);
    const char *slash = strchr(rest, '/');
    size_t hostport_n = slash ? (size_t)(slash - rest) : strlen(rest);
    const char *path = slash ? slash : "/";
    char hostport[128];
    if (hostport_n == 0 || hostport_n >= sizeof hostport) return fail(BX_ARGUMENT, "%s has no usable host", url);
    memcpy(hostport, rest, hostport_n);
    hostport[hostport_n] = 0;
    char host[128];
    int port = 80;
    char *colon = strrchr(hostport, ':');
    if (colon) {
        port = atoi(colon + 1);
        size_t hn = (size_t)(colon - hostport);
        memcpy(host, hostport, hn);
        host[hn] = 0;
    } else {
        snprintf(host, sizeof host, "%s", hostport);
    }
    if (!winsock_up()) return fail(BX_IO, "%s: the network could not be started", url);
    Socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == BX_BAD_SOCKET) {
        winsock_down();
        return fail(BX_IO, "%s: no socket", url);
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close_socket(s);
        winsock_down();
        return fail(BX_ARGUMENT, "%s: not a numeric address", url);
    }
#ifdef _WIN32
    DWORD tv = (DWORD)timeout_ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv);
#else
    struct timeval tv;
    tv.tv_sec = (time_t)(timeout_ms / 1000);
    tv.tv_usec = (suseconds_t)((timeout_ms % 1000) * 1000);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
#endif
    if (connect(s, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close_socket(s);
        winsock_down();
        return fail(BX_IO, "%s: the connection was refused", url);
    }
    Buf req = {0};
    buf_fmt(&req, "POST ");
    buf_str(&req, path);
    buf_str(&req, " HTTP/1.1\r\nHost: ");
    buf_str(&req, hostport);
    buf_fmt(&req, "\r\nConnection: close\r\nContent-Length: %lu\r\n", (unsigned long)strlen(body));
    for (const char *const *h = headers; h && *h; h++) {
        buf_str(&req, *h);
        buf_str(&req, "\r\n");
    }
    buf_str(&req, "\r\n");
    buf_str(&req, body);
    if (req.bad) {
        buf_free(&req);
        close_socket(s);
        winsock_down();
        return fail_memory();
    }
    for (size_t sent = 0; sent < req.n;) {
#ifdef MSG_NOSIGNAL
        int flags = MSG_NOSIGNAL;
#else
        int flags = 0;
#endif
        int n = (int)send(s, req.p + sent, (int)(req.n - sent), flags);
        if (n <= 0) {
            buf_free(&req);
            close_socket(s);
            winsock_down();
            return fail(BX_IO, "%s: the request could not be sent", url);
        }
        sent += (size_t)n;
    }
    buf_free(&req);
    Buf raw = {0};
    char chunk[16384];
    for (;;) {
        int n = (int)recv(s, chunk, sizeof chunk, 0);
        if (n < 0) {
            buf_free(&raw);
            close_socket(s);
            winsock_down();
            return fail(BX_TIMEOUT, "%s: no answer within %lld ms", url, (long long)timeout_ms);
        }
        if (n == 0) break;
        buf_add(&raw, chunk, (size_t)n);
        if (raw.bad) {
            buf_free(&raw);
            close_socket(s);
            winsock_down();
            return fail_memory();
        }
    }
    close_socket(s);
    winsock_down();
    if (!raw.p) return fail(BX_IO, "%s: an empty answer", url);
    char *split = strstr(raw.p, "\r\n\r\n");
    if (!split) {
        buf_free(&raw);
        return fail(BX_IO, "%s: a response with no head", url);
    }
    *split = 0;
    const char *body_at = split + 4;
    /* status line, then headers */
    char *line = raw.p;
    int status = 0;
    {
        const char *sp = strchr(line, ' ');
        if (sp) status = atoi(sp + 1);
    }
    long length = -1;
    char *next = strstr(line, "\r\n");
    while (next) {
        line = next + 2;
        next = strstr(line, "\r\n");
        size_t ln = next ? (size_t)(next - line) : strlen(line);
        const char *c = (const char *)memchr(line, ':', ln);
        if (!c) continue;
        char *key = lower_dup(line, (size_t)(c - line));
        if (!key) continue;
        const char *v = c + 1;
        const char *end = line + ln;
        while (v < end && *v == ' ') v++;
        if (strcmp(key, "content-type") == 0) {
            size_t vn = (size_t)(end - v);
            if (vn >= sizeof out->content_type) vn = sizeof out->content_type - 1;
            memcpy(out->content_type, v, vn);
            out->content_type[vn] = 0;
        } else if (strcmp(key, "content-length") == 0) {
            length = atol(v);
        }
        free(key);
    }
    size_t body_n = strlen(body_at);
    /* the raw buffer may hold embedded NULs only if the server sent them: text, so a NUL ends the body */
    if (length >= 0 && (size_t)length < body_n) body_n = (size_t)length;
    out->status = status;
    out->body = (char *)malloc(body_n + 1);
    if (!out->body) {
        buf_free(&raw);
        return fail_memory();
    }
    memcpy(out->body, body_at, body_n);
    out->body[body_n] = 0;
    buf_free(&raw);
    return BX_OK;
}

/* -- headers, escapes, URI templates, event streams -- */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* A header value, or the standard Base64 sentinel when plain ASCII cannot carry it. Free with free(). */
static char *header_value(const char *v) {
    size_t n = strlen(v);
    int safe = !(n > 0 && (v[0] == ' ' || v[n - 1] == ' ')) && !(strncmp(v, "=?base64?", 9) == 0 && n >= 2 && strcmp(v + n - 2, "?=") == 0);
    for (size_t i = 0; i < n && safe; i++) safe = (unsigned char)v[i] >= 0x20 && (unsigned char)v[i] <= 0x7e;
    if (safe) return dup_str(v);
    Buf b = {0};
    buf_str(&b, "=?base64?");
    for (size_t i = 0; i < n; i += 3) {
        uint32_t x = (uint32_t)(unsigned char)v[i] << 16;
        if (i + 1 < n) x |= (uint32_t)(unsigned char)v[i + 1] << 8;
        if (i + 2 < n) x |= (uint32_t)(unsigned char)v[i + 2];
        for (size_t k = 0; k < 4; k++) buf_ch(&b, k <= n - i ? B64[(x >> (18 - 6 * k)) & 63] : '=');
    }
    buf_str(&b, "?=");
    return buf_take(&b);
}

static void escape_to(Buf *b, const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (isalnum(*p) || *p == '-' || *p == '_' || *p == '.' || *p == '~') {
            buf_ch(b, (char)*p);
        } else {
            char t[4];
            snprintf(t, sizeof t, "%%%02X", *p);
            buf_str(b, t);
        }
    }
}

/* A variable as text: a string as it is, anything else as its JSON. Free with free(). */
static char *scalar_text(const BxJson *v) {
    const char *s = bx_json_string(v);
    if (s) return dup_str(s);
    char *out = NULL;
    if (bx_json_dump(v, &out) != BX_OK) return NULL;
    return out;
}

/* A workbench's address stands for its three parts: bench given as bentrix://<home>/<owner>/bench/<name> fills home, owner and
 * bench. Returns a new object (free it) holding the variables with the parts filled, or NULL when vars is returned as it came. */
static BxStatus from_address(const BxJson *vars, BxJson **filled) {
    *filled = NULL;
    const char *b = bx_json_string(bx_json_get(vars, "bench"));
    const char *scheme = "bentrix://";
    if (!b || strncmp(b, scheme, strlen(scheme)) != 0) return BX_OK;
    char *copy = dup_str(b + strlen(scheme));
    if (!copy) return fail_memory();
    char *parts[8];
    size_t np = 0;
    for (char *p = copy; p && np < 8;) {
        parts[np++] = p;
        char *slash = strchr(p, '/');
        if (!slash) break;
        *slash = 0;
        p = slash + 1;
    }
    if (np < 4 || strcmp(parts[2], "bench") != 0) {
        free(copy);
        return BX_OK;
    }
    BxJson *o = bx_json_new_object();
    if (!o) {
        free(copy);
        return fail_memory();
    }
    BxStatus st = BX_OK;
    for (size_t i = 0; i < bx_json_len(vars) && st == BX_OK; i++) {
        const char *k = bx_json_key_at(vars, i);
        const BxJson *v = bx_json_get(vars, k);
        BxJson *cp = NULL;
        char *dumped = NULL;
        if ((st = bx_json_dump(v, &dumped)) != BX_OK) break;
        st = bx_json_parse(dumped, &cp);
        bx_string_free(dumped);
        if (st == BX_OK) st = bx_json_set(o, k, cp);
    }
    if (st == BX_OK) st = bx_json_set_string(o, "home", parts[0]);
    if (st == BX_OK) st = bx_json_set_string(o, "owner", parts[1]);
    if (st == BX_OK) st = bx_json_set_string(o, "bench", parts[3]);
    free(copy);
    if (st != BX_OK) {
        bx_json_free(o);
        return st;
    }
    *filled = o;
    return BX_OK;
}

/* The RFC 6570 subset the catalogue uses: {name} and {?a,b}. A null optional is left out. Free *out with free(). */
static BxStatus expand_template(const char *tpl, const BxJson *given, char **out) {
    *out = NULL;
    BxJson *filled = NULL;
    BxStatus st = given ? from_address(given, &filled) : BX_OK;
    if (st != BX_OK) return st;
    const BxJson *vars = filled ? filled : given;
    Buf b = {0};
    const char *p = tpl;
    while (*p) {
        const char *open = strchr(p, '{');
        if (!open) {
            buf_str(&b, p);
            break;
        }
        buf_add(&b, p, (size_t)(open - p));
        const char *close = strchr(open, '}');
        if (!close) {
            buf_free(&b);
            bx_json_free(filled);
            return fail(BX_ARGUMENT, "%s is not a URI template", tpl);
        }
        size_t in_n = (size_t)(close - open - 1);
        char inner[256];
        if (in_n >= sizeof inner) {
            buf_free(&b);
            bx_json_free(filled);
            return fail(BX_ARGUMENT, "%s is not a URI template", tpl);
        }
        memcpy(inner, open + 1, in_n);
        inner[in_n] = 0;
        if (inner[0] == '?' || inner[0] == '&') {
            Buf pairs = {0};
            char *names = inner + 1;
            for (char *n = names; n;) {
                char *comma = strchr(n, ',');
                if (comma) *comma = 0;
                const BxJson *v = bx_json_get(vars, n);
                if (v && bx_json_type(v) != BX_JSON_NULL) {
                    char *txt = scalar_text(v);
                    if (!txt) {
                        buf_free(&pairs);
                        buf_free(&b);
                        bx_json_free(filled);
                        return fail_memory();
                    }
                    if (pairs.n) buf_ch(&pairs, '&');
                    buf_str(&pairs, n);
                    buf_ch(&pairs, '=');
                    escape_to(&pairs, txt);
                    free(txt);
                }
                n = comma ? comma + 1 : NULL;
            }
            if (pairs.n) {
                buf_ch(&b, inner[0]);
                buf_str(&b, pairs.p);
            }
            buf_free(&pairs);
        } else {
            const BxJson *v = bx_json_get(vars, inner);
            if (!v || bx_json_type(v) == BX_JSON_NULL) {
                buf_free(&b);
                bx_json_free(filled);
                return fail(BX_ARGUMENT, "the URI template %s needs %s", tpl, inner);
            }
            char *txt = scalar_text(v);
            if (!txt) {
                buf_free(&b);
                bx_json_free(filled);
                return fail_memory();
            }
            escape_to(&b, txt);
            free(txt);
        }
        p = close + 1;
    }
    bx_json_free(filled);
    *out = buf_take(&b);
    return *out ? BX_OK : fail_memory();
}

/* The final response on a request-scoped event stream: the message whose id is ours and which holds a result or an error;
 * notifications and other requests' responses before it are ignored. */
static BxStatus read_sse(const char *text, int64_t id, BxJson **out) {
    *out = NULL;
    Buf data = {0};
    const char *p = text;
    int last = 0;
    while (!last) {
        const char *nl = strchr(p, '\n');
        size_t n;
        if (nl) {
            n = (size_t)(nl - p);
        } else {
            n = strlen(p);
            last = 1;
        }
        size_t m = n;
        if (m && p[m - 1] == '\r') m--;
        if (m == 0 || last) {
            if (last && m) {
                /* an unterminated final line: take it, then the event ends */
                if (strncmp(p, "data:", 5) == 0) {
                    const char *d = p + 5;
                    while (d < p + m && *d == ' ') d++;
                    if (data.n) buf_ch(&data, '\n');
                    buf_add(&data, d, (size_t)(p + m - d));
                }
            }
            if (data.n) {
                BxJson *msg = NULL;
                if (bx_json_parse(data.p, &msg) == BX_OK) {
                    int ok = 0;
                    int64_t mid = bx_json_int(bx_json_get(msg, "id"), &ok);
                    if (ok && mid == id && (bx_json_get(msg, "result") || bx_json_get(msg, "error"))) {
                        buf_free(&data);
                        *out = msg;
                        return BX_OK;
                    }
                    bx_json_free(msg);
                }
            }
            data.n = 0;
            if (data.p) data.p[0] = 0;
        } else if (m >= 5 && strncmp(p, "data:", 5) == 0) {
            const char *d = p + 5;
            while (d < p + m && *d == ' ') d++;
            if (data.n) buf_ch(&data, '\n');
            buf_add(&data, d, (size_t)(p + m - d));
        }
        if (data.bad) {
            buf_free(&data);
            return fail_memory();
        }
        if (nl) p = nl + 1;
    }
    buf_free(&data);
    return fail(BX_IO, "the stream ended without a response");
}

/* ---- the client ------------------------------------------------------------------------------------------------ */

struct BxClient {
    char *url;
    char *token;
    char *catalogue_version;
    int64_t timeout_ms;
    int64_t id;
    /* The engine library's link door this client rides on (a key for another computer), 0 when none. */
    uint64_t link_id;
};

/* One request: the JSON-RPC message the server answered, whole (it holds result or error). */
static BxStatus rpc_once(BxClient *c, const char *method, BxJson *params, const char *name, int64_t timeout_ms, BxJson **msg_out) {
    *msg_out = NULL;
    int64_t id = ++c->id;
    BxJson *meta = bx_json_new_object();
    BxJson *info = bx_json_new_object();
    BxJson *caps = bx_json_new_object();
    if (!meta || !info || !caps) {
        bx_json_free(meta);
        bx_json_free(info);
        bx_json_free(caps);
        return fail_memory();
    }
    BxStatus st = bx_json_set_string(info, "name", BX_CLIENT_NAME);
    if (st == BX_OK) st = bx_json_set_string(info, "version", BX_CLIENT_VERSION);
    if (st == BX_OK) st = bx_json_set_string(meta, "io.modelcontextprotocol/protocolVersion", BX_PROTOCOL_VERSION);
    if (st == BX_OK) st = bx_json_set(meta, "io.modelcontextprotocol/clientInfo", info);
    else bx_json_free(info);
    if (st == BX_OK) st = bx_json_set(meta, "io.modelcontextprotocol/clientCapabilities", caps);
    else bx_json_free(caps);
    if (st != BX_OK) {
        bx_json_free(meta);
        return st;
    }
    if ((st = bx_json_set(params, "_meta", meta)) != BX_OK) return st;
    BxJson *body = bx_json_new_object();
    if (!body) return fail_memory();
    st = bx_json_set_string(body, "jsonrpc", "2.0");
    if (st == BX_OK) st = bx_json_set_int(body, "id", id);
    if (st == BX_OK) st = bx_json_set_string(body, "method", method);
    if (st != BX_OK) {
        bx_json_free(body);
        return st;
    }
    /* params stays the caller's: the body takes a copy by moving it in and taking it out again after the dump */
    char *text = NULL;
    {
        BxJson *p = params;
        /* dump a throwaway object that borrows params: write it by hand to avoid a deep copy */
        Buf b = {0};
        buf_str(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
        buf_fmt(&b, "%lld", (long long)id);
        buf_str(&b, ",\"method\":");
        quote_to(&b, method);
        buf_str(&b, ",\"params\":");
        int ok = json_write(&b, p);
        buf_ch(&b, '}');
        bx_json_free(body);
        if (!ok || b.bad) {
            int bad = b.bad;
            buf_free(&b);
            return bad ? fail_memory() : fail(BX_ARGUMENT, "an argument is a number that is not finite");
        }
        text = buf_take(&b);
        if (!text) return fail_memory();
    }
    char *mcp_name = header_value(name ? name : "");
    char auth[1100];
    snprintf(auth, sizeof auth, "Authorization: Bearer %s", c->token);
    if (!mcp_name) {
        free(text);
        return fail_memory();
    }
    char name_h[1200], method_h[200];
    snprintf(name_h, sizeof name_h, "Mcp-Name: %s", mcp_name);
    snprintf(method_h, sizeof method_h, "Mcp-Method: %s", method);
    free(mcp_name);
    const char *headers[] = {"Content-Type: application/json", "Accept: application/json, text/event-stream", "MCP-Protocol-Version: " BX_PROTOCOL_VERSION, method_h, auth, name_h, NULL};
    Response r;
    st = http_post(c->url, text, headers, timeout_ms, &r);
    free(text);
    if (st != BX_OK) return st;
    BxJson *msg = NULL;
    if (strncmp(r.content_type, "text/event-stream", 17) == 0) {
        st = read_sse(r.body, id, &msg);
    } else {
        st = bx_json_parse(r.body, &msg);
        if (st != BX_OK) st = fail(BX_RPC, "HTTP %d with no JSON-RPC body", r.status);
    }
    if (st != BX_OK) {
        response_free(&r);
        return st;
    }
    const BxJson *err = bx_json_get(msg, "error");
    if (err && bx_json_type(err) != BX_JSON_NULL) {
        int ok = 0;
        int64_t code = bx_json_int(bx_json_get(err, "code"), &ok);
        if (!ok) code = r.status;
        const char *m = bx_json_string(bx_json_get(err, "message"));
        set_error_kind(NULL, "[%lld] %s", (long long)code, m ? m : "");
        snprintf(bx_kind, sizeof bx_kind, "%lld", (long long)code);
        /* the busy wait rides along in the kind's neighbour: keep it for rpc() */
        int64_t after = 0;
        const BxJson *a = bx_json_get(bx_json_get(err, "data"), "retryAfterMs");
        if (a && bx_json_type(a) != BX_JSON_NULL) after = (int64_t)bx_json_number(a);
        if (code == BX_BUSY_CODE) snprintf(bx_kind, sizeof bx_kind, "busy:%lld", (long long)after);
        bx_json_free(msg);
        response_free(&r);
        return BX_RPC;
    }
    response_free(&r);
    *msg_out = msg;
    return BX_OK;
}

/* One request, sent again while Bentrix answers busy: it ran nothing. Answers the "result" member, moved out of the message. */
static BxStatus rpc(BxClient *c, const char *method, BxJson *params, const char *name, int64_t timeout_ms, BxJson **result_out) {
    *result_out = NULL;
    for (int attempt = 0;; attempt++) {
        BxJson *msg = NULL;
        BxStatus st = rpc_once(c, method, params, name, timeout_ms, &msg);
        if (st == BX_RPC && strncmp(bx_kind, "busy:", 5) == 0 && attempt < BX_BUSY_RETRIES) {
            int64_t ms = atoll(bx_kind + 5);
            if (ms <= 0) ms = 1000;
            if (ms > BX_BUSY_WAIT_MAX_MS) ms = BX_BUSY_WAIT_MAX_MS;
            sleep_ms(ms);
            /* _meta is set again by rpc_once: drop the old one so it does not repeat */
            bx_json_set(params, "_meta", bx_json_new_null());
            continue;
        }
        if (st != BX_OK) {
            /* a busy refusal that ran out of retries keeps its code as the kind */
            if (strncmp(bx_kind, "busy:", 5) == 0) snprintf(bx_kind, sizeof bx_kind, "%d", BX_BUSY_CODE);
            return st;
        }
        /* move "result" out of the message */
        const BxJson *res = bx_json_get(msg, "result");
        BxJson *copy = NULL;
        char *dumped = NULL;
        if (!res) {
            bx_json_free(msg);
            return fail(BX_RPC, "the answer holds neither a result nor an error");
        }
        st = bx_json_dump(res, &dumped);
        if (st == BX_OK) st = bx_json_parse(dumped, &copy);
        bx_string_free(dumped);
        bx_json_free(msg);
        if (st != BX_OK) return st;
        *result_out = copy;
        return BX_OK;
    }
}

static int64_t timeout_of(const BxClient *c) {
    return c->timeout_ms;
}

BxStatus bx_client_call(BxClient *c, const char *tool, const BxJson *args, BxJson **out) {
    if (out) *out = NULL;
    if (!c || !tool || !out) return fail(BX_ARGUMENT, "bx_client_call needs a client, a tool and an out-parameter");
    if (args && bx_json_type(args) != BX_JSON_OBJECT && bx_json_type(args) != BX_JSON_NULL) return fail(BX_ARGUMENT, "the arguments of %s are not an object", tool);
    BxJson *params = bx_json_new_object();
    if (!params) return fail_memory();
    BxStatus st = bx_json_set_string(params, "name", tool);
    if (st != BX_OK) {
        bx_json_free(params);
        return st;
    }
    /* arguments: a copy of the caller's object (or an empty one) */
    BxJson *copy = NULL;
    if (args && bx_json_type(args) == BX_JSON_OBJECT) {
        char *dumped = NULL;
        st = bx_json_dump(args, &dumped);
        if (st == BX_OK) st = bx_json_parse(dumped, &copy);
        bx_string_free(dumped);
        if (st != BX_OK) {
            bx_json_free(params);
            return st;
        }
    } else {
        copy = bx_json_new_object();
        if (!copy) {
            bx_json_free(params);
            return fail_memory();
        }
    }
    int64_t timeout = timeout_of(c);
    const BxJson *wait = bx_json_get(copy, "timeout_ms");
    if (wait && bx_json_type(wait) != BX_JSON_NULL) {
        int64_t w = (int64_t)bx_json_number(wait) + 1000 + BX_LONG_POLL_MARGIN_MS;
        if (w > timeout) timeout = w;
    }
    if ((st = bx_json_set(params, "arguments", copy)) != BX_OK) {
        bx_json_free(params);
        return st;
    }
    BxJson *res = NULL;
    st = rpc(c, "tools/call", params, tool, timeout, &res);
    bx_json_free(params);
    if (st != BX_OK) return st;
    const char *rtype = bx_json_string(bx_json_get(res, "resultType"));
    if (rtype && strcmp(rtype, "input_required") == 0) {
        bx_json_free(res);
        return fail(BX_REFUSED, "%s needs input this client cannot give; answer it in Bentrix's window", tool);
    }
    Buf text = {0};
    const BxJson *content = bx_json_get(res, "content");
    for (size_t i = 0; i < bx_json_len(content); i++) {
        const BxJson *part = bx_json_at(content, i);
        const char *t = bx_json_string(bx_json_get(part, "type"));
        const char *x = bx_json_string(bx_json_get(part, "text"));
        if (t && x && strcmp(t, "text") == 0) buf_str(&text, x);
    }
    if (text.bad) {
        buf_free(&text);
        bx_json_free(res);
        return fail_memory();
    }
    if (bx_json_bool(bx_json_get(res, "isError"), 0)) {
        const char *machine = bx_json_string(bx_json_get(bx_json_get(res, "_meta"), "bentrix/machine"));
        set_error_kind(machine, "%s: %s", tool, text.n ? text.p : "the tool failed");
        buf_free(&text);
        bx_json_free(res);
        return BX_REFUSED;
    }
    const BxJson *structured = bx_json_get(res, "structuredContent");
    BxJson *answer = NULL;
    if (structured && bx_json_type(structured) != BX_JSON_NULL) {
        char *dumped = NULL;
        st = bx_json_dump(structured, &dumped);
        if (st == BX_OK) st = bx_json_parse(dumped, &answer);
        bx_string_free(dumped);
    } else if (text.n && bx_json_parse(text.p, &answer) == BX_OK) {
        st = BX_OK;
    } else {
        answer = bx_json_new_object();
        st = answer ? BX_OK : fail_memory();
    }
    buf_free(&text);
    bx_json_free(res);
    if (st != BX_OK) {
        bx_json_free(answer);
        return st;
    }
    *out = answer;
    return BX_OK;
}

static BxStatus read_uri(BxClient *c, const char *uri, BxJson **out) {
    *out = NULL;
    BxJson *params = bx_json_new_object();
    if (!params) return fail_memory();
    BxStatus st = bx_json_set_string(params, "uri", uri);
    if (st != BX_OK) {
        bx_json_free(params);
        return st;
    }
    BxJson *res = NULL;
    st = rpc(c, "resources/read", params, uri, timeout_of(c), &res);
    bx_json_free(params);
    if (st != BX_OK) return st;
    const char *text = bx_json_string(bx_json_get(bx_json_at(bx_json_get(res, "contents"), 0), "text"));
    if (!text) {
        bx_json_free(res);
        return fail(BX_RPC, "%s answered no text content", uri);
    }
    st = bx_json_parse(text, out);
    bx_json_free(res);
    return st;
}

BxStatus bx_client_read_resource(BxClient *c, const char *uri_template, const BxJson *vars, BxJson **out) {
    if (out) *out = NULL;
    if (!c || !uri_template || !out) return fail(BX_ARGUMENT, "bx_client_read_resource needs a client, a template and an out-parameter");
    char *uri = NULL;
    BxStatus st = expand_template(uri_template, vars, &uri);
    if (st != BX_OK) return st;
    st = read_uri(c, uri, out);
    free(uri);
    return st;
}

BxStatus bx_client_read_pages(BxClient *c, const char *uri_template, const BxJson *vars, BxJson **out) {
    if (out) *out = NULL;
    if (!c || !uri_template || !out) return fail(BX_ARGUMENT, "bx_client_read_pages needs a client, a template and an out-parameter");
    char *uri = NULL;
    BxStatus st = expand_template(uri_template, vars, &uri);
    if (st != BX_OK) return st;
    BxJson *pages = bx_json_new_array();
    if (!pages) {
        free(uri);
        return fail_memory();
    }
    while (uri && *uri) {
        BxJson *page = NULL;
        st = read_uri(c, uri, &page);
        if (st != BX_OK) {
            free(uri);
            bx_json_free(pages);
            return st;
        }
        const char *next = bx_json_string(bx_json_get(page, "next"));
        char *next_uri = next ? dup_str(next) : NULL;
        if (next && !next_uri) {
            free(uri);
            bx_json_free(page);
            bx_json_free(pages);
            return fail_memory();
        }
        if ((st = bx_json_push(pages, page)) != BX_OK) {
            free(uri);
            free(next_uri);
            bx_json_free(pages);
            return st;
        }
        free(uri);
        uri = next_uri;
    }
    free(uri);
    *out = pages;
    return BX_OK;
}

BxStatus bx_client_wait(BxClient *c, const char *uri_template, const BxJson *vars, const char *after, int64_t timeout_ms, BxJson **out) {
    if (out) *out = NULL;
    if (!c || !uri_template || !out) return fail(BX_ARGUMENT, "bx_client_wait needs a client, a template and an out-parameter");
    char *uri = NULL;
    BxStatus st = expand_template(uri_template, vars, &uri);
    if (st != BX_OK) return st;
    BxJson *args = bx_json_new_object();
    if (!args) {
        free(uri);
        return fail_memory();
    }
    st = bx_json_set_string(args, "uri", uri);
    if (st == BX_OK) st = bx_json_set_int(args, "timeout_ms", timeout_ms > 0 ? timeout_ms : 30000);
    if (st == BX_OK && after && *after) st = bx_json_set_string(args, "after", after);
    free(uri);
    if (st != BX_OK) {
        bx_json_free(args);
        return st;
    }
    st = bx_client_call(c, "wait_for", args, out);
    bx_json_free(args);
    return st;
}

static long major_of(const char *v, int *ok) {
    const char *dot = strchr(v, '.');
    *ok = dot != NULL && dot != v;
    return *ok ? atol(v) : 0;
}

BxStatus bx_client_verify_catalogue(BxClient *c, const char *expected_version) {
    if (!c || !expected_version) return fail(BX_ARGUMENT, "bx_client_verify_catalogue needs a client and a version");
    BxJson *who = NULL;
    BxStatus st = bx_client_call(c, "agent_whoami", NULL, &who);
    if (st != BX_OK) return st;
    const char *server = bx_json_string(bx_json_get(who, "catalogue_version"));
    int ok1 = 0, ok2 = 0;
    long a = server ? major_of(server, &ok1) : 0, b = major_of(expected_version, &ok2);
    if (!ok1 || !ok2) {
        st = fail(BX_INCOMPATIBLE, "%s is not a version major.minor.patch", !ok1 ? (server ? server : "the server's catalogue version") : expected_version);
    } else if (a != b) {
        st = fail(BX_INCOMPATIBLE, "this SDK was generated from catalogue %s; the server's is %s", expected_version, server);
    }
    bx_json_free(who);
    return st;
}

/* ---- finding the running application, and pairing with it ------------------------------------------------------ */

static BxStatus read_file(const char *path, char **out) {
    *out = NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return fail(BX_NOT_RUNNING, "no readable %s", path);
    Buf b = {0};
    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) buf_add(&b, chunk, n);
    fclose(f);
    *out = buf_take(&b);
    return *out ? BX_OK : fail_memory();
}

#ifndef _WIN32
static int process_alive(int64_t pid) {
    if (pid <= 0) return 0;
    return kill((pid_t)pid, 0) == 0 || errno == EPERM;
}
#else
static int process_alive(int64_t pid) {
    if (pid <= 0) return 0;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED; /* alive, and not ours to open */
    DWORD code = 0;
    int alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}
#endif

static char *default_agents_dir(void) {
    char tmp[1024];
    const char *lad = getenv("LOCALAPPDATA");
    if (lad && *lad) {
        snprintf(tmp, sizeof tmp, "%s/BENTRIX/agents", lad);
        return dup_str(tmp);
    }
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(tmp, sizeof tmp, "%s/.local/share/bentrix/agents", home);
        return dup_str(tmp);
    }
    return dup_str("bentrix-agents");
}

/* The agents folder of the running application: the folder its pointer names, else the default. A signed-in Bentrix keeps
 * endpoint.json and local.secret in the account's own folder and writes agents-folder.json {folder, pid} (no secret) at the
 * well-known folder; the pointer is followed only while its process lives and the folder holds an endpoint file. */
BxStatus bx_client_agents_dir(char **out) {
    if (out) *out = NULL;
    if (!out) return fail(BX_ARGUMENT, "bx_client_agents_dir needs an out-parameter");
    char *well_known = default_agents_dir();
    if (!well_known) return fail_memory();
    char path[1400];
    snprintf(path, sizeof path, "%s/agents-folder.json", well_known);
    char *text = NULL;
    char saved_err[sizeof bx_err];
    snprintf(saved_err, sizeof saved_err, "%s", bx_err);
    if (read_file(path, &text) != BX_OK) {
        snprintf(bx_err, sizeof bx_err, "%s", saved_err);
        *out = well_known;
        return BX_OK;
    }
    BxJson *doc = NULL;
    if (bx_json_parse(text, &doc) == BX_OK) {
        const char *folder = bx_json_string(bx_json_get(doc, "folder"));
        int ok = 0;
        int64_t pid = bx_json_int(bx_json_get(doc, "pid"), &ok);
        if (folder && *folder && ok && process_alive(pid)) {
            char ep[1400];
            snprintf(ep, sizeof ep, "%s/endpoint.json", folder);
            FILE *f = fopen(ep, "rb");
            if (f) {
                fclose(f);
                char *dup = dup_str(folder);
                bx_json_free(doc);
                free(text);
                free(well_known);
                if (!dup) return fail_memory();
                *out = dup;
                return BX_OK;
            }
        }
    }
    bx_json_free(doc);
    free(text);
    *out = well_known;
    return BX_OK;
}

static BxStatus read_endpoint(const char *folder, char **url) {
    *url = NULL;
    char file[1400];
    snprintf(file, sizeof file, "%s/endpoint.json", folder);
    char *text = NULL;
    if (read_file(file, &text) != BX_OK) return fail(BX_NOT_RUNNING, "Bentrix is not running: there is no readable endpoint.json in %s", folder);
    BxJson *doc = NULL;
    BxStatus st = bx_json_parse(text, &doc);
    free(text);
    const char *u = st == BX_OK ? bx_json_string(bx_json_get(doc, "url")) : NULL;
    int ok = 0;
    int64_t pid = st == BX_OK ? bx_json_int(bx_json_get(doc, "pid"), &ok) : 0;
    if (!u || strncmp(u, "http://127.0.0.1:", 17) != 0 || !ok) {
        bx_json_free(doc);
        return fail(BX_NOT_RUNNING, "Bentrix is not running: %s is not an endpoint file", file);
    }
    if (!process_alive(pid)) {
        bx_json_free(doc);
        return fail(BX_NOT_RUNNING, "Bentrix is not running: %s is stale (process %lld has ended)", file, (long long)pid);
    }
    *url = dup_str(u);
    bx_json_free(doc);
    return *url ? BX_OK : fail_memory();
}

static BxStatus read_secret(const char *folder, char **secret) {
    *secret = NULL;
    char file[1400];
    snprintf(file, sizeof file, "%s/local.secret", folder);
    char *text = NULL;
    if (read_file(file, &text) != BX_OK) return fail(BX_PAIRING_REFUSED, "there is no readable local.secret in %s: Bentrix writes it at every start", folder);
    size_t n = strlen(text);
    while (n && isspace((unsigned char)text[n - 1])) text[--n] = 0;
    char *start = text;
    while (*start && isspace((unsigned char)*start)) start++;
    if (!*start) {
        free(text);
        return fail(BX_PAIRING_REFUSED, "local.secret is empty");
    }
    *secret = dup_str(start);
    free(text);
    return *secret ? BX_OK : fail_memory();
}

/* Present the secret to url/pair and answer the token. The secret travels in this one body. */
static BxStatus pair(const char *url, const char *secret, const char *name, char **token) {
    *token = NULL;
    BxJson *body = bx_json_new_object();
    BxJson *client = bx_json_new_object();
    if (!body || !client) {
        bx_json_free(body);
        bx_json_free(client);
        return fail_memory();
    }
    BxStatus st = bx_json_set_string(client, "name", name);
    if (st == BX_OK) st = bx_json_set_string(body, "secret", secret);
    if (st == BX_OK) st = bx_json_set(body, "client", client);
    else bx_json_free(client);
    char *text = NULL;
    if (st == BX_OK) st = bx_json_dump(body, &text);
    bx_json_free(body);
    if (st != BX_OK) return st;
    char base[512];
    snprintf(base, sizeof base, "%s", url);
    size_t bn = strlen(base);
    while (bn && base[bn - 1] == '/') base[--bn] = 0;
    char pair_url[560];
    snprintf(pair_url, sizeof pair_url, "%s/pair", base);
    const char *headers[] = {"Content-Type: application/json", NULL};
    Response r;
    st = http_post(pair_url, text, headers, BX_DEFAULT_TIMEOUT_MS, &r);
    bx_string_free(text);
    if (st != BX_OK) return st;
    BxJson *doc = NULL;
    if (bx_json_parse(r.body, &doc) != BX_OK) doc = NULL;
    if (r.status < 200 || r.status > 299) {
        const char *code = bx_json_string(bx_json_get(bx_json_get(doc, "error"), "code"));
        const char *msg = bx_json_string(bx_json_get(bx_json_get(doc, "error"), "message"));
        if (code && strcmp(code, "wrong_secret") == 0) st = fail(BX_PAIRING_REFUSED, "Bentrix refused the secret in the secret file: it writes a new secret at every start");
        else st = fail(BX_PAIRING_REFUSED, "Bentrix answered the pairing request with HTTP %d %s: %s", r.status, code ? code : "", msg ? msg : "");
        bx_json_free(doc);
        response_free(&r);
        return st;
    }
    const char *t = bx_json_string(bx_json_get(doc, "token"));
    if (!t || !*t) {
        bx_json_free(doc);
        response_free(&r);
        return fail(BX_PAIRING_REFUSED, "Bentrix answered the pairing request with no token");
    }
    *token = dup_str(t);
    bx_json_free(doc);
    response_free(&r);
    return *token ? BX_OK : fail_memory();
}

/* ---- a key for another computer: the engine library's link ---------------------------------------------------------------- */

/* A key for another computer (bxr_...) is never a bearer: the engine library (libbentrix) carries it over a sealed link and answers a loopback door, which this client then
 * speaks to like any Bentrix. The library is opened at run time - the file BENTRIX_FFI names, libbentrix in BENTRIX_FFI_DIR, on Windows Bentrix's own folder, the system's path -
 * so a program that never holds such a key needs it nowhere. */
typedef char *(*bx_link_open_fn)(const char *key, const char *host);
typedef int (*bx_link_close_fn)(uint64_t id);
typedef void (*bx_free_fn)(char *p);
typedef const char *(*bx_last_error_fn)(void);

static struct {
    bx_link_open_fn open;
    bx_link_close_fn close;
    bx_free_fn free;
    bx_last_error_fn last_error;
} engine_lib;

static int is_remote_key(const char *key) {
    while (key && isspace((unsigned char)*key)) key++;
    return key && strncmp(key, "bxr_", 4) == 0;
}

static void *engine_open(const char *file) {
#ifdef _WIN32
    return (void *)LoadLibraryA(file);
#else
    return dlopen(file, RTLD_NOW | RTLD_LOCAL);
#endif
}

static void *engine_symbol(void *h, const char *name) {
#ifdef _WIN32
    return (void *)GetProcAddress((HMODULE)h, name);
#else
    return dlsym(h, name);
#endif
}

static BxStatus engine_load(void) {
    if (engine_lib.open) return BX_OK;
#ifdef _WIN32
    const char *name = "libbentrix.dll";
#elif defined(__APPLE__)
    const char *name = "libbentrix.dylib";
#else
    const char *name = "libbentrix.so";
#endif
    char path[1024];
    const char *candidates[4] = {NULL, NULL, NULL, NULL};
    const char *file = getenv("BENTRIX_FFI"), *dir = getenv("BENTRIX_FFI_DIR");
    if (file && *file) candidates[0] = file;
    if (dir && *dir) {
        snprintf(path, sizeof path, "%s/%s", dir, name);
        candidates[1] = path;
    }
    candidates[2] = name;
    void *h = NULL;
    for (int i = 0; i < 3 && !h; i++)
        if (candidates[i]) h = engine_open(candidates[i]);
    if (!h) return fail(BX_NOT_RUNNING, "Bentrix's engine library (%s) was not found: a key for another computer is carried by it. It is installed with Bentrix; or set BENTRIX_FFI to the file, or BENTRIX_FFI_DIR to its folder", name);
    *(void **)(&engine_lib.free) = engine_symbol(h, "bx_free");
    *(void **)(&engine_lib.last_error) = engine_symbol(h, "bx_last_error");
    *(void **)(&engine_lib.close) = engine_symbol(h, "bx_link_close");
    *(void **)(&engine_lib.open) = engine_symbol(h, "bx_link_open");
    if (!engine_lib.open || !engine_lib.close || !engine_lib.free || !engine_lib.last_error) {
        engine_lib.open = NULL;
        return fail(BX_INCOMPATIBLE, "Bentrix's engine library does not hold keys for another computer: update Bentrix");
    }
    return BX_OK;
}

/* The link of `key`: its loopback door's url and bearer (heap strings) and its number. */
static BxStatus link_door(const char *key, char **url, char **token, uint64_t *id) {
    BxStatus st = engine_load();
    if (st != BX_OK) return st;
    char *said = engine_lib.open(key, NULL);
    if (!said) return fail(BX_ARGUMENT, "%s", engine_lib.last_error());
    BxJson *doc = NULL;
    if (bx_json_parse(said, &doc) != BX_OK) doc = NULL;
    const char *u = bx_json_string(bx_json_get(doc, "url")), *t = bx_json_string(bx_json_get(doc, "token"));
    if (!u || !t) {
        bx_json_free(doc);
        engine_lib.free(said);
        return fail(BX_IO, "the engine library's link answered something that is not a door");
    }
    *url = dup_str(u);
    *token = dup_str(t);
    *id = (uint64_t)bx_json_number(bx_json_get(doc, "id"));
    bx_json_free(doc);
    engine_lib.free(said);
    return (*url && *token) ? BX_OK : fail_memory();
}

BxStatus bx_client_connect(BxClient **out, const BxClientOptions *options) {
    if (out) *out = NULL;
    if (!out) return fail(BX_ARGUMENT, "bx_client_connect needs an out-parameter");
    BxClientOptions defaults = BX_CLIENT_OPTIONS_INIT;
    if (!options) options = &defaults;
    if (options->size == 0) return fail(BX_ARGUMENT, "the options were not initialised: declare them with BX_CLIENT_OPTIONS_INIT");
    char *url = NULL, *token = NULL, *folder = NULL, *secret = NULL;
    uint64_t link_id = 0;
    BxStatus st = BX_OK;
    const char *own_key = (options->size >= offsetof(BxClientOptions, key) + sizeof options->key && options->key && *options->key) ? options->key : getenv("BENTRIX_AGENT_KEY");
    if (!(options->url && options->token) && is_remote_key(own_key)) {
        st = link_door(own_key, &url, &token, &link_id);
    } else if (options->url && options->token) {
        url = dup_str(options->url);
        token = dup_str(options->token);
        if (!url || !token) st = fail_memory();
    } else {
        if (options->agents_folder) {
            folder = dup_str(options->agents_folder);
            if (!folder) st = fail_memory();
        } else {
            st = bx_client_agents_dir(&folder);
        }
        if (st == BX_OK) st = read_endpoint(folder, &url);
        // A key made on this computer (BENTRIX_AGENT_KEY) is the bearer itself: nothing is paired and local.secret is not read.
        const char *key = (options->size >= offsetof(BxClientOptions, key) + sizeof options->key && options->key && *options->key) ? options->key : getenv("BENTRIX_AGENT_KEY");
        if (st == BX_OK && key && *key) {
            token = dup_str(key);
            if (!token) st = fail_memory();
        } else {
            if (st == BX_OK) st = read_secret(folder, &secret);
            if (st == BX_OK) {
                const char *name = options->name;
                const char *env = getenv("BENTRIX_AGENT_NAME");
                st = pair(url, secret, name ? name : (env && *env ? env : BX_CLIENT_NAME), &token);
            }
        }
    }
    free(folder);
    free(secret);
    if (st != BX_OK) {
        free(url);
        free(token);
        return st;
    }
    BxClient *c = (BxClient *)calloc(1, sizeof *c);
    if (!c) {
        free(url);
        free(token);
        return fail_memory();
    }
    c->url = url;
    c->token = token;
    c->link_id = link_id;
    c->timeout_ms = options->timeout_ms == INT64_MIN ? BX_DEFAULT_TIMEOUT_MS : options->timeout_ms;
    c->catalogue_version = options->catalogue_version ? dup_str(options->catalogue_version) : NULL;
    if (options->catalogue_version && !c->catalogue_version) {
        bx_client_close(c);
        return fail_memory();
    }
    if (c->catalogue_version) {
        st = bx_client_verify_catalogue(c, c->catalogue_version);
        if (st != BX_OK) {
            bx_client_close(c);
            return st;
        }
    }
    *out = c;
    return BX_OK;
}

void bx_client_close(BxClient *c) {
    if (!c) return;
    if (c->link_id && engine_lib.close) engine_lib.close(c->link_id);
    free(c->url);
    free(c->token);
    free(c->catalogue_version);
    free(c);
}

const char *bx_client_url(const BxClient *c) {
    return c ? c->url : "";
}

/* ---- jobs ------------------------------------------------------------------------------------------------------ */

struct BxJob {
    BxClient *c;
    char *handle;
    BxJson *result; /* the answer of a call the server answered at once; NULL while a handle stands */
};

BxStatus bx_client_call_job(BxClient *c, const char *tool, const BxJson *args, BxJob **out) {
    if (out) *out = NULL;
    if (!c || !tool || !out) return fail(BX_ARGUMENT, "bx_client_call_job needs a client, a tool and an out-parameter");
    BxJson *raw = NULL;
    BxStatus st = bx_client_call(c, tool, args, &raw);
    if (st != BX_OK) return st;
    BxJob *job = (BxJob *)calloc(1, sizeof *job);
    if (!job) {
        bx_json_free(raw);
        return fail_memory();
    }
    job->c = c;
    const char *h = bx_json_string(bx_json_get(raw, "job"));
    if (bx_json_type(raw) == BX_JSON_OBJECT && bx_json_len(raw) == 1 && h) {
        job->handle = dup_str(h);
        bx_json_free(raw);
    } else {
        job->handle = dup_str("");
        job->result = raw;
    }
    if (!job->handle) {
        bx_job_free(job);
        return fail_memory();
    }
    *out = job;
    return BX_OK;
}

const char *bx_job_handle(const BxJob *job) {
    return job ? job->handle : "";
}

static BxStatus job_args(const BxJob *job, BxJson **args) {
    *args = bx_json_new_object();
    if (!*args) return fail_memory();
    BxStatus st = bx_json_set_string(*args, "job", job->handle);
    if (st != BX_OK) {
        bx_json_free(*args);
        *args = NULL;
    }
    return st;
}

BxStatus bx_job_wait(BxJob *job, int64_t timeout_ms, BxJson **out) {
    if (out) *out = NULL;
    if (!job || !out) return fail(BX_ARGUMENT, "bx_job_wait needs a job and an out-parameter");
    if (!*job->handle) {
        char *dumped = NULL;
        BxStatus st = bx_json_dump(job->result, &dumped);
        if (st == BX_OK) st = bx_json_parse(dumped, out);
        bx_string_free(dumped);
        return st;
    }
    int64_t deadline = timeout_ms > 0 ? now_ms() + timeout_ms : 0;
    for (;;) {
        BxJson *args = NULL, *status = NULL;
        BxStatus st = job_args(job, &args);
        if (st != BX_OK) return st;
        st = bx_client_call(job->c, "job_get", args, &status);
        bx_json_free(args);
        if (st != BX_OK) return st;
        const char *s = bx_json_string(bx_json_get(status, "status"));
        if (s && strcmp(s, "completed") == 0) {
            const BxJson *r = bx_json_get(status, "result");
            if (r && bx_json_type(r) != BX_JSON_NULL) {
                char *dumped = NULL;
                st = bx_json_dump(r, &dumped);
                if (st == BX_OK) st = bx_json_parse(dumped, out);
                bx_string_free(dumped);
            } else {
                *out = bx_json_new_object();
                st = *out ? BX_OK : fail_memory();
            }
            bx_json_free(status);
            return st;
        }
        if (s && (strcmp(s, "failed") == 0 || strcmp(s, "cancelled") == 0)) {
            const char *m = bx_json_string(bx_json_get(status, "message"));
            st = fail(BX_REFUSED, "job %s %s: %s", job->handle, s, m ? m : "");
            bx_json_free(status);
            return st;
        }
        if (timeout_ms > 0 && now_ms() >= deadline) {
            st = fail(BX_TIMEOUT, "job %s is still %s", job->handle, s ? s : "going");
            bx_json_free(status);
            return st;
        }
        bx_json_free(status);
        sleep_ms(500);
    }
}

BxStatus bx_job_cancel(BxJob *job) {
    if (!job) return fail(BX_ARGUMENT, "bx_job_cancel needs a job");
    if (!*job->handle) return BX_OK;
    BxJson *args = NULL, *ignored = NULL;
    BxStatus st = job_args(job, &args);
    if (st != BX_OK) return st;
    st = bx_client_call(job->c, "job_cancel", args, &ignored);
    bx_json_free(args);
    bx_json_free(ignored);
    return st;
}

void bx_job_free(BxJob *job) {
    if (!job) return;
    free(job->handle);
    bx_json_free(job->result);
    free(job);
}

/* ---- streams --------------------------------------------------------------------------------------------------- */

struct BxWatch {
    BxClient *c;
    char *uri;
    char *cursor;   /* the `next` of the last page, "" for none */
    BxJson *page;   /* the last page; its items are handed out one by one */
    size_t at;
    int done;
};

BxStatus bx_client_watch(BxClient *c, const char *uri_template, const BxJson *vars, const char *after, BxWatch **out) {
    if (out) *out = NULL;
    if (!c || !uri_template || !out) return fail(BX_ARGUMENT, "bx_client_watch needs a client, a template and an out-parameter");
    BxWatch *w = (BxWatch *)calloc(1, sizeof *w);
    if (!w) return fail_memory();
    w->c = c;
    BxStatus st = expand_template(uri_template, vars, &w->uri);
    if (st == BX_OK) {
        w->cursor = dup_str(after ? after : "");
        if (!w->cursor) st = fail_memory();
    }
    if (st != BX_OK) {
        bx_watch_close(w);
        return st;
    }
    *out = w;
    return BX_OK;
}

BxStatus bx_watch_next(BxWatch *w, int64_t timeout_ms, BxJson **out) {
    if (out) *out = NULL;
    if (!w || !out) return fail(BX_ARGUMENT, "bx_watch_next needs a watch and an out-parameter");
    if (timeout_ms <= 0) timeout_ms = 30000;
    for (;;) {
        /* an item left on the page already read */
        const BxJson *items = bx_json_get(w->page, "items");
        if (w->page && w->at < bx_json_len(items)) {
            const BxJson *item = bx_json_at(items, w->at++);
            char *dumped = NULL;
            BxStatus st = bx_json_dump(item, &dumped);
            if (st == BX_OK) st = bx_json_parse(dumped, out);
            bx_string_free(dumped);
            return st;
        }
        if (w->done) return fail(BX_DONE, "the stream ended: the workbench's clock went back behind the cursor");
        /* one wait: {items, next}; a call answered busy or expired is asked again, five times half a second apart */
        BxJson *args = bx_json_new_object();
        if (!args) return fail_memory();
        BxStatus st = bx_json_set_string(args, "uri", w->uri);
        if (st == BX_OK) st = bx_json_set_int(args, "timeout_ms", timeout_ms);
        if (st == BX_OK && *w->cursor) st = bx_json_set_string(args, "after", w->cursor);
        if (st != BX_OK) {
            bx_json_free(args);
            return st;
        }
        BxJson *page = NULL;
        for (int attempt = 0;; attempt++) {
            st = bx_client_call(w->c, "wait_for", args, &page);
            if (st == BX_REFUSED && (strcmp(bx_kind, "busy") == 0 || strcmp(bx_kind, "expired") == 0) && attempt < 4) {
                sleep_ms(500);
                continue;
            }
            break;
        }
        bx_json_free(args);
        if (st != BX_OK) return st;
        bx_json_free(w->page);
        w->page = page;
        w->at = 0;
        const char *next = bx_json_string(bx_json_get(page, "next"));
        if (next) {
            char *n = dup_str(next);
            if (!n) return fail_memory();
            free(w->cursor);
            w->cursor = n;
        }
        if (bx_json_bool(bx_json_get(page, "rewound"), 0)) w->done = 1;
        if (!(w->at < bx_json_len(bx_json_get(page, "items"))) && !w->done) {
            /* an empty page: nothing came in the wait */
            return fail(BX_TIMEOUT, "nothing arrived on %s within %lld ms", w->uri, (long long)timeout_ms);
        }
    }
}

const char *bx_watch_cursor(const BxWatch *w) {
    return w ? w->cursor : "";
}

void bx_watch_close(BxWatch *w) {
    if (!w) return;
    free(w->uri);
    free(w->cursor);
    bx_json_free(w->page);
    free(w);
}
