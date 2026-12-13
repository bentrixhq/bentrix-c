/*
 * The C MCP client's walk against a running Bentrix (bentrix --serve over the CI tape): it finds the application and pairs
 * with nothing typed, reads its state through the generated surface, reads a resource by its template, and runs the same
 * Gym episode every binding runs - through the agents' tools, over the wire - printed as JSON for
 * sdk/python/tests/test_crosslang.py.
 *
 *   cc -std=c11 -I sdk/c sdk/c/bentrix_client.c sdk/c/bentrix_tools.c sdk/c/mcpwalk.c -lm -o mcpwalk     (Windows: link ws2_32)
 *   LOCALAPPDATA=<the serve's> ./mcpwalk
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bentrix_tools.h"

#define STEPS 12

#define CHECK(cond, what)                                                                    \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            fprintf(stderr, "FAILED: %s (%s)\n", what, bx_client_last_error());              \
            return 1;                                                                        \
        }                                                                                    \
    } while (0)

#define OK(call) CHECK((call) == BX_OK, #call)

/* A text kept past the answer it was read from. */
static char *kept(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

int main(void) {
    static const int64_t actions[STEPS] = {1, 1, 2, 0, 2, 2, 1, 0, 1, 2, 0, 1};
    BxClient *c = NULL;
    OK(bx_connect(&c, "c-walk"));

    BxJson *state = NULL;
    OK(bx_get_state(c, NULL, &state));
    const BxJson *first = bx_json_at(bx_json_get(bx_json_at(bx_json_get(state, "laboratories"), 0), "benches"), 0);
    const char *uri = first ? bx_json_string(bx_json_get(first, "uri")) : NULL;
    CHECK(uri != NULL, "the state names a workbench");
    char *bench = kept(uri);
    bx_json_free(state);

    BxJson *book = NULL;
    OK(bx_read_trade_book(c, bench, &book));
    const BxJson *positions = bx_json_get(book, "positions");
    CHECK(bx_json_type(positions) == BX_JSON_ARRAY, "the book did not read");
    bx_json_free(book);

    BxJson *none = NULL;
    BxStatus unknown = bx_client_call(c, "no_such_tool", NULL, &none);
    CHECK(unknown != BX_OK && strstr(bx_client_last_error(), "no_such_tool") != NULL, "a refusal did not say its tool");
    bx_json_free(none);

    BxEnvMakeOptions make = BX_ENV_MAKE_OPTIONS_INIT;
    make.interval = "H1";
    make.window = 8;
    make.episode = "window";
    make.episode_bars = 12;
    BxJson *made = NULL;
    OK(bx_env_make(c, bench, &make, &made));
    char *env = kept(bx_json_string(bx_json_get(made, "env")));
    bx_json_free(made);

    BxEnvResetOptions reset = BX_ENV_RESET_OPTIONS_INIT;
    reset.seed = 5;
    BxJson *start = NULL;
    OK(bx_env_reset(c, env, &reset, &start));
    const BxJson *market = bx_json_get(bx_json_get(start, "obs"), "market");
    CHECK(market != NULL && bx_json_len(market) == 8, "the observation is not shaped as declared");
    const BxJson *info = bx_json_get(start, "info");
    int64_t start_ms = (int64_t)bx_json_number(bx_json_get(info, "start_ms"));
    char *hashes[STEPS + 1];
    double rewards[STEPS];
    size_t steps = 0, n_hashes = 0;
    hashes[n_hashes++] = kept(bx_json_string(bx_json_get(info, "ledger_hash")));
    bx_json_free(start);

    for (size_t i = 0; i < STEPS; i++) {
        BxJson *action = bx_json_new_int(actions[i]);
        BxJson *s = NULL;
        BxStatus st = bx_env_step(c, env, action, &s);
        bx_json_free(action);
        CHECK(st == BX_OK, "an environment's step");
        rewards[steps++] = bx_json_number(bx_json_get(s, "reward"));
        hashes[n_hashes++] = kept(bx_json_string(bx_json_get(bx_json_get(s, "info"), "ledger_hash")));
        int over = bx_json_bool(bx_json_get(s, "terminated"), 0) || bx_json_bool(bx_json_get(s, "truncated"), 0);
        bx_json_free(s);
        if (over) break;
    }
    BxJson *closed = NULL;
    OK(bx_env_close(c, env, &closed));
    bx_json_free(closed);

    /* A tool's own refusal (isError), not a request the wire refused. */
    BxJson *again = bx_json_new_int(0);
    BxJson *after = NULL;
    BxStatus refused = bx_env_step(c, env, again, &after);
    bx_json_free(again);
    CHECK(refused == BX_REFUSED && strstr(bx_client_last_error(), "No environment") != NULL, "a closed environment's step was not refused in its words");
    bx_json_free(after);

    int distinct = 0;
    for (size_t i = 1; i < n_hashes; i++) distinct = distinct || strcmp(hashes[i], hashes[0]) != 0;
    CHECK(distinct, "the episode traded nothing");

    /* A reward is written in the shortest of 15 or 17 digits that reads back as the same double. */
    printf("{\"start_ms\": %lld, \"rewards\": [", (long long)start_ms);
    for (size_t i = 0; i < steps; i++) {
        char text[40];
        snprintf(text, sizeof text, "%.15g", rewards[i]);
        if (strtod(text, NULL) != rewards[i]) snprintf(text, sizeof text, "%.17g", rewards[i]);
        printf("%s%s", i ? ", " : "", text);
    }
    printf("], \"hashes\": [");
    for (size_t i = 0; i < n_hashes; i++) printf("%s\"%s\"", i ? ", " : "", hashes[i]);
    printf("]}\nPASS\n");

    for (size_t i = 0; i < n_hashes; i++) free(hashes[i]);
    free(env);
    free(bench);
    bx_client_close(c);
    return 0;
}
