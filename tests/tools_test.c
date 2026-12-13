/*
 * tools_test.c - the generated tool layer (bentrix_tools.h) called through the client against the stub endpoint test_client.py
 * runs. The stub knows none of the real tools: it answers "unknown tool" and records what it was asked, so each case's status
 * is BX_RPC and the point is the request - the arguments the generated function put on the wire, and the ones it left off.
 *
 *   tools_test            (the stub's agents folder is found as a person's program finds it: HOME and LOCALAPPDATA)
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bentrix_tools.h"

#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            fprintf(stderr, "FAILED %d: %s (%s)\n", __LINE__, #cond, bx_client_last_error());  \
            exit(1);                                                                          \
        }                                                                                     \
    } while (0)

static void say(const char *name, BxStatus st) {
    printf("%s=%s\n", name, bx_status_str(st));
    if (st != BX_OK) printf("%s.error=%s\n", name, bx_client_last_error());
}

int main(void) {
    BxClient *c = NULL;
    CHECK(bx_connect(&c, "tools-test") == BX_OK); 
    BxJson *out = (BxJson *)0x1;

    /* no options: only the required arguments travel */
    say("market_plain", bx_order_market(c, "bentrix://home/owner/bench/b1", "EURUSD", "buy", 0.1, NULL, &out));
    CHECK(out == NULL);

    /* options: what is set travels, what is absent does not */
    BxOrderMarketOptions o = BX_ORDER_MARKET_OPTIONS_INIT;
    o.sl = 1.0950;
    o.tag = "scalp";
    say("market_options", bx_order_market(c, "b", "EURUSD", "sell", 0.5, &o, &out));
    /* a zero is a value: sl 0 removes a stop */
    o.sl = 0.0;
    o.group = 7;
    say("market_zero", bx_order_market(c, "b", "EURUSD", "sell", 0.5, &o, &out));
    /* a struct from an older header: its size ends before sl, so sl and everything after it read as absent */
    BxOrderMarketOptions old = BX_ORDER_MARKET_OPTIONS_INIT;
    old.sl = 9.0;
    old.tag = "kept";
    old.size = offsetof(BxOrderMarketOptions, sl);
    say("market_old_struct", bx_order_market(c, "b", "EURUSD", "buy", 1.0, &old, &out));
    /* options declared without the macro are refused, and so is a required string that is NULL */
    BxOrderMarketOptions bare;
    memset(&bare, 0, sizeof bare);
    say("market_bare", bx_order_market(c, "b", "EURUSD", "buy", 1.0, &bare, &out));
    say("market_null_symbol", bx_order_market(c, "b", NULL, "buy", 1.0, NULL, &out));

    /* lists: counted strings and numbers */
    const char *keys[] = {"alpha", "beta\n\"q\""};
    say("keys", bx_keys_set(c, "add", keys, 2, NULL, &out));
    const double input[] = {1.5, -2.0, 0.25};
    say("infer", bx_model_infer(c, "m1", input, 3, &out));
    say("infer_empty", bx_model_infer(c, "m1", NULL, 0, &out));
    say("infer_dangling", bx_model_infer(c, "m1", NULL, 2, &out));

    /* a flag and a string option on a tool */
    BxBenchMatrixOptions m = BX_BENCH_MATRIX_OPTIONS_INIT;
    m.dry_run = 1;
    m.family = "robustness";
    say("matrix", bx_bench_matrix(c, "b", &m, &out));
    m.dry_run = 0;
    say("matrix_false", bx_bench_matrix(c, "b", &m, &out));

    /* a tool with no arguments */
    say("whoami", bx_agent_whoami(c, &out));
    CHECK(out != NULL);
    bx_json_free(out);
    out = NULL;

    /* a resource by the workbench's address, and an option of it */
    say("resource", bx_read_data_bars(c, "bentrix://home/owner/bench/b1", "EURUSD", "H1", NULL, &out));
    say("pages", bx_read_data_bars_pages(c, "bentrix://home/owner/bench/b1", "EURUSD", "H1", NULL, &out));

    /* an event waited on once, and as a stream */
    say("wait", bx_wait_agent_log(c, "a1", "c5", 200, &out));
    if (out) {
        say("wait_items", bx_json_len(bx_json_get(out, "items")) > 0 ? BX_OK : BX_ARGUMENT);
        bx_json_free(out);
        out = NULL;
    }
    BxWatch *w = NULL;
    CHECK(bx_watch_agent_log(c, "a1", NULL, &w) == BX_OK);
    CHECK(w != NULL);
    bx_watch_close(w);

    /* a long operation answers a job (the stub knows no such tool: the failure is its refusal) */
    BxJob *job = (BxJob *)0x1;
    say("task", bx_feedback_report(c, "bug", "it broke", &job));
    CHECK(job == NULL);

    /* the tool whose natural name belongs to the client's job handle */
    say("tool_job_cancel", bx_tool_job_cancel(c, "j9", &out));

    bx_client_close(c);
    return 0;
}
