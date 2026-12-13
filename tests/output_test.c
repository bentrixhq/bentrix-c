/*
 * output_test.c - model outputs of every kind and the person's meaning: every kind builds a document; a value outside its declared
 * range is refused in words before anything is sent; three examples are three meanings; a put never sends an arrival.
 *
 *   output_test            the documents and the refusals, with no Bentrix
 *   output_test door       puts and the meaning through the fake endpoint test_client.py runs
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bentrix_output.h"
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

static int refused(BxStatus st, const char *needle) {
    return st == BX_ARGUMENT && (!needle || strstr(bx_client_last_error(), needle) != NULL);
}

static int documents(void) {
    const double unit[2] = {0.0, 1.0};
    const double one_value[] = {0.7};
    const char *const ud[] = {"up", "down"};
    const char *const up_down_names[] = {"up", "down"};
    const double ud_values[] = {0.6, 0.4};
    BxNamed classes_step = {up_down_names, ud_values, 2};
    const double levels_nums[] = {0.1, 0.9};
    const char *const q_names[] = {"0.1", "0.9"};
    const double q_values[] = {1.0, 1.2};
    BxNamed q_step = {q_names, q_values, 2};
    const char *const w_names[] = {"GBPUSD", "EURUSD"};
    const double w_values[] = {0.4, 0.6};
    BxNamed weights = {w_names, w_values, 2};
    const char *const l_names[] = {"stop", "target"};
    const double l_values[] = {1.09, 1.12};
    BxNamed lv = {l_names, l_values, 2};
    const char *const a_name[] = {"a"};
    const double a_value[] = {1.0};
    BxNamed series_step = {a_name, a_value, 1};
    BxOutputSpec *built[11] = {0};
    OK(bx_output_spec_scalar("m1", "o1", "EURUSD", 1, unit, one_value, 1, &built[0]));
    OK(bx_output_spec_classes("m1", "o1", "EURUSD", 1, ud, 2, 1, &classes_step, 1, &built[1]));
    OK(bx_output_spec_quantiles("m1", "o1", "EURUSD", 1, levels_nums, 2, &q_step, 1, &built[2]));
    OK(bx_output_spec_rank("m1", "o1", "AAPL", 1, 4871, 0.62, &built[3]));
    OK(bx_output_spec_position("m1", "o1", "EURUSD", 1, "fraction", -0.5, &built[4]));
    OK(bx_output_spec_weights("m1", "o1", "EURUSD", 1, 1, &weights, &built[5]));
    OK(bx_output_spec_event("m1", "o1", "EURUSD", 1, 0.8, 3, &built[6]));
    OK(bx_output_spec_levels("m1", "o1", "EURUSD", 1, &lv, &built[7]));
    OK(bx_output_spec_action("m1", "o1", "EURUSD", 1, "buy", 0.5, &built[8]));
    OK(bx_output_spec_text("m1", "o1", "EURUSD", 1, "the trend held", &built[9]));
    OK(bx_output_spec_series("m1", "o1", "EURUSD", 1, a_name, 1, &series_step, 1, &built[10]));
    const char *const kinds[11] = {"scalar", "classes", "quantiles", "rank", "position", "weights", "event", "levels", "action", "text", "series"};
    for (int i = 0; i < 11; i++) {
        OK(bx_output_spec_check(built[i]));
        BxJson *d = NULL;
        OK(bx_output_spec_json(built[i], &d));
        CHECK(strcmp(bx_json_string(bx_json_get(d, "kind")), kinds[i]) == 0, "a builder wrote another kind");
        CHECK(bx_json_get(d, "put_ms") == NULL && bx_json_int(bx_json_get(d, "schema_version"), NULL) == 1 && bx_json_get(d, "epoch") == NULL, "an arrival or an epoch nobody gave");
        bx_json_free(d);
    }
    {
        BxJson *d = NULL;
        OK(bx_output_spec_json(built[5], &d));
        const BxJson *markets = bx_json_get(d, "markets");
        CHECK(bx_json_len(markets) == 2 && strcmp(bx_json_string(bx_json_at(markets, 0)), "EURUSD") == 0 && strcmp(bx_json_string(bx_json_at(markets, 1)), "GBPUSD") == 0, "weights' markets are in byte order");
        CHECK(bx_json_get(bx_json_get(bx_json_at(bx_json_get(d, "values"), 0), "w"), "GBPUSD") != NULL, "weights' values");
        bx_json_free(d);
        OK(bx_output_spec_json(built[6], &d));
        CHECK(bx_json_int(bx_json_get(bx_json_at(bx_json_get(d, "values"), 0), "within_steps"), NULL) == 3, "an event's within_steps");
        bx_json_free(d);
    }
    for (int i = 0; i < 11; i++) bx_output_spec_free(built[i]);

    /* a value outside the declared range is refused in words; nothing is clamped */
    {
        const double too_much[] = {1.3};
        BxOutputSpec *o = NULL;
        OK(bx_output_spec_scalar("m1", "o1", "EURUSD", 1, unit, too_much, 1, &o));
        CHECK(refused(bx_output_spec_check(o), "0 to 1; 1.3 is outside it"), "a 1.3 for a 0..1 output was taken");
        bx_output_spec_free(o);
        OK(bx_output_spec_rank("m1", "o1", "AAPL", 1, 10, 1.5, &o));
        CHECK(refused(bx_output_spec_check(o), NULL), "a rank of 1.5 was taken");
        bx_output_spec_free(o);
        OK(bx_output_spec_event("m1", "o1", "EURUSD", 1, 1.5, 0, &o));
        CHECK(refused(bx_output_spec_check(o), "1.5 is outside it"), "an event's score of 1.5 was taken");
        bx_output_spec_free(o);
        const char *const unknown[] = {"flat"};
        OK(bx_output_spec_classes("m1", "o1", "EURUSD", 1, up_down_names, 2, 1, NULL, 0, &o));
        CHECK(refused(bx_output_spec_check(o), "holds no value"), "a classes output with no value was taken");
        bx_output_spec_free(o);
        BxNamed bad = {unknown, ud_values, 1};
        OK(bx_output_spec_classes("m1", "o1", "EURUSD", 1, up_down_names, 2, 1, &bad, 1, &o));
        CHECK(refused(bx_output_spec_check(o), "flat is not one of the classes"), "a class that is not named was taken");
        bx_output_spec_free(o);
        OK(bx_output_spec_action("m1", "o1", "EURUSD", 1, "hold", NAN, &o));
        CHECK(refused(bx_output_spec_check(o), "hold is not one of buy"), "an intent of none of the five was taken");
        bx_output_spec_free(o);
        OK(bx_output_spec_scalar("Bad Name", "o1", "EURUSD", 1, NULL, one_value, 1, &o));
        CHECK(refused(bx_output_spec_check(o), "[a-z0-9_]{1,32}"), "a model name that is not a label was taken");
        bx_output_spec_free(o);
        OK(bx_output_spec_series("m1", "o1", "EURUSD", 1, NULL, 0, &series_step, 1, &o));
        CHECK(refused(bx_output_spec_check(o), "names a series"), "a series that names no lines was taken");
        bx_output_spec_free(o);
    }
    /* the meaning: three examples are three meanings; a word that is not the product's, a threshold out of range, a label over 24 */
    {
        BxMeaning m = BX_MEANING_INIT;
        m.high_means = "buy";
        m.low_means = "sell";
        m.act_above = 0.6;
        m.act_below = 0.4;
        OK(bx_meaning_check(&m, unit));
        BxJson *d = NULL;
        OK(bx_meaning_json(&m, &d));
        CHECK(strcmp(bx_json_string(bx_json_get(d, "reads")), "direction") == 0 && bx_json_number(bx_json_get(d, "act_above")) == 0.6 && bx_json_get(d, "labels") == NULL, "the meaning's document");
        bx_json_free(d);
        BxMeaning profit = BX_MEANING_INIT;
        profit.high_means = "profit";
        CHECK(refused(bx_meaning_check(&profit, unit), "profit"), "profit was taken as a meaning's word");
        BxMeaning far = BX_MEANING_INIT;
        far.high_means = "buy";
        far.act_above = 1.5;
        CHECK(refused(bx_meaning_check(&far, unit), "1.5 is outside it"), "a threshold outside the range was taken");
        CHECK(bx_meaning_check(&far, NULL) == BX_OK, "no range, no bound");
        const char *const words[] = {"buy"};
        const char *const long_label[] = {"this label is longer than twenty-four"};
        BxMeaning label = BX_MEANING_INIT;
        label.label_words = words;
        label.label_texts = long_label;
        label.labels_count = 1;
        CHECK(refused(bx_meaning_check(&label, NULL), "longer than 24"), "a label over 24 was taken");
        {
            /* the bound is 24 characters, not bytes: 24 are taken (48 bytes of e-acute), 25 are not */
            const char *const exact[] = {"abcdefghijklmnopqrstuvwx"};
            const char *const accents[] = {"\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251\303\251"};
            const char *const over[] = {"abcdefghijklmnopqrstuvwxy"};
            BxMeaning edge = BX_MEANING_INIT;
            edge.label_words = words;
            edge.labels_count = 1;
            edge.label_texts = exact;
            CHECK(bx_meaning_check(&edge, NULL) == BX_OK, "a label of 24 characters is taken");
            edge.label_texts = accents;
            CHECK(bx_meaning_check(&edge, NULL) == BX_OK, "a label of 24 characters is taken by characters, not bytes");
            edge.label_texts = over;
            CHECK(refused(bx_meaning_check(&edge, NULL), "longer than 24"), "a label of 25 characters was taken");
        }
        const char *const odd_words[] = {"profit"};
        const char *const fine[] = {"ok"};
        label.label_words = odd_words;
        label.label_texts = fine;
        CHECK(refused(bx_meaning_check(&label, NULL), "not a meaning word's"), "a label for a word that is not a meaning's was taken");
        BxMeaning bare;
        memset(&bare, 0, sizeof bare);
        CHECK(bx_meaning_check(&bare, NULL) == BX_ARGUMENT, "a meaning declared without the macro is refused");
    }
    /* a suggested meaning is checked with the output */
    {
        BxOutputSpec *o = NULL;
        OK(bx_output_spec_scalar("m1", "o1", "EURUSD", 1, unit, one_value, 1, &o));
        BxMeaning m = BX_MEANING_INIT;
        m.high_means = "profit";
        OK(bx_output_spec_suggested_meaning(o, &m));
        CHECK(refused(bx_output_spec_check(o), "profit"), "a suggested meaning was not checked");
        bx_output_spec_free(o);
    }
    if (failed == 0) printf("output: every check passed\n");
    return failed == 0 ? 0 : 1;
}

