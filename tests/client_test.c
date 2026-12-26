/*
 * client_test.c - the C client's own tests, one binary with a mode per case.
 *
 *   client_test json                          the JSON value: reading, writing, refusing
 *   client_test wire <agents-folder> <uri>    every runtime path against the stub endpoint test_client.py runs
 *   client_test connect <agents-folder> [catalogue-version]
 *   client_test direct <url> <token> <case>   busy / busy_exhausted / timeout / unreachable
 *
 * Each mode prints "name=value" lines that test_client.py reads and asserts; a mode that cannot go on says
 * "FAILED <line>: <what>" on stderr and exits 1. Built with -Wall -Wextra -Wpedantic -Werror, under the sanitizers.
 */
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bentrix_client.h"

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            fprintf(stderr, "FAILED %d: %s (%s)\n", __LINE__, #cond, bx_client_last_error()); \
            exit(1);                                                                         \
        }                                                                                    \
    } while (0)

static void say_status(const char *name, BxStatus st) {
    printf("%s=%s\n", name, bx_status_str(st));
    if (st != BX_OK) {
        printf("%s.error=%s\n", name, bx_client_last_error());
        printf("%s.kind=%s\n", name, bx_client_last_error_kind());
    }
}

static void say_json(const char *name, const BxJson *j) {
    char *s = NULL;
    CHECK(bx_json_dump(j, &s) == BX_OK);
    printf("%s=%s\n", name, s);
    bx_string_free(s);
}

/* ---- json ------------------------------------------------------------------------------------------------------ */

static BxJson *parse_ok(const char *text) {
    BxJson *j = NULL;
    CHECK(bx_json_parse(text, &j) == BX_OK);
    CHECK(j != NULL);
    return j;
}

static void round_trip(const char *text, const char *expected) {
    BxJson *j = parse_ok(text);
    char *out = NULL;
    CHECK(bx_json_dump(j, &out) == BX_OK);
    if (strcmp(out, expected) != 0) {
        fprintf(stderr, "FAILED round trip of %s: wrote %s, expected %s\n", text, out, expected);
        exit(1);
    }
    bx_string_free(out);
    bx_json_free(j);
}

static void refuses(const char *text) {
    BxJson *j = (BxJson *)0x1;
    BxStatus st = bx_json_parse(text, &j);
    if (st == BX_OK || j != NULL) {
        fprintf(stderr, "FAILED a text that is not JSON was read: %s\n", text);
        exit(1);
    }
    CHECK(st == BX_IO);
}

/* **A number is the same under a locale that writes 1,5** (2026-12-25): a program whose window's toolkit called setlocale wrote "1,5" - no JSON number,
 * and two in an array - and read 1.5 as 1. Skipped, and said, where this computer has no such locale. */
static void under_a_comma(void) {
    const char *names[] = {"de_DE.UTF-8", "de_DE.utf8", "de_DE", "fr_FR.UTF-8", "German_Germany.1252"};
    const char *on = NULL;
    for (size_t i = 0; i < sizeof names / sizeof *names && !on; i++) on = setlocale(LC_NUMERIC, names[i]);
    if (on && strcmp(localeconv()->decimal_point, ",") == 0) {
        round_trip("[1.5,-0.00001,1e+30,2103.103]", "[1.5,-1e-05,1e+30,2103.103]");
        BxJson *j = parse_ok("1.0305");
        CHECK(bx_json_number(j) == 1.0305);
        bx_json_free(j);
        printf("comma=%s\n", on);
    } else {
        printf("comma=none on this computer\n");
    }
    setlocale(LC_NUMERIC, "C");
}

