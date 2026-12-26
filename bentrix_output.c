/* bentrix_output.c - see bentrix_output.h. */
#include "bentrix_output.h"
#include "bentrix_tools.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BX_HAS(o, T, f) ((o) && (o)->size >= offsetof(T, f) + sizeof((o)->f))
#define BX_GET(o, T, f, absent) (BX_HAS(o, T, f) ? (o)->f : (absent))

const char *const BX_MEANING_WORDS[9] = {"buy", "sell", "nothing", "up", "down", "flat", "in", "out", "close"};
static const char *const KINDS[12] = {"path", "scalar", "classes", "quantiles", "rank", "position", "weights", "event", "levels", "action", "text", "series"};
static const char *const INTENTS[5] = {"buy", "sell", "close_buys", "close_sells", "nothing"};

#define N_OF(a) (sizeof (a) / sizeof (a)[0])

static char *dup_text(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static int one_of(const char *const *xs, size_t n, const char *x) {
    for (size_t i = 0; i < n; i++)
        if (strcmp(xs[i], x) == 0) return 1;
    return 0;
}

/* a label: 1 to 32 of a-z, 0-9 and _ */
static int label_ok(const char *s) {
    size_t n = strlen(s);
    if (n == 0 || n > 32) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    return 1;
}

/* the characters of a UTF-8 text */
static size_t chars_of(const char *s) {
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) n += (*p & 0xC0) != 0x80;
    return n;
}

/* bentrix_client.c's: a number with a point whatever the locale. */
extern void bx_number_print(char *out, size_t cap, const char *format, double d);
extern double bx_number_scan(const char *text);

/* a number as a message writes it */
static void fmt(double v, char *out, size_t cap) {
    bx_number_print(out, cap, "%.15g", v);
    if (bx_number_scan(out) != v) bx_number_print(out, cap, "%.17g", v);
}

/* A value in its range, or the refusal in Bentrix's words. */
static BxStatus in_range(const char *field, const BxJson *n, const double *range) {
    if (bx_json_type(n) != BX_JSON_INT && bx_json_type(n) != BX_JSON_DOUBLE) {
        char *dumped = NULL;
        bx_json_dump(n, &dumped);
        BxStatus st = bx_client_fail_kind(BX_ARGUMENT, "refused", "%s %s is not a number", field, dumped ? dumped : "null");
        bx_string_free(dumped);
        return st;
    }
    double v = bx_json_number(n);
    if (!isfinite(v)) return bx_client_fail_kind(BX_ARGUMENT, "refused", "%s is not a number", field);
    if (range && (v < range[0] || v > range[1])) {
        char lo[40], hi[40], val[40];
        fmt(range[0], lo, sizeof lo);
        fmt(range[1], hi, sizeof hi);
        fmt(v, val, sizeof val);
        return bx_client_fail_kind(BX_ARGUMENT, "refused", "%s the output answers %s to %s; %s is outside it", field, lo, hi, val);
    }
    return BX_OK;
}

/* ---- the person's meaning --------------------------------------------------------------------------------------------------------- */

