/*
 * forecast_test.c - a forecast's builder and an evaluation's sheet.
 *
 *   forecast_test               the documents, with no Bentrix
 *   forecast_test door put      forecasts put through forecast_put and forecast_put_many (the fake endpoint test_client.py runs)
 *   forecast_test sheet ASK     the sheet of ASK waited on (see test_client.py for the pages it is answered with)
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bentrix_forecast.h"
#include "bentrix_tools.h"

static int failed = 0;
#define CHECK(cond, what)                                                    \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %d: %s (%s)\n", __LINE__, what, bx_client_last_error()); \
            failed++;                                                        \
        }                                                                    \
    } while (0)
#define OK(call)                                                                   \
    do {                                                                           \
        if ((call) != BX_OK) {                                                     \
            printf("FAIL %d: %s -> %s\n", __LINE__, #call, bx_client_last_error()); \
            exit(1);                                                               \
        }                                                                          \
    } while (0)

static BxJson *parse(const char *text) {
    BxJson *j = NULL;
    OK(bx_json_parse(text, &j));
    return j;
}

static int documents(void) {
    BxForecastSpec *f = NULL;
    BxForecastStep s = BX_FORECAST_STEP_INIT;
    s.close = 1.1005;
    s.expected_ms = 1700000600000LL;
    OK(bx_forecast_spec_elements("bricks", "EURUSD", "renko", 1700000000000LL, "{\"renko_box\":0.0005}", &f));
    OK(bx_forecast_spec_step(f, &s));
    BxJson *d = NULL;
    OK(bx_forecast_spec_json(f, &d));
    const BxJson *form = bx_json_get(d, "form");
    CHECK(bx_json_get(form, "timeframe") == NULL && strcmp(bx_json_string(bx_json_get(form, "chart_type")), "renko") == 0 && bx_json_number(bx_json_get(bx_json_get(form, "elements"), "renko_box")) == 0.0005, "the element form named an interval");
    CHECK(bx_json_number(bx_json_get(bx_json_at(bx_json_get(d, "steps"), 0), "expected_ms")) == 1700000600000.0, "a step lost its expected_ms");
    CHECK(bx_json_int(bx_json_get(bx_json_get(d, "anchor"), "time_ms"), NULL) == 1700000000000LL && bx_json_get(d, "note") == NULL && bx_json_get(d, "look") == NULL, "the anchor, no note, no look");
    CHECK(bx_json_get(d, "put_ms") == NULL, "a forecast named its arrival");
    bx_json_free(d);
    bx_forecast_spec_free(f);

    BxForecastStep one = BX_FORECAST_STEP_INIT;
    one.close = 1;
    OK(bx_forecast_spec_time("m", "EURUSD", "H1", 0, &f));
    OK(bx_forecast_spec_step(f, &one));
    OK(bx_forecast_spec_json(f, &d));
    CHECK(strcmp(bx_json_string(bx_json_get(bx_json_get(d, "form"), "timeframe")), "H1") == 0 && strcmp(bx_json_string(bx_json_get(bx_json_get(d, "form"), "chart_type")), "candlestick") == 0, "the time form named no interval");
    bx_json_free(d);
    bx_forecast_spec_free(f);

    /* everything a step can carry */
    BxBand bands[] = {{1.0, 1.2, 0.8}, {0.9, 1.3, NAN}};
    const char *const levels[] = {"0.05", "0.95"};
    const double qv[] = {1.01, 1.19};
    const double samples[] = {1.1, 1.12, 1.09};
    BxForecastStep full = BX_FORECAST_STEP_INIT;
    full.close = 1.1;
    full.open = 1.09;
    full.high = 1.12;
    full.low = 1.08;
    full.volume = 1000;
    full.bands = bands;
    full.bands_count = 2;
    full.quantile_levels = levels;
    full.quantile_values = qv;
    full.quantiles_count = 2;
    full.samples = samples;
    full.samples_count = 3;
    OK(bx_forecast_spec_time("m", "EURUSD", "M5", 5, &f));
    OK(bx_forecast_spec_step(f, &full));
    OK(bx_forecast_spec_epoch(f, 3));
    OK(bx_forecast_spec_note(f, "a note"));
    OK(bx_forecast_spec_look(f, "{\"colour\":\"teal\"}"));
    OK(bx_forecast_spec_json(f, &d));
    const BxJson *st0 = bx_json_at(bx_json_get(d, "steps"), 0);
    CHECK(bx_json_number(bx_json_get(st0, "open")) == 1.09 && bx_json_number(bx_json_get(st0, "volume")) == 1000 && bx_json_get(st0, "expected_ms") == NULL, "a step's own figures");
    CHECK(bx_json_len(bx_json_get(st0, "bands")) == 2 && bx_json_number(bx_json_get(bx_json_at(bx_json_get(st0, "bands"), 0), "p")) == 0.8 && bx_json_get(bx_json_at(bx_json_get(st0, "bands"), 1), "p") == NULL, "a band's p is written where given");
    CHECK(bx_json_number(bx_json_get(bx_json_get(st0, "quantiles"), "0.95")) == 1.19 && bx_json_len(bx_json_get(st0, "samples")) == 3, "quantiles and samples");
    CHECK(bx_json_int(bx_json_get(d, "epoch"), NULL) == 3 && strcmp(bx_json_string(bx_json_get(d, "note")), "a note") == 0 && strcmp(bx_json_string(bx_json_get(bx_json_get(d, "look"), "colour")), "teal") == 0, "epoch, note and look");
    bx_json_free(d);
    BxForecastStep bare;
    memset(&bare, 0, sizeof bare);
    CHECK(bx_forecast_spec_step(f, &bare) == BX_ARGUMENT, "a step declared without the macro is refused");
    CHECK(bx_forecast_spec_look(f, "{not json") == BX_ARGUMENT, "a look that is not JSON is refused");
    bx_forecast_spec_free(f);
    CHECK(bx_forecast_spec_time("m", "EURUSD", NULL, 0, &f) == BX_ARGUMENT && f == NULL, "a time form names its interval");
    {
        /* a run at once: no sheet to watch, so no client is asked */
        BxJson *made = parse("{\"eval\":7}");
        int64_t id = 0;
        CHECK(bx_forecast_eval_started(NULL, made, 0, 1, &id) == BX_ARGUMENT, "a client is needed");
        bx_json_free(made);
    }
    if (failed == 0) printf("forecast: every check passed\n");
    return failed == 0 ? 0 : 1;
}