static int mode_json(void) {
    under_a_comma();
    round_trip("{\"a\":1,\"b\":[true,false,null],\"c\":\"x\"}", "{\"a\":1,\"b\":[true,false,null],\"c\":\"x\"}");
    round_trip(" [ 1 , 2.5 , -3 , 1e3 ] ", "[1,2.5,-3,1000]");
    /* a whole number stays whole beyond 2^53; a fraction keeps its bits */
    round_trip("[9007199254740993,-9223372036854775808,9223372036854775807]", "[9007199254740993,-9223372036854775808,9223372036854775807]");
    round_trip("[0.1,1.1,123456.789,5e-324,1.7976931348623157e308]", "[0.1,1.1,123456.789,4.94065645841247e-324,1.7976931348623157e+308]");
    /* escapes, a surrogate pair, and a control character written back as an escape */
    round_trip("\"a\\nb\\t\\\"\\\\\\/\"", "\"a\\nb\\t\\\"\\\\/\"");
    round_trip("\"\\ud83d\\ude00\"", "\"\xF0\x9F\x98\x80\"");
    round_trip("\"\\u0001\"", "\"\\u0001\"");
    round_trip("\"caf\xC3\xA9\"", "\"caf\xC3\xA9\"");
    /* a number too wide for 64 bits is a double */
    {
        BxJson *j = parse_ok("123456789012345678901234567890");
        CHECK(bx_json_type(j) == BX_JSON_DOUBLE);
        CHECK(fabs(bx_json_number(j) - 1.2345678901234568e29) < 1e14);
        bx_json_free(j);
    }
    refuses("");
    refuses("{");
    refuses("[1,");
    refuses("{\"a\" 1}");
    refuses("{1:2}");
    refuses("\"abc");
    refuses("\"\\ud83d\"");
    refuses("\"\\ude00\"");
    refuses("\"\\x\"");
    refuses("01x");
    refuses("1 2");
    refuses("-");
    refuses("1.");
    refuses("tru");
    /* nesting is bounded: 256 deep reads, 257 does not, and neither crashes */
    {
        char deep[600];
        size_t n = 0;
        for (int i = 0; i < 256; i++) deep[n++] = '[';
        for (int i = 0; i < 256; i++) deep[n++] = ']';
        deep[n] = 0;
        BxJson *j = parse_ok(deep);
        bx_json_free(j);
        n = 0;
        for (int i = 0; i < 257; i++) deep[n++] = '[';
        for (int i = 0; i < 257; i++) deep[n++] = ']';
        deep[n] = 0;
        refuses(deep);
    }
    /* reading */
    {
        BxJson *j = parse_ok("{\"i\":7,\"d\":2.5,\"w\":3.0,\"s\":\"x\",\"b\":true,\"a\":[10,20],\"n\":null}");
        int ok = 0;
        CHECK(bx_json_type(j) == BX_JSON_OBJECT && bx_json_len(j) == 7);
        CHECK(bx_json_int(bx_json_get(j, "i"), &ok) == 7 && ok);
        CHECK(bx_json_int(bx_json_get(j, "w"), &ok) == 3 && ok);  /* 3.0 is a whole number */
        bx_json_int(bx_json_get(j, "d"), &ok);
        CHECK(!ok);                                                 /* 2.5 is not */
        CHECK(bx_json_number(bx_json_get(j, "d")) == 2.5);
        CHECK(isnan(bx_json_number(bx_json_get(j, "s"))));
        CHECK(strcmp(bx_json_string(bx_json_get(j, "s")), "x") == 0);
        CHECK(bx_json_string(bx_json_get(j, "i")) == NULL);
        CHECK(bx_json_bool(bx_json_get(j, "b"), 0) == 1 && bx_json_bool(bx_json_get(j, "s"), 7) == 7);
        CHECK(bx_json_len(bx_json_get(j, "a")) == 2 && bx_json_int(bx_json_at(bx_json_get(j, "a"), 1), &ok) == 20);
        CHECK(bx_json_at(bx_json_get(j, "a"), 2) == NULL && bx_json_get(j, "absent") == NULL);
        CHECK(bx_json_type(bx_json_get(j, "n")) == BX_JSON_NULL);
        CHECK(strcmp(bx_json_key_at(j, 0), "i") == 0 && bx_json_key_at(j, 7) == NULL);
        CHECK(bx_json_type(NULL) == BX_JSON_NULL && bx_json_len(NULL) == 0);
        bx_json_free(j);
    }
    /* writing: an argument not given (null) is absent from an object, never null; a number that is not finite is refused */
    {
        BxJson *o = bx_json_new_object();
        CHECK(o != NULL);
        CHECK(bx_json_set_string(o, "name", "a\"b") == BX_OK);
        CHECK(bx_json_set_int(o, "n", -5) == BX_OK);
        CHECK(bx_json_set_number(o, "x", 0.25) == BX_OK);
        CHECK(bx_json_set_bool(o, "f", 0) == BX_OK);
        CHECK(bx_json_set(o, "skipped", bx_json_new_null()) == BX_OK);
        CHECK(bx_json_set_int(o, "n", 6) == BX_OK); /* the same key again replaces */
        BxJson *arr = bx_json_new_array();
        CHECK(bx_json_push(arr, bx_json_new_int(1)) == BX_OK && bx_json_push(arr, bx_json_new_string("two")) == BX_OK);
        CHECK(bx_json_set(o, "arr", arr) == BX_OK);
        char *s = NULL;
        CHECK(bx_json_dump(o, &s) == BX_OK);
        CHECK(strcmp(s, "{\"name\":\"a\\\"b\",\"n\":6,\"x\":0.25,\"f\":false,\"arr\":[1,\"two\"]}") == 0);
        bx_string_free(s);
        CHECK(bx_json_set_number(o, "bad", NAN) == BX_OK);
        BxStatus st = bx_json_dump(o, &s);
        CHECK(st == BX_ARGUMENT && s == NULL);
        CHECK(bx_json_set(NULL, "k", bx_json_new_null()) == BX_ARGUMENT);   /* takes ownership even when refusing */
        CHECK(bx_json_push(o, bx_json_new_null()) == BX_ARGUMENT);
        CHECK(bx_json_set_string(o, "k", NULL) == BX_ARGUMENT);
        bx_json_free(o);
    }
    bx_json_free(NULL);
    bx_string_free(NULL);
    printf("json=ok\n");
    return 0;
}

