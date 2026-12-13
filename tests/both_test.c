/*
 * both_test.c - the engine library (libbentrix, bentrix.h) and the client (bentrix_client.h) in ONE program.
 *
 * The two share no symbol and no allocator: each has its own error store (bx_last_error / bx_client_last_error) and its
 * own releaser (bx_free / bx_string_free), and a string is freed by the library that made it. This program links both,
 * uses both, and fails when a failure of one shows in the other's words or when anything leaks.
 *
 *   both_test <empty directory> <agents folder of the stub>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bentrix.h"
#include "bentrix_client.h"

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAILED %d: %s\n", __LINE__, #cond);              \
            return 1;                                                        \
        }                                                                    \
    } while (0)

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: both_test <empty directory> <agents folder>\n");
        return 2;
    }
    /* the engine: a session, a tool answered, a tool refused */
    char *ws = NULL, *store = NULL;
    if (bx_make_tape(argv[1], &ws, &store) != 0) {
        fprintf(stderr, "FAILED bx_make_tape: %s\n", bx_last_error());
        return 1;
    }
    BxSession *s = bx_open(ws, store, "both-test");
    CHECK(s != NULL);
    char *state = bx_call(s, "get_state", NULL);
    CHECK(state != NULL && strlen(state) > 2);
    bx_free(state); /* the engine's string, the engine's releaser */
    char *nothing = bx_call(s, "no_such_tool_in_any_catalogue", NULL);
    CHECK(nothing == NULL);
    const char *engine_said = bx_last_error();
    CHECK(engine_said && *engine_said);
    char engine_copy[512];
    snprintf(engine_copy, sizeof engine_copy, "%s", engine_said);

    /* the client: a failure of its own, then a call to the stub */
    BxClientOptions bad = BX_CLIENT_OPTIONS_INIT;
    bad.agents_folder = "/nonexistent-agents-folder";
    BxClient *c = NULL;
    CHECK(bx_client_connect(&c, &bad) == BX_NOT_RUNNING);
    const char *client_said = bx_client_last_error();
    CHECK(client_said && strstr(client_said, "not running") != NULL);
    /* the client's failure did not touch the engine's words, and the engine's did not touch the client's */
    CHECK(strcmp(bx_last_error(), engine_copy) == 0);
    CHECK(strstr(bx_client_last_error(), engine_copy) == NULL);

    BxClientOptions good = BX_CLIENT_OPTIONS_INIT;
    good.agents_folder = argv[2];
    good.name = "both-test";
    CHECK(bx_client_connect(&c, &good) == BX_OK);
    BxJson *answer = NULL;
    CHECK(bx_client_call(c, "agent_whoami", NULL, &answer) == BX_OK);
    char *dumped = NULL;
    CHECK(bx_json_dump(answer, &dumped) == BX_OK);
    CHECK(strstr(dumped, "catalogue_version") != NULL);
    bx_string_free(dumped); /* the client's string, the client's releaser */
    bx_json_free(answer);
    bx_client_close(c);

    /* and the engine still answers after the client's whole life */
    char *again = bx_call(s, "get_state", NULL);
    CHECK(again != NULL);
    bx_free(again);
    bx_close(s);
    bx_free(ws);
    bx_free(store);
    printf("both=ok\n");
    return 0;
}