BxStatus bx_meaning_json(const BxMeaning *m, BxJson **out) {
    if (out) *out = NULL;
    if (!m || !out) return bx_client_fail(BX_ARGUMENT, "bx_meaning_json needs a meaning and an out-parameter");
    if (m->size == 0) return bx_client_fail(BX_ARGUMENT, "the meaning was not initialised: declare it with BX_MEANING_INIT");
    BxJson *d = bx_json_new_object();
    if (!d) return bx_client_fail(BX_MEMORY, "out of memory");
    const char *reads = BX_GET(m, BxMeaning, reads, NULL), *high = BX_GET(m, BxMeaning, high_means, NULL), *low = BX_GET(m, BxMeaning, low_means, NULL);
    double above = BX_GET(m, BxMeaning, act_above, NAN), below = BX_GET(m, BxMeaning, act_below, NAN), hyst = BX_GET(m, BxMeaning, hysteresis, 0.0);
    BxStatus st = bx_json_set_string(d, "reads", reads ? reads : "direction");
    if (st == BX_OK) st = bx_json_set_number(d, "hysteresis", hyst);
    if (st == BX_OK && high) st = bx_json_set_string(d, "high_means", high);
    if (st == BX_OK && low) st = bx_json_set_string(d, "low_means", low);
    if (st == BX_OK && !isnan(above)) st = bx_json_set_number(d, "act_above", above);
    if (st == BX_OK && !isnan(below)) st = bx_json_set_number(d, "act_below", below);
    size_t nl = BX_GET(m, BxMeaning, labels_count, 0);
    const char *const *words = BX_GET(m, BxMeaning, label_words, NULL), *const *texts = BX_GET(m, BxMeaning, label_texts, NULL);
    if (st == BX_OK && nl > 0 && words && texts) {
        BxJson *labels = bx_json_new_object();
        if (!labels) st = bx_client_fail(BX_MEMORY, "out of memory");
        for (size_t i = 0; i < nl && st == BX_OK; i++) st = bx_json_set_string(labels, words[i], texts[i]);
        if (st == BX_OK) st = bx_json_set(d, "labels", labels);
        else bx_json_free(labels);
    }
    if (st != BX_OK) {
        bx_json_free(d);
        return st;
    }
    *out = d;
    return BX_OK;
}

/* The same check over the document (what an output holds of its suggested meaning). */
static BxStatus meaning_doc_check(const BxJson *d, const double *range) {
    const char *words[2] = {bx_json_string(bx_json_get(d, "high_means")), bx_json_string(bx_json_get(d, "low_means"))};
    for (int i = 0; i < 2; i++)
        if (words[i] && !one_of(BX_MEANING_WORDS, N_OF(BX_MEANING_WORDS), words[i])) return bx_client_fail_kind(BX_ARGUMENT, "refused", "\"%s\" is not one of the meaning's words", words[i]);
    if (range) {
        const char *keys[2] = {"act_above", "act_below"};
        for (int i = 0; i < 2; i++) {
            const BxJson *t = bx_json_get(d, keys[i]);
            if (!t) continue;
            double v = bx_json_number(t);
            if (v < range[0] || v > range[1]) {
                char lo[40], hi[40], val[40];
                fmt(range[0], lo, sizeof lo);
                fmt(range[1], hi, sizeof hi);
                fmt(v, val, sizeof val);
                return bx_client_fail_kind(BX_ARGUMENT, "refused", "the output answers %s to %s; %s is outside it", lo, hi, val);
            }
        }
    }
    const BxJson *labels = bx_json_get(d, "labels");
    for (size_t i = 0; i < bx_json_len(labels); i++) {
        const char *k = bx_json_key_at(labels, i);
        const char *l = bx_json_string(bx_json_get(labels, k));
        if (!one_of(BX_MEANING_WORDS, N_OF(BX_MEANING_WORDS), k) || !l || !*l || chars_of(l) > 24) return bx_client_fail_kind(BX_ARGUMENT, "refused", "the label \"%s\" for %s is not a meaning word's, or is empty or longer than 24", l ? l : "", k);
    }
    return BX_OK;
}

BxStatus bx_meaning_check(const BxMeaning *m, const double *range) {
    BxJson *d = NULL;
    BxStatus st = bx_meaning_json(m, &d);
    if (st != BX_OK) return st;
    st = meaning_doc_check(d, range);
    bx_json_free(d);
    return st;
}

BxStatus bx_meaning_set(BxClient *c, const char *bench, const char *model, const char *output, const BxMeaning *m, const double *range, BxJson **out) {
    if (out) *out = NULL;
    if (!c || !bench || !model || !output || !m || !out) return bx_client_fail(BX_ARGUMENT, "bx_meaning_set needs a client, a workbench, a model, an output, a meaning and an out-parameter");
    BxStatus st = bx_meaning_check(m, range);
    if (st != BX_OK) return st;
    BxJson *doc = NULL;
    st = bx_meaning_json(m, &doc);
    if (st != BX_OK) return st;
    st = bx_output_meaning_set(c, bench, model, output, doc, out);
    bx_json_free(doc);
    return st;
}

/* ---- an output ------------------------------------------------------------------------------------------------------------------ */