/* ---- wire ------------------------------------------------------------------------------------------------------ */

static BxClient *connect_to(const char *folder, const char *catalogue) {
    BxClientOptions o = BX_CLIENT_OPTIONS_INIT;
    o.agents_folder = folder;
    o.name = "c-test";
    o.catalogue_version = catalogue;
    BxClient *c = NULL;
    BxStatus st = bx_client_connect(&c, &o);
    if (st != BX_OK) {
        say_status("connect", st);
        exit(1);
    }
    CHECK(c != NULL);
    return c;
}

static int mode_wire(const char *folder, const char *stream_uri) {
    BxClient *c = connect_to(folder, "1.0.0");
    printf("url_has_port=%d\n", strncmp(bx_client_url(c), "http://127.0.0.1:", 17) == 0);
    BxJson *out = NULL;
    BxJson *args = NULL;

    CHECK(bx_client_call(c, "agent_whoami", NULL, &out) == BX_OK);
    say_json("whoami", out);
    bx_json_free(out);

    /* a response to some other request rides the event stream first: the client must take its own */
    args = bx_json_new_object();
    CHECK(bx_json_set_string(args, "lab", "sse") == BX_OK);
    CHECK(bx_client_call(c, "fx_bench_create", args, &out) == BX_OK);
    say_json("create_sse", out);
    bx_json_free(out);
    bx_json_free(args);

    args = bx_json_new_object();
    CHECK(bx_json_set_int(args, "n", 3) == BX_OK);
    CHECK(bx_json_set_string(args, "unit", "ünïcode ✓") == BX_OK); /* a non-ASCII value: only a header carries it as the sentinel */
    CHECK(bx_json_set(args, "left_out", bx_json_new_null()) == BX_OK);
    CHECK(bx_client_call(c, "fx_replay_step", args, &out) == BX_OK);
    say_json("step", out);
    bx_json_free(out);
    bx_json_free(args);

    BxStatus st = bx_client_call(c, "fx_fail", NULL, &out);
    say_status("refused", st);
    CHECK(out == NULL);
    st = bx_client_call(c, "fx_ask", NULL, &out);
    say_status("asks", st);
    st = bx_client_call(c, "fx_unknown", NULL, &out);
    say_status("unknown", st);
    CHECK(out == NULL);

    /* a resource with a continuation: the pages are followed to the last */
    {
        BxJson *vars = bx_json_new_object();
        CHECK(bx_json_set_string(vars, "bench", "bentrix://home/owner/bench/b1") == BX_OK);
        CHECK(bx_client_read_pages(c, "bentrix://{home}/{owner}/bench/{bench}/journal{?after}", vars, &out) == BX_OK);
        say_json("pages", out);
        bx_json_free(out);
        CHECK(bx_client_read_resource(c, "bentrix://{home}/{owner}/bench/{bench}/journal", vars, &out) == BX_OK);
        say_json("read_resource", out);
        bx_json_free(out);
        bx_json_free(vars);
        vars = bx_json_new_object();
        CHECK(bx_client_read_resource(c, "bentrix://x/{bench}/journal", vars, &out) == BX_ARGUMENT);
        say_status("template_missing", BX_ARGUMENT);
        bx_json_free(vars);
    }

    /* a call that outlasts the request becomes a job */
    {
        BxJob *job = NULL;
        args = bx_json_new_object();
        CHECK(bx_json_set_int(args, "n", 999) == BX_OK);
        CHECK(bx_client_call_job(c, "fx_replay_step", args, &job) == BX_OK);
        bx_json_free(args);
        printf("job_handle=%s\n", bx_job_handle(job));
        CHECK(bx_job_wait(job, 20000, &out) == BX_OK);
        say_json("job_result", out);
        bx_json_free(out);
        bx_job_free(job);
        /* a call answered at once is a job that is already done */
        args = bx_json_new_object();
        CHECK(bx_json_set_int(args, "n", 1) == BX_OK);
        CHECK(bx_client_call_job(c, "fx_replay_step", args, &job) == BX_OK);
        bx_json_free(args);
        printf("job_now_handle=[%s]\n", bx_job_handle(job));
        CHECK(bx_job_wait(job, 1000, &out) == BX_OK);
        say_json("job_now_result", out);
        bx_json_free(out);
        CHECK(bx_job_cancel(job) == BX_OK);
        bx_job_free(job);
    }

    /* a stream: items one by one, a passing busy asked again, and the end where the clock went back */
    {
        BxWatch *w = NULL;
        CHECK(bx_client_watch(c, stream_uri, NULL, NULL, &w) == BX_OK);
        int seen = 0;
        for (;;) {
            st = bx_watch_next(w, 2000, &out);
            if (st != BX_OK) break;
            say_json("watch_item", out);
            bx_json_free(out);
            seen++;
        }
        say_status("watch_end", st);
        printf("watch_items=%d\n", seen);
        printf("watch_cursor=%s\n", bx_watch_cursor(w));
        /* a stream that has ended stays ended */
        st = bx_watch_next(w, 100, &out);
        say_status("watch_after_end", st);
        bx_watch_close(w);
    }
    bx_client_close(c);
    bx_client_close(NULL);
    return 0;
}

