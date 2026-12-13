/*
 * A stand-in for the engine library's two link doors (bx_link_open, bx_link_close), for keytest.c: it answers the door of a link it never makes, and writes what it was given
 * and told to the file BX_STUB_LOG names.
 *
 *   cc -std=c11 -fPIC -shared sdk/c/linkstub.c -o /tmp/bxstub/libbentrix.so
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void note(const char *what, const char *text) {
    const char *log = getenv("BX_STUB_LOG");
    if (!log) return;
    FILE *f = fopen(log, "a");
    if (!f) return;
    fprintf(f, "%s %s\n", what, text);
    fclose(f);
}

char *bx_link_open(const char *key, const char *host) {
    (void)host;
    note("opened", key);
    const char *said = "{\"id\":7,\"url\":\"http://127.0.0.1:9/mcp\",\"token\":\"door-token\"}";
    char *out = (char *)malloc(strlen(said) + 1);
    strcpy(out, said);
    return out;
}

int bx_link_close(uint64_t id) {
    char buf[32];
    snprintf(buf, sizeof buf, "%llu", (unsigned long long)id);
    note("closed", buf);
    return 0;
}

void bx_free(char *p) { free(p); }

const char *bx_last_error(void) { return "the stub failed"; }