struct BxOutputSpec {
    char *kind, *model, *name, *symbol;
    int64_t anchor_ms, epoch;
    BxJson *values; /* an array */
    BxJson *fields; /* an object */
    BxJson *meaning; /* a document, or NULL */
};

void bx_output_spec_free(BxOutputSpec *o) {
    if (!o) return;
    free(o->kind);
    free(o->model);
    free(o->name);
    free(o->symbol);
    bx_json_free(o->values);
    bx_json_free(o->fields);
    bx_json_free(o->meaning);
    free(o);
}

static BxStatus make(const char *kind, const char *model, const char *name, const char *symbol, int64_t at_ms, BxOutputSpec **out) {
    if (out) *out = NULL;
    if (!model || !name || !symbol || !out) return bx_client_fail(BX_ARGUMENT, "an output needs a model, a name, a symbol and an out-parameter");
    BxOutputSpec *o = (BxOutputSpec *)calloc(1, sizeof *o);
    if (!o) return bx_client_fail(BX_MEMORY, "out of memory");
    o->kind = dup_text(kind);
    o->model = dup_text(model);
    o->name = dup_text(name);
    o->symbol = dup_text(symbol);
    o->anchor_ms = at_ms;
    o->values = bx_json_new_array();
    o->fields = bx_json_new_object();
    if (!o->kind || !o->model || !o->name || !o->symbol || !o->values || !o->fields) {
        bx_output_spec_free(o);
        return bx_client_fail(BX_MEMORY, "out of memory");
    }
    *out = o;
    return BX_OK;
}

/* A named map as an object; sorted == 1 puts its keys in byte order (as a std::map holds them). */
static BxJson *named_json(const BxNamed *n) {
    BxJson *o = bx_json_new_object();
    if (!o) return NULL;
    size_t cnt = n ? n->count : 0;
    for (size_t i = 0; i < cnt; i++)
        if (bx_json_set_number(o, n->names[i], n->values[i]) != BX_OK) {
            bx_json_free(o);
            return NULL;
        }
    return o;
}

/* One value of the output: an object of one member (key: v), moved in. */
static BxStatus add_value(BxOutputSpec *o, const char *key, BxJson *v) {
    BxJson *value = bx_json_new_object();
    if (!value || !v) {
        bx_json_free(value);
        bx_json_free(v);
        return bx_client_fail(BX_MEMORY, "out of memory");
    }
    BxStatus st = bx_json_set(value, key, v);
    if (st != BX_OK) {
        bx_json_free(value);
        return st;
    }
    return bx_json_push(o->values, value);
}

static BxStatus with_json(BxOutputSpec *o, const char *key, BxJson *v) {
    if (!v) return bx_client_fail(BX_MEMORY, "out of memory");
    return bx_json_set(o->fields, key, v);
}

/* Finish a constructor: on failure the output is freed and *out stays NULL. */
static BxStatus finish(BxStatus st, BxOutputSpec *o, BxOutputSpec **out) {
    if (st != BX_OK) {
        bx_output_spec_free(o);
        return st;
    }
    *out = o;
    return BX_OK;
}

BxStatus bx_output_spec_scalar(const char *model, const char *name, const char *symbol, int64_t at_ms, const double *range, const double *values, size_t count, BxOutputSpec **out) {
    BxOutputSpec *o = NULL;
    BxStatus st = make("scalar", model, name, symbol, at_ms, &o);
    if (st != BX_OK) return st;
    for (size_t i = 0; i < count && st == BX_OK; i++) st = add_value(o, "value", bx_json_new_number(values[i]));
    if (st == BX_OK && range) st = with_json(o, "range", bx_json_new_numbers(range, 2));
    return finish(st, o, out);
}

BxStatus bx_output_spec_classes(const char *model, const char *name, const char *symbol, int64_t at_ms, const char *const *names, size_t names_count, int exclusive, const BxNamed *steps, size_t steps_count, BxOutputSpec **out) {
    BxOutputSpec *o = NULL;
    BxStatus st = make("classes", model, name, symbol, at_ms, &o);
    if (st != BX_OK) return st;
    st = with_json(o, "names", bx_json_new_strings(names, names_count));
    if (st == BX_OK) st = bx_json_set_bool(o->fields, "exclusive", exclusive != 0);
    for (size_t i = 0; i < steps_count && st == BX_OK; i++) st = add_value(o, "p", named_json(&steps[i]));
    return finish(st, o, out);
}

