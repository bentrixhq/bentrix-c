/*
 * A key is the bearer and pairs with nothing: with an endpoint file and NO local.secret, bx_client_connect presents BENTRIX_AGENT_KEY as the token. There is no server at
 * the endpoint, so a connect that tried to pair would fail.
 *
 *   cc -std=c11 -fPIC -shared sdk/c/linkstub.c -o /tmp/bxstub/libbentrix.so
 *   cc -std=c11 -I sdk/c sdk/c/bentrix_client.c sdk/c/keytest.c -lm -ldl -o keytest && BENTRIX_FFI_DIR=/tmp/bxstub ./keytest
 *
 * By hand it needs BENTRIX_FFI_DIR to name the stub (and BENTRIX_FFI unset); ctest runs it with the stub built beside it and its own environment naming it (CMakeLists.txt), so a library
 * of the machine's own can not change what it tests - a real libbentrix refuses the fake key.
 *
 * Mutation: bx_client_connect pairing though it holds a key -> the first check red (local.secret is missing).
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define GETPID _getpid
#else
#include <sys/stat.h>
#include <unistd.h>
#define GETPID getpid
#endif

#include "bentrix_client.h"

static int failed = 0;
#define CHECK(c, what)                                  \
    do {                                                \
        if (!(c)) {                                     \
            fprintf(stderr, "FAILED: %s\n", what);      \
            failed++;                                   \
        }                                               \
    } while (0)

static void put_env(const char *name, const char *value) {
#ifdef _WIN32
    char buf[256];
    snprintf(buf, sizeof buf, "%s=%s", name, value);
    _putenv(buf);
#else
    setenv(name, value, 1);
#endif
}

int main(void) {
    char dir[256];
    snprintf(dir, sizeof dir, "bx-c-key-%d", (int)GETPID());
#ifdef _WIN32
    _mkdir(dir);
#else
    mkdir(dir, 0700);
#endif
    char path[300];
    snprintf(path, sizeof path, "%s/endpoint.json", dir);
    FILE *f = fopen(path, "w");
    if (!f) return 2;
    fprintf(f, "{\"url\":\"http://127.0.0.1:1/mcp\",\"pid\":%d}", (int)GETPID());
    fclose(f);

    BxClientOptions opts = BX_CLIENT_OPTIONS_INIT;
    opts.agents_folder = dir;
    BxClient *c = NULL;
    put_env("BENTRIX_AGENT_KEY", "bxk_env");
    CHECK(bx_client_connect(&c, &opts) == BX_OK && c != NULL, "the environment's key did not connect without a pairing");
    if (c) bx_client_close(c);
    c = NULL;
    put_env("BENTRIX_AGENT_KEY", "");
    CHECK(bx_client_connect(&c, &opts) != BX_OK, "no key paired though there is no local.secret to pair with");
    opts.key = "bxk_explicit";
    CHECK(bx_client_connect(&c, &opts) == BX_OK && c != NULL, "an explicit key did not connect without a pairing");
    if (c) bx_client_close(c);
    c = NULL;
#ifndef _WIN32
    /* A key for another computer goes to the engine library's link and never becomes a bearer: with the library stood in for by linkstub.c, the client is made to the door the stub
     * answers, the key reaches the library whole, and closing the client closes the door. */
    {
        const char *log = getenv("BX_STUB_LOG");
        if (log) remove(log); /* the stub's log is this run's own: what it was told is read back below */
        char key[200];
        snprintf(key, sizeof key, "bxr_%0135d", 0);
        BxClientOptions ropts = BX_CLIENT_OPTIONS_INIT;
        ropts.agents_folder = "bx-c-key-nowhere";
        ropts.key = key;
        put_env("BENTRIX_AGENT_KEY", "");
        BxClient *rc = NULL;
        CHECK(bx_client_connect(&rc, &ropts) == BX_OK && rc != NULL, "a key for another computer did not connect through the engine library's link");
        CHECK(rc && strcmp(bx_client_url(rc), "http://127.0.0.1:9/mcp") == 0, "the client was not made to the link's door");
        if (rc) bx_client_close(rc);
        if (log) {
            FILE *l = fopen(log, "r");
            char seen[400] = "";
            if (l) {
                size_t n = fread(seen, 1, sizeof seen - 1, l);
                seen[n] = 0;
                fclose(l);
            }
            CHECK(strstr(seen, key) != NULL, "the key did not reach the engine library whole");
            CHECK(strstr(seen, "closed 7") != NULL, "closing the client did not close the link's door");
        }
        /* The environment's key is carried the same way. */
        ropts.key = NULL;
        put_env("BENTRIX_AGENT_KEY", key);
        CHECK(bx_client_connect(&rc, &ropts) == BX_OK && rc != NULL, "the environment's key for another computer did not connect through the link");
        if (rc) bx_client_close(rc);
    }
#endif
    remove(path);
    rmdir(dir);
    puts(failed == 0 ? "ok" : "failed");
    return failed == 0 ? 0 : 1;
}