static int door(void) {
    BxClient *c = NULL;
    OK(bx_connect(&c, "output-test"));
    const double unit[2] = {0.0, 1.0};
    const double dir[] = {0.7}, too_much[] = {1.3};
    BxOutputSpec *o = NULL, *e = NULL, *bad = NULL;
    OK(bx_output_spec_scalar("m1", "dir", "EURUSD", 1, unit, dir, 1, &o));
    OK(bx_output_spec_steps(o, 4));
    OK(bx_output_spec_event("m1", "e", "EURUSD", 1, 0.9, 0, &e));
    OK(bx_output_spec_scalar("m1", "o1", "EURUSD", 1, unit, too_much, 1, &bad));
    BxJson *out = NULL;
    /* a refusal is made before anything is sent */
    printf("bad=%s\n", bx_status_str(bx_output_spec_put(c, bad, "bench", &out)));
    printf("put=%s\n", bx_status_str(bx_output_spec_put(c, o, "bench", &out)));
    const BxOutputSpec *both[] = {o, e};
    printf("put_many=%s\n", bx_status_str(bx_output_specs_put_many(c, both, 2, "bench", 1, &out)));
    const BxOutputSpec *with_bad[] = {o, bad};
    printf("put_many_bad=%s\n", bx_status_str(bx_output_specs_put_many(c, with_bad, 2, "bench", 0, &out)));
    BxMeaning m1 = BX_MEANING_INIT, m2 = BX_MEANING_INIT, m3 = BX_MEANING_INIT, profit = BX_MEANING_INIT;
    m1.high_means = "buy";
    m1.low_means = "sell";
    m1.act_above = 0.6;
    m1.act_below = 0.4;
    m2.high_means = "buy";
    m2.low_means = "nothing";
    m2.act_above = 0.6;
    m3.high_means = "sell";
    m3.low_means = "nothing";
    m3.act_above = 0.6;
    profit.high_means = "profit";
    printf("meaning_1=%s\n", bx_status_str(bx_meaning_set(c, "bench", "m1", "o1", &m1, unit, &out)));
    printf("meaning_2=%s\n", bx_status_str(bx_meaning_set(c, "bench", "m1", "o1", &m2, unit, &out)));
    printf("meaning_3=%s\n", bx_status_str(bx_meaning_set(c, "bench", "m1", "o1", &m3, unit, &out)));
    printf("meaning_profit=%s\n", bx_status_str(bx_meaning_set(c, "bench", "m1", "o1", &profit, unit, &out)));
    bx_output_spec_free(o);
    bx_output_spec_free(e);
    bx_output_spec_free(bad);
    bx_client_close(c);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "door") == 0) return door();
    return documents();
}