BxStatus bx_output_spec_quantiles(const char *model, const char *name, const char *symbol, int64_t at_ms, const double *levels, size_t levels_count, const BxNamed *steps, size_t steps_count, BxOutputSpec **out) {
    BxOutputSpec *o = NULL;
    BxStatus st = make("quantiles", model, name, symbol, at_ms, &o);
    if (st != BX_OK) return st;
    st = with_json(o, "levels", bx_json_new_numbers(levels, levels_count));
    for (size_t i = 0; i < steps_count && st == BX_OK; i++) st = add_value(o, "q", named_json(&steps[i]));
    return finish(st, o, out);
}

BxStatus bx_output_spec_rank(const char *model, const char *name, const char *symbol, int64_t at_ms, int64_t universe, double value, BxOutputSpec **out) {
    BxOutputSpec *o = NULL;
    BxStatus st = make("rank", model, name, symbol, at_ms, &o);
    if (st != BX_OK) return st;
    st = bx_json_set_int(o->fields, "universe", universe);
    if (st == BX_OK) st = add_value(o, "value", bx_json_new_number(value));
    return finish(st, o, out);
}

BxStatus bx_output_spec_position(const char *model, const char *name, const char *symbol, int64_t at_ms, const char *units, double target, BxOutputSpec **out) {
    BxOutputSpec *o = NULL;
    BxStatus st = make("position", model, name, symbol, at_ms, &o);
    if (st != BX_OK) return st;
    st = bx_json_set_string(o->fields, "units", units ? units : "");
    if (st == BX_OK) st = add_value(o, "target", bx_json_new_number(target));
    return finish(st, o, out);
}

