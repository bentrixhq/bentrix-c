/* bentrix_forecast.c - see bentrix_forecast.h. */
#include "bentrix_forecast.h"
#include "bentrix_tools.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BX_HAS(o, T, f) ((o) && (o)->size >= offsetof(T, f) + sizeof((o)->f))
#define BX_GET(o, T, f, absent) (BX_HAS(o, T, f) ? (o)->f : (absent))

struct BxForecastSpec {
    char *model, *symbol, *chart_type, *timeframe, *note;
    BxJson *elements, *look;
    int64_t anchor_ms, epoch;
    BxJson *steps; /* an array of step objects */
};

static char *dup_text(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

void bx_forecast_spec_free(BxForecastSpec *f) {
    if (!f) return;
    free(f->model);
    free(f->symbol);
    free(f->chart_type);
    free(f->timeframe);
    free(f->note);
    bx_json_free(f->elements);
    bx_json_free(f->look);
    bx_json_free(f->steps);
    free(f);
}

static BxStatus spec_new(const char *model, const char *symbol, const char *chart_type, const char *timeframe, int64_t anchor_ms, const char *elements, BxForecastSpec **out) {
    if (out) *out = NULL;
    if (!model || !symbol || !chart_type || !out) return bx_client_fail(BX_ARGUMENT, "a forecast needs a model, a symbol, a chart type and an out-parameter");
    BxForecastSpec *f = (BxForecastSpec *)calloc(1, sizeof *f);
    if (!f) return bx_client_fail(BX_MEMORY, "out of memory");
    f->model = dup_text(model);
    f->symbol = dup_text(symbol);
    f->chart_type = dup_text(chart_type);
    f->timeframe = timeframe ? dup_text(timeframe) : NULL;
    f->anchor_ms = anchor_ms;
    f->steps = bx_json_new_array();
    if (!f->model || !f->symbol || !f->chart_type || (timeframe && !f->timeframe) || !f->steps) {
        bx_forecast_spec_free(f);
        return bx_client_fail(BX_MEMORY, "out of memory");
    }
    if (elements) {
        BxStatus st = bx_json_parse(elements, &f->elements);
        if (st != BX_OK) {
            bx_forecast_spec_free(f);
            return bx_client_fail(BX_ARGUMENT, "the elements are not JSON");
        }
    }
    *out = f;
    return BX_OK;
}

BxStatus bx_forecast_spec_time(const char *model, const char *symbol, const char *timeframe, int64_t anchor_ms, BxForecastSpec **out) {
    if (out) *out = NULL;
    if (!timeframe) return bx_client_fail(BX_ARGUMENT, "a time form names its timeframe");
    return spec_new(model, symbol, "candlestick", timeframe, anchor_ms, NULL, out);
}

BxStatus bx_forecast_spec_elements(const char *model, const char *symbol, const char *chart_type, int64_t anchor_ms, const char *elements, BxForecastSpec **out) {
    return spec_new(model, symbol, chart_type, NULL, anchor_ms, elements, out);
}

BxStatus bx_forecast_spec_step(BxForecastSpec *f, const BxForecastStep *step) {
    if (!f || !step) return bx_client_fail(BX_ARGUMENT, "bx_forecast_spec_step needs a forecast and a step");
    if (step->size == 0) return bx_client_fail(BX_ARGUMENT, "the step was not initialised: declare it with BX_FORECAST_STEP_INIT");
    BxJson *s = bx_json_new_object();
    if (!s) return bx_client_fail(BX_MEMORY, "out of memory");
    BxStatus st = bx_json_set_number(s, "close", step->close);
    double v;
    if (st == BX_OK && !isnan(v = BX_GET(step, BxForecastStep, open, NAN))) st = bx_json_set_number(s, "open", v);
    if (st == BX_OK && !isnan(v = BX_GET(step, BxForecastStep, high, NAN))) st = bx_json_set_number(s, "high", v);
    if (st == BX_OK && !isnan(v = BX_GET(step, BxForecastStep, low, NAN))) st = bx_json_set_number(s, "low", v);
    if (st == BX_OK && !isnan(v = BX_GET(step, BxForecastStep, volume, NAN))) st = bx_json_set_number(s, "volume", v);
    int64_t expected = BX_GET(step, BxForecastStep, expected_ms, INT64_MIN);
    if (st == BX_OK && expected != INT64_MIN) st = bx_json_set_int(s, "expected_ms", expected);
    size_t nb = BX_GET(step, BxForecastStep, bands_count, 0);
    const BxBand *bands = BX_GET(step, BxForecastStep, bands, NULL);
    if (st == BX_OK && nb > 0 && bands) {
        BxJson *arr = bx_json_new_array();
        if (!arr) st = bx_client_fail(BX_MEMORY, "out of memory");
        for (size_t i = 0; i < nb && st == BX_OK; i++) {
            BxJson *b = bx_json_new_object();
            if (!b) {
                st = bx_client_fail(BX_MEMORY, "out of memory");
                break;
            }
            st = bx_json_set_number(b, "lo", bands[i].lo);
            if (st == BX_OK) st = bx_json_set_number(b, "hi", bands[i].hi);
            if (st == BX_OK && !isnan(bands[i].p)) st = bx_json_set_number(b, "p", bands[i].p);
            if (st == BX_OK) st = bx_json_push(arr, b);
            else bx_json_free(b);
        }
        if (st == BX_OK) st = bx_json_set(s, "bands", arr);
        else bx_json_free(arr);
    }
    size_t nq = BX_GET(step, BxForecastStep, quantiles_count, 0);
    const char *const *levels = BX_GET(step, BxForecastStep, quantile_levels, NULL);
    const double *qv = BX_GET(step, BxForecastStep, quantile_values, NULL);
    if (st == BX_OK && nq > 0 && levels && qv) {
        BxJson *q = bx_json_new_object();
        if (!q) st = bx_client_fail(BX_MEMORY, "out of memory");
        for (size_t i = 0; i < nq && st == BX_OK; i++) st = bx_json_set_number(q, levels[i], qv[i]);
        if (st == BX_OK) st = bx_json_set(s, "quantiles", q);
        else bx_json_free(q);
    }
    size_t ns = BX_GET(step, BxForecastStep, samples_count, 0);
    const double *samples = BX_GET(step, BxForecastStep, samples, NULL);
    if (st == BX_OK && ns > 0 && samples) {
        BxJson *arr = bx_json_new_numbers(samples, ns);
        if (!arr) st = bx_client_fail(BX_MEMORY, "out of memory");
        else st = bx_json_set(s, "samples", arr);
    }
    if (st != BX_OK) {
        bx_json_free(s);
        return st;
    }
    return bx_json_push(f->steps, s);
}

BxStatus bx_forecast_spec_epoch(BxForecastSpec *f, int64_t epoch) {
    if (!f) return bx_client_fail(BX_ARGUMENT, "bx_forecast_spec_epoch needs a forecast");
    f->epoch = epoch;
    return BX_OK;
}
BxStatus bx_forecast_spec_note(BxForecastSpec *f, const char *note) {
    if (!f || !note) return bx_client_fail(BX_ARGUMENT, "bx_forecast_spec_note needs a forecast and a note");
    char *d = dup_text(note);
    if (!d) return bx_client_fail(BX_MEMORY, "out of memory");
    free(f->note);
    f->note = d;
    return BX_OK;
}
BxStatus bx_forecast_spec_look(BxForecastSpec *f, const char *look) {
    if (!f || !look) return bx_client_fail(BX_ARGUMENT, "bx_forecast_spec_look needs a forecast and a look");
    BxJson *j = NULL;
    if (bx_json_parse(look, &j) != BX_OK) return bx_client_fail(BX_ARGUMENT, "the look is not JSON");
    bx_json_free(f->look);
    f->look = j;
    return BX_OK;
}

BxStatus bx_forecast_spec_json(const BxForecastSpec *f, BxJson **out) {
    if (out) *out = NULL;
    if (!f || !out) return bx_client_fail(BX_ARGUMENT, "bx_forecast_spec_json needs a forecast and an out-parameter");
    BxJson *d = bx_json_new_object(), *form = bx_json_new_object(), *anchor = bx_json_new_object();
    if (!d || !form || !anchor) {
        bx_json_free(d);
        bx_json_free(form);
        bx_json_free(anchor);
        return bx_client_fail(BX_MEMORY, "out of memory");
    }
    BxStatus st = bx_json_set_int(d, "schema_version", 1);
    if (st == BX_OK) st = bx_json_set_string(d, "model", f->model);
    if (st == BX_OK) st = bx_json_set_string(d, "symbol", f->symbol);
    if (st == BX_OK) st = bx_json_set_string(form, "chart_type", f->chart_type);
    if (st == BX_OK && f->timeframe) st = bx_json_set_string(form, "timeframe", f->timeframe);
    if (st == BX_OK && f->elements) {
        BxJson *e = bx_json_clone(f->elements);
        st = e ? bx_json_set(form, "elements", e) : bx_client_fail(BX_MEMORY, "out of memory");
    }
    if (st == BX_OK) st = bx_json_set(d, "form", form);
    else bx_json_free(form);
    form = NULL;
    if (st == BX_OK) st = bx_json_set_int(anchor, "time_ms", f->anchor_ms);
    if (st == BX_OK) st = bx_json_set(d, "anchor", anchor);
    else bx_json_free(anchor);
    if (st == BX_OK) {
        BxJson *steps = bx_json_clone(f->steps);
        st = steps ? bx_json_set(d, "steps", steps) : bx_client_fail(BX_MEMORY, "out of memory");
    }
    if (st == BX_OK) st = bx_json_set_int(d, "epoch", f->epoch);
    if (st == BX_OK && f->note) st = bx_json_set_string(d, "note", f->note);
    if (st == BX_OK && f->look) {
        BxJson *l = bx_json_clone(f->look);
        st = l ? bx_json_set(d, "look", l) : bx_client_fail(BX_MEMORY, "out of memory");
    }
    if (st != BX_OK) {
        bx_json_free(d);
        return st;
    }
    *out = d;
    return BX_OK;
}

BxStatus bx_forecast_spec_put(BxClient *c, const BxForecastSpec *f, const char *bench, BxJson **out) {
    if (out) *out = NULL;
    if (!c || !f || !bench || !out) return bx_client_fail(BX_ARGUMENT, "bx_forecast_spec_put needs a client, a forecast, a workbench and an out-parameter");
    BxJson *spec = NULL;
    BxStatus st = bx_forecast_spec_json(f, &spec);
    if (st != BX_OK) return st;
    st = bx_forecast_put(c, bench, spec, NULL, out);
    bx_json_free(spec);
    return st;
}

BxStatus bx_forecast_specs_put_many(BxClient *c, const BxForecastSpec *const *forecasts, size_t count, const char *bench, int all_or_nothing, BxJson **out) {
    if (out) *out = NULL;
    if (!c || !forecasts || !bench || !out) return bx_client_fail(BX_ARGUMENT, "bx_forecast_specs_put_many needs a client, forecasts, a workbench and an out-parameter");
    BxJson *specs = bx_json_new_array();
    if (!specs) return bx_client_fail(BX_MEMORY, "out of memory");
    BxStatus st = BX_OK;
    for (size_t i = 0; i < count && st == BX_OK; i++) {
        BxJson *one = NULL;
        st = bx_forecast_spec_json(forecasts[i], &one);
        if (st == BX_OK) st = bx_json_push(specs, one);
    }
    if (st == BX_OK) {
        BxForecastPutManyOptions o = BX_FORECAST_PUT_MANY_OPTIONS_INIT;
        o.all_or_nothing = all_or_nothing ? 1 : 0;
        st = bx_forecast_put_many(c, bench, specs, &o, out);
    }
    bx_json_free(specs);
    return st;
}

BxStatus bx_forecast_eval_started(BxClient *c, const BxJson *made, int64_t timeout_ms, int idle_limit, int64_t *eval) {
    if (eval) *eval = INT64_MIN;
    if (!c || !made || !eval) return bx_client_fail(BX_ARGUMENT, "bx_forecast_eval_started needs a client, forecast_eval_make's answer and an out-parameter");
    int ok = 0;
    int64_t at_once = bx_json_int(bx_json_get(made, "eval"), &ok);
    if (ok) {
        *eval = at_once;
        return BX_OK;
    }
    const char *ask = bx_json_string(bx_json_get(made, "ask"));
    if (!ask) ask = "";
    const char *watch = bx_json_string(bx_json_get(made, "watch"));
    char uri[512];
    snprintf(uri, sizeof uri, "%s", watch ? watch : BX_FORECAST_EVAL_EVENT);
    char cursor[256] = "0";
    const char *a = strstr(uri, "after=");
    if (a) {
        a += 6;
        size_t n = strcspn(a, "&");
        if (n >= sizeof cursor) n = sizeof cursor - 1;
        memcpy(cursor, a, n);
        cursor[n] = 0;
    }
    size_t cut = strcspn(uri, "{?");
    uri[cut] = 0;
    if (timeout_ms <= 0) timeout_ms = 60000;
    for (int idle = 0; idle_limit == 0 || idle < idle_limit;) {
        BxJson *args = bx_json_new_object(), *page = NULL;
        if (!args) return bx_client_fail(BX_MEMORY, "out of memory");
        BxStatus st = bx_json_set_string(args, "uri", uri);
        if (st == BX_OK) st = bx_json_set_string(args, "after", cursor);
        if (st == BX_OK) st = bx_json_set_int(args, "timeout_ms", timeout_ms);
        if (st == BX_OK) st = bx_client_call(c, "wait_for", args, &page);
        bx_json_free(args);
        if (st != BX_OK) return st;
        const char *next = bx_json_string(bx_json_get(page, "next"));
        if (next) snprintf(cursor, sizeof cursor, "%s", next);
        int moved = 0;
        const BxJson *items = bx_json_get(page, "items");
        for (size_t i = 0; i < bx_json_len(items); i++) {
            const BxJson *item = bx_json_at(items, i);
            const char *item_ask = bx_json_string(bx_json_get(item, "ask"));
            if (!item_ask || strcmp(item_ask, ask) != 0) continue;
            moved = 1;
            const char *state = bx_json_string(bx_json_get(item, "state"));
            if (!state) state = "";
            if (strcmp(state, "started") == 0) {
                int64_t id = bx_json_int(bx_json_get(item, "eval"), &ok);
                bx_json_free(page);
                if (!ok) return bx_client_fail(BX_RPC, "a started evaluation names no run");
                *eval = id;
                return BX_OK;
            }
            if (strcmp(state, "declined") == 0) {
                bx_json_free(page);
                return bx_client_fail_kind(BX_REFUSED, "declined_by_the_person", "the person declined %s", ask);
            }
            if (strcmp(state, "failed") == 0) {
                const char *why = bx_json_string(bx_json_get(item, "why"));
                BxStatus r = bx_client_fail_kind(BX_REFUSED, "eval_failed", "%s", why ? why : "the evaluation did not start");
                bx_json_free(page);
                return r;
            }
        }
        bx_json_free(page);
        idle = moved ? 0 : idle + 1;
    }
    return bx_client_fail(BX_TIMEOUT, "%s: no answer on the sheet", ask);
}