static int door_put(void) {
    BxClient *c = NULL;
    OK(bx_connect(&c, "forecast-test"));
    BxForecastSpec *a = NULL, *b = NULL;
    BxForecastStep s = BX_FORECAST_STEP_INIT;
    s.close = 1.5;
    OK(bx_forecast_spec_time("m1", "EURUSD", "H1", 100, &a));
    OK(bx_forecast_spec_step(a, &s));
    OK(bx_forecast_spec_time("m2", "GBPUSD", "H1", 100, &b));
    OK(bx_forecast_spec_step(b, &s));
    BxJson *out = NULL;
    printf("put=%s\n", bx_status_str(bx_forecast_spec_put(c, a, "bentrix://home/owner/bench/b1", &out)));
    const BxForecastSpec *both[] = {a, b};
    printf("put_many=%s\n", bx_status_str(bx_forecast_specs_put_many(c, both, 2, "bentrix://home/owner/bench/b1", 1, &out)));
    bx_forecast_spec_free(a);
    bx_forecast_spec_free(b);
    bx_client_close(c);
    return 0;
}

static int sheet(const char *ask) {
    BxClient *c = NULL;
    OK(bx_connect(&c, "forecast-test"));
    char text[256];
    snprintf(text, sizeof text, "{\"ask\":\"%s\",\"watch\":\"bentrix://forecasts/eval?after=0\"}", ask);
    BxJson *made = parse(text);
    int64_t id = 0;
    BxStatus st = bx_forecast_eval_started(c, made, 1000, 3, &id);
    printf("status=%s\nkind=%s\nerror=%s\neval=%lld\n", bx_status_str(st), bx_client_last_error_kind(), st == BX_OK ? "" : bx_client_last_error(), (long long)id);
    bx_json_free(made);
    bx_client_close(c);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "door") == 0) return door_put();
    if (argc >= 3 && strcmp(argv[1], "sheet") == 0) return sheet(argv[2]);
    return documents();
}