static int by_name(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

BxStatus bx_output_spec_weights(const char *model, const char *name, const char *symbol, int64_t at_ms, int long_only, const BxNamed *weights, BxOutputSpec **out) {
    BxOutputSpec *o = NULL;
    BxStatus st = make("weights", model, name, symbol, at_ms, &o);
    if (st != BX_OK) return st;
    size_t n = weights ? weights->count : 0;
    const char **sorted = (const char **)malloc((n ? n : 1) * sizeof *sorted);
    if (!sorted) {
        bx_output_spec_free(o);
        return bx_client_fail(BX_MEMORY, "out of memory");
    }
    for (size_t i = 0; i < n; i++) sorted[i] = weights->names[i];
    qsort(sorted, n, sizeof *sorted, by_name);
    st = bx_json_set_bool(o->fields, "long_only", long_only != 0);
    if (st == BX_OK) st = with_json(o, "markets", bx_json_new_strings(sorted, n));
    free(sorted);
    if (st == BX_OK) st = add_value(o, "w", named_json(weights));
    return finish(st, o, out);
}

BxStatus bx_output_spec_event(const char *model, const char *name, const char *symbol, int64_t at_ms, double score, int64_t within_steps, BxOutputSpec **out) {
    BxOutputSpec *o = NULL;
    BxStatus st = make("event", model, name, symbol, at_ms, &o);
    if (st != BX_OK) return st;
    BxJson *v = bx_json_new_object();
    if (!v) {
        bx_output_spec_free(o);
        return bx_client_fail(BX_MEMORY, "out of memory");
    }
    st = bx_json_set_number(v, "score", score);
    if (st == BX_OK && within_steps > 0) st = bx_json_set_int(v, "within_steps", within_steps);
    if (st == BX_OK) st = bx_json_push(o->values, v);
    else bx_json_free(v);
    return finish(st, o, out);
}

BxStatus bx_output_spec_levels(const char *model, const char *name, const char *symbol, int64_t at_ms, const BxNamed *levels, BxOutputSpec **out) {
    BxOutputSpec *o = NULL;
    BxStatus st = make("levels", model, name, symbol, at_ms, &o);
    if (st != BX_OK) return st;
    st = add_value(o, "levels", named_json(levels));
    return finish(st, o, out);
}

BxStatus bx_output_spec_action(const char *model, const char *name, const char *symbol, int64_t at_ms, const char *intent, double size, BxOutputSpec **out) {
    BxOutputSpec *o = NULL;
    BxStatus st = make("action", model, name, symbol, at_ms, &o);
    if (st != BX_OK) return st;
    BxJson *v = bx_json_new_object();
    if (!v) {
        bx_output_spec_free(o);
        return bx_client_fail(BX_MEMORY, "out of memory");
    }
    st = bx_json_set_string(v, "intent", intent ? intent : "");
    if (st == BX_OK && !isnan(size)) st = bx_json_set_number(v, "size", size);
    if (st == BX_OK) st = bx_json_push(o->values, v);
    else bx_json_free(v);
    return finish(st, o, out);
}

BxStatus bx_output_spec_text(const char *model, const char *name, const char *symbol, int64_t at_ms, const char *text, BxOutputSpec **out) {
    BxOutputSpec *o = NULL;
    BxStatus st = make("text", model, name, symbol, at_ms, &o);
    if (st != BX_OK) return st;
    st = add_value(o, "text", bx_json_new_string(text ? text : ""));
    return finish(st, o, out);
}

BxStatus bx_output_spec_series(const char *model, const char *name, const char *symbol, int64_t at_ms, const char *const *names, size_t names_count, const BxNamed *steps, size_t steps_count, BxOutputSpec **out) {
    BxOutputSpec *o = NULL;
    BxStatus st = make("series", model, name, symbol, at_ms, &o);
    if (st != BX_OK) return st;
    st = with_json(o, "names", bx_json_new_strings(names, names_count));
    for (size_t i = 0; i < steps_count && st == BX_OK; i++) st = add_value(o, "lines", named_json(&steps[i]));
    return finish(st, o, out);
}

static BxStatus horizon(BxOutputSpec *o, const char *key, BxJson *value) {
    BxJson *h = bx_json_new_object();
    if (!h || !value) {
        bx_json_free(h);
        bx_json_free(value);
        return bx_client_fail(BX_MEMORY, "out of memory");
    }
    BxStatus st = bx_json_set(h, key, value);
    if (st != BX_OK) {
        bx_json_free(h);
        return st;
    }
    return bx_json_set(o->fields, "horizon", h);
}

BxStatus bx_output_spec_steps(BxOutputSpec *o, int64_t n) {
    if (!o) return bx_client_fail(BX_ARGUMENT, "bx_output_spec_steps needs an output");
    return horizon(o, "steps", bx_json_new_int(n));
}
BxStatus bx_output_spec_business_days(BxOutputSpec *o, int64_t n) {
    if (!o) return bx_client_fail(BX_ARGUMENT, "bx_output_spec_business_days needs an output");
    return horizon(o, "business_days", bx_json_new_int(n));
}
BxStatus bx_output_spec_until(BxOutputSpec *o, const char *what) {
    if (!o || !what) return bx_client_fail(BX_ARGUMENT, "bx_output_spec_until needs an output and a word");
    return horizon(o, "until", bx_json_new_string(what));
}
BxStatus bx_output_spec_epoch(BxOutputSpec *o, int64_t epoch) {
    if (!o) return bx_client_fail(BX_ARGUMENT, "bx_output_spec_epoch needs an output");
    o->epoch = epoch;
    return BX_OK;
}
BxStatus bx_output_spec_suggested_meaning(BxOutputSpec *o, const BxMeaning *m) {
    if (!o || !m) return bx_client_fail(BX_ARGUMENT, "bx_output_spec_suggested_meaning needs an output and a meaning");
    BxJson *d = NULL;
    BxStatus st = bx_meaning_json(m, &d);
    if (st != BX_OK) return st;
    bx_json_free(o->meaning);
    o->meaning = d;
    return BX_OK;
}

/* The declared range of an output, in lo and hi; 0 where none. */
static int range_of(const BxOutputSpec *o, double *r) {
    const BxJson *a = bx_json_get(o->fields, "range");
    if (!a || bx_json_type(a) != BX_JSON_ARRAY || bx_json_len(a) != 2) return 0;
    r[0] = bx_json_number(bx_json_at(a, 0));
    r[1] = bx_json_number(bx_json_at(a, 1));
    return 1;
}

BxStatus bx_output_spec_check(const BxOutputSpec *o) {
    if (!o) return bx_client_fail(BX_ARGUMENT, "bx_output_spec_check needs an output");
    if (!label_ok(o->model) || !label_ok(o->name)) return bx_client_fail_kind(BX_ARGUMENT, "refused", "the model and the output are [a-z0-9_]{1,32}");
    if (!one_of(KINDS, N_OF(KINDS), o->kind)) return bx_client_fail_kind(BX_ARGUMENT, "refused", "%s is not one of the twelve kinds", o->kind);
    if (bx_json_len(o->values) == 0) return bx_client_fail_kind(BX_ARGUMENT, "refused", "values holds no value");
    double range_store[2];
    const double *r = range_of(o, range_store) ? range_store : NULL;
    const BxJson *names = bx_json_get(o->fields, "names");
    int softmax = bx_json_bool(bx_json_get(o->fields, "softmax"), 0);
    static const double unit[2] = {0.0, 1.0};
    for (size_t i = 0; i < bx_json_len(o->values); i++) {
        const BxJson *v = bx_json_at(o->values, i);
        char f[64];
        snprintf(f, sizeof f, "values[%lu]", (unsigned long)i);
        char field[160];
        BxStatus st = BX_OK;
        if (strcmp(o->kind, "scalar") == 0) {
            snprintf(field, sizeof field, "%s.value", f);
            st = in_range(field, bx_json_get(v, "value"), r);
        } else if (strcmp(o->kind, "rank") == 0) {
            snprintf(field, sizeof field, "%s.value", f);
            st = in_range(field, bx_json_get(v, "value"), r ? r : unit);
        } else if (strcmp(o->kind, "event") == 0) {
            snprintf(field, sizeof field, "%s.score", f);
            st = in_range(field, bx_json_get(v, "score"), unit);
        } else if (strcmp(o->kind, "position") == 0) {
            snprintf(field, sizeof field, "%s.target", f);
            st = in_range(field, bx_json_get(v, "target"), r);
        } else if (strcmp(o->kind, "classes") == 0) {
            if (bx_json_len(names) == 0) return bx_client_fail_kind(BX_ARGUMENT, "refused", "names a classes output names its classes");
            const BxJson *p = bx_json_get(v, "p");
            for (size_t k = 0; k < bx_json_len(p) && st == BX_OK; k++) {
                const char *key = bx_json_key_at(p, k);
                int found = 0;
                for (size_t j = 0; j < bx_json_len(names); j++)
                    if (strcmp(bx_json_string(bx_json_at(names, j)), key) == 0) found = 1;
                if (!found) return bx_client_fail_kind(BX_ARGUMENT, "refused", "%s.p %s is not one of the classes", f, key);
                if (!softmax) {
                    snprintf(field, sizeof field, "%s.p.%s", f, key);
                    st = in_range(field, bx_json_get(p, key), unit);
                }
            }
        } else if (strcmp(o->kind, "series") == 0 && bx_json_len(names) == 0) {
            return bx_client_fail_kind(BX_ARGUMENT, "refused", "names a series output names its lines");
        } else if (strcmp(o->kind, "action") == 0) {
            const char *intent = bx_json_string(bx_json_get(v, "intent"));
            if (!intent) intent = "";
            if (!one_of(INTENTS, N_OF(INTENTS), intent)) return bx_client_fail_kind(BX_ARGUMENT, "refused", "%s.intent %s is not one of buy, sell, close_buys, close_sells, nothing", f, intent);
        } else if (strcmp(o->kind, "text") == 0) {
            const char *t = bx_json_string(bx_json_get(v, "text"));
            if (t && chars_of(t) > 2000) return bx_client_fail_kind(BX_ARGUMENT, "refused", "%s.text is longer than 2000 characters", f);
        }
        if (st != BX_OK) return st;
    }
    if (o->meaning) return meaning_doc_check(o->meaning, r);
    return BX_OK;
}

BxStatus bx_output_spec_json(const BxOutputSpec *o, BxJson **out) {
    if (out) *out = NULL;
    if (!o || !out) return bx_client_fail(BX_ARGUMENT, "bx_output_spec_json needs an output and an out-parameter");
    BxJson *d = bx_json_new_object(), *anchor = bx_json_new_object();
    if (!d || !anchor) {
        bx_json_free(d);
        bx_json_free(anchor);
        return bx_client_fail(BX_MEMORY, "out of memory");
    }
    BxStatus st = bx_json_set_int(d, "schema_version", 1);
    if (st == BX_OK) st = bx_json_set_string(d, "model", o->model);
    if (st == BX_OK) st = bx_json_set_string(d, "output", o->name);
    if (st == BX_OK) st = bx_json_set_string(d, "symbol", o->symbol);
    if (st == BX_OK) st = bx_json_set_string(d, "kind", o->kind);
    if (st == BX_OK) st = bx_json_set_int(anchor, "time_ms", o->anchor_ms);
    if (st == BX_OK) st = bx_json_set(d, "anchor", anchor);
    else bx_json_free(anchor);
    if (st == BX_OK) {
        BxJson *vals = bx_json_clone(o->values);
        st = vals ? bx_json_set(d, "values", vals) : bx_client_fail(BX_MEMORY, "out of memory");
    }
    for (size_t i = 0; i < bx_json_len(o->fields) && st == BX_OK; i++) {
        const char *k = bx_json_key_at(o->fields, i);
        BxJson *v = bx_json_clone(bx_json_get(o->fields, k));
        st = v ? bx_json_set(d, k, v) : bx_client_fail(BX_MEMORY, "out of memory");
    }
    if (st == BX_OK && o->epoch > 0) st = bx_json_set_int(d, "epoch", o->epoch);
    if (st == BX_OK && o->meaning) {
        BxJson *m = bx_json_clone(o->meaning);
        st = m ? bx_json_set(d, "suggested_meaning", m) : bx_client_fail(BX_MEMORY, "out of memory");
    }
    if (st != BX_OK) {
        bx_json_free(d);
        return st;
    }
    *out = d;
    return BX_OK;
}

BxStatus bx_output_spec_put(BxClient *c, const BxOutputSpec *o, const char *bench, BxJson **out) {
    if (out) *out = NULL;
    if (!c || !o || !bench || !out) return bx_client_fail(BX_ARGUMENT, "bx_output_spec_put needs a client, an output, a workbench and an out-parameter");
    BxStatus st = bx_output_spec_check(o);
    if (st != BX_OK) return st;
    BxJson *spec = NULL;
    st = bx_output_spec_json(o, &spec);
    if (st != BX_OK) return st;
    st = bx_output_put(c, bench, spec, out);
    bx_json_free(spec);
    return st;
}

BxStatus bx_output_specs_put_many(BxClient *c, const BxOutputSpec *const *outputs, size_t count, const char *bench, int all_or_nothing, BxJson **out) {
    if (out) *out = NULL;
    if (!c || !outputs || !bench || !out) return bx_client_fail(BX_ARGUMENT, "bx_output_specs_put_many needs a client, outputs, a workbench and an out-parameter");
    BxJson *specs = bx_json_new_array();
    if (!specs) return bx_client_fail(BX_MEMORY, "out of memory");
    BxStatus st = BX_OK;
    for (size_t i = 0; i < count && st == BX_OK; i++) {
        st = bx_output_spec_check(outputs[i]);
        BxJson *one = NULL;
        if (st == BX_OK) st = bx_output_spec_json(outputs[i], &one);
        if (st == BX_OK) st = bx_json_push(specs, one);
    }
    if (st == BX_OK) {
        BxOutputPutManyOptions o = BX_OUTPUT_PUT_MANY_OPTIONS_INIT;
        o.all_or_nothing = all_or_nothing ? 1 : 0;
        st = bx_output_put_many(c, bench, specs, &o, out);
    }
    bx_json_free(specs);
    return st;
}