static int mode_connect(const char *folder, const char *catalogue) {
    BxClientOptions o = BX_CLIENT_OPTIONS_INIT;
    o.agents_folder = folder && *folder ? folder : NULL; /* "" is "find it by the pointer" */
    o.name = "c-test";
    o.catalogue_version = catalogue;
    BxClient *c = (BxClient *)0x1;
    BxStatus st = bx_client_connect(&c, &o);
    say_status("connect", st);
    if (st == BX_OK) {
        CHECK(c != NULL);
        bx_client_close(c);
    } else {
        CHECK(c == NULL);
    }
    return 0;
}

static int mode_direct(const char *url, const char *token, const char *what) {
    BxClientOptions o = BX_CLIENT_OPTIONS_INIT;
    o.url = url;
    o.token = token;
    if (strcmp(what, "timeout") == 0) o.timeout_ms = 250;
    BxClient *c = NULL;
    CHECK(bx_client_connect(&c, &o) == BX_OK);
    BxJson *out = NULL;
    /* the tool's name is a request header too: a name plain ASCII cannot carry goes as the Base64 sentinel */
    const char *tool = "agent_whoami";
    if (strcmp(what, "timeout") == 0) tool = "wait_for";
    if (strcmp(what, "unicode_name") == 0) tool = "h\xC3\xA9llo";
    if (strcmp(what, "padded_name") == 0) tool = " padded ";
    if (strcmp(what, "sentinel_lookalike") == 0) tool = "=?base64?literal?=";
    BxStatus st = bx_client_call(c, tool, NULL, &out);
    say_status(what, st);
    if (st == BX_OK) say_json("answer", out);
    bx_json_free(out);
    bx_client_close(c);
    return 0;
}

static int mode_arguments(void) {
    BxClient *c = NULL;
    BxJson *out = NULL;
    BxClientOptions bare;
    memset(&bare, 0, sizeof bare);
    CHECK(bx_client_connect(&c, &bare) == BX_ARGUMENT); /* options that were never initialised say so */
    CHECK(c == NULL);
    CHECK(bx_client_connect(NULL, NULL) == BX_ARGUMENT);
    CHECK(bx_client_call(NULL, "t", NULL, &out) == BX_ARGUMENT && out == NULL);
    BxClientOptions o = BX_CLIENT_OPTIONS_INIT;
    o.url = "https://example.com/mcp";
    o.token = "t";
    CHECK(bx_client_connect(&c, &o) == BX_OK);
    CHECK(bx_client_call(c, "t", NULL, &out) == BX_ARGUMENT); /* not an http:// address */
    bx_client_close(c);
    printf("arguments=ok\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "json") == 0) return mode_json();
    if (argc >= 2 && strcmp(argv[1], "arguments") == 0) return mode_arguments();
    if (argc >= 4 && strcmp(argv[1], "wire") == 0) return mode_wire(argv[2], argv[3]);
    if (argc >= 3 && strcmp(argv[1], "connect") == 0) return mode_connect(argv[2], argc >= 4 ? argv[3] : NULL);
    if (argc >= 5 && strcmp(argv[1], "direct") == 0) return mode_direct(argv[2], argv[3], argv[4]);
    fprintf(stderr, "usage: client_test json | arguments | wire <folder> <uri> | connect <folder> [version] | direct <url> <token> <case>\n");
    return 2;
}
