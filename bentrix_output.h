/*
 * bentrix_output.h - a model's output of any kind on the chart: the output_spec document built by hand for the eleven kinds beside
 * a path (a path is bentrix_forecast.h's) - scalar, classes, quantiles, rank, position, weights, event, levels, action, text,
 * series - checked as Bentrix checks it, a value outside its declared range refused in words and never clamped, and put through
 * output_put; and the person's meaning (a BxMeaning) set through output_meaning_set, never in a model's file. An output never names
 * its arrival: Bentrix stamps put_ms.
 *
 *   BxOutputSpec *o = NULL;
 *   const double unit[2] = {0.0, 1.0}, values[] = {0.7};
 *   bx_output_spec_scalar("model_1", "direction", "EURUSD", anchor_ms, unit, values, 1, &o);
 *   bx_output_spec_steps(o, 4);
 *   bx_output_spec_put(client, o, bench, &answer);     // refused (BX_ARGUMENT) in Bentrix's words, before anything is sent, if a value is out of range
 *
 * What a function is handed is copied. A range is a pointer to a low and a high (NULL: none). A client-side refusal is BX_ARGUMENT
 * with Bentrix's own words; nothing was sent.
 */
#ifndef BX_OUTPUT_H
#define BX_OUTPUT_H

#include "bentrix_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The meaning's closed words (buy, sell, nothing, up, down, flat, in, out, close). */
extern const char *const BX_MEANING_WORDS[9];

/** A map of names to numbers (a step's classes, quantiles, lines, weights, levels): count names and their values. */
typedef struct BxNamed {
    const char *const *names;
    const double *values;
    size_t count;
} BxNamed;

/** What a value means to the person: what it reads as, what a high and a low value mean, the thresholds that act, the hysteresis and the labels. */
typedef struct BxMeaning {
    size_t size;
    /** What it reads as; "direction" where NULL. */
    const char *reads;
    const char *high_means;
    const char *low_means;
    /** Thresholds; NAN where none. */
    double act_above;
    double act_below;
    double hysteresis;
    /** A label for a meaning word: the words and their labels. */
    const char *const *label_words;
    const char *const *label_texts;
    size_t labels_count;
} BxMeaning;
/** Sets .size and every member to "absent". */
#define BX_MEANING_INIT { sizeof(BxMeaning), NULL, NULL, NULL, NAN, NAN, 0.0, NULL, NULL, 0 }

/** Refuses a word that is not the product's, a threshold outside range, a label empty or over 24. @return BX_OK, BX_ARGUMENT in Bentrix's words. */
BxStatus bx_meaning_check(const BxMeaning *m, const double *range);
/** The output_meaning document. @param out the JSON, or NULL on failure. Free with bx_json_free. */
BxStatus bx_meaning_json(const BxMeaning *m, BxJson **out);
/** output_meaning_set: the person's meaning of model's output on the workbench, after the check. @param out the answer. Free with bx_json_free. */
BxStatus bx_meaning_set(BxClient *c, const char *bench, const char *model, const char *output, const BxMeaning *m, const double *range, BxJson **out);

/** One output's document: its kind, its values as the document writes them, and the kind's own fields. Opaque. */
typedef struct BxOutputSpec BxOutputSpec;
void bx_output_spec_free(BxOutputSpec *o);

/** A number per step; range its declared bounds (NULL: none). @param out the output, or NULL on failure. Free with bx_output_spec_free. */
BxStatus bx_output_spec_scalar(const char *model, const char *name, const char *symbol, int64_t at_ms, const double *range, const double *values, size_t count, BxOutputSpec **out);
/** Probabilities over named classes, one map per step. */
BxStatus bx_output_spec_classes(const char *model, const char *name, const char *symbol, int64_t at_ms, const char *const *names, size_t names_count, int exclusive, const BxNamed *steps, size_t steps_count, BxOutputSpec **out);
/** Quantiles at levels, one map per step keyed as the document writes a level ("0.1"). */
BxStatus bx_output_spec_quantiles(const char *model, const char *name, const char *symbol, int64_t at_ms, const double *levels, size_t levels_count, const BxNamed *steps, size_t steps_count, BxOutputSpec **out);
/** A rank in 0..1 among `universe` markets. */
BxStatus bx_output_spec_rank(const char *model, const char *name, const char *symbol, int64_t at_ms, int64_t universe, double value, BxOutputSpec **out);
/** A target position in units (fraction, lots, ...). */
BxStatus bx_output_spec_position(const char *model, const char *name, const char *symbol, int64_t at_ms, const char *units, double target, BxOutputSpec **out);
/** Weights across markets (their names in byte order). */
BxStatus bx_output_spec_weights(const char *model, const char *name, const char *symbol, int64_t at_ms, int long_only, const BxNamed *weights, BxOutputSpec **out);
/** An event's score in 0..1, expected within within_steps (0 for none). */
BxStatus bx_output_spec_event(const char *model, const char *name, const char *symbol, int64_t at_ms, double score, int64_t within_steps, BxOutputSpec **out);
/** Named price levels (stop, target, ...). */
BxStatus bx_output_spec_levels(const char *model, const char *name, const char *symbol, int64_t at_ms, const BxNamed *levels, BxOutputSpec **out);
/** An intent (buy, sell, close_buys, close_sells, nothing), with a size where it has one (NAN: none). */
BxStatus bx_output_spec_action(const char *model, const char *name, const char *symbol, int64_t at_ms, const char *intent, double size, BxOutputSpec **out);
/** A sentence. */
BxStatus bx_output_spec_text(const char *model, const char *name, const char *symbol, int64_t at_ms, const char *text, BxOutputSpec **out);
/** Named lines, one map per step. */
BxStatus bx_output_spec_series(const char *model, const char *name, const char *symbol, int64_t at_ms, const char *const *names, size_t names_count, const BxNamed *steps, size_t steps_count, BxOutputSpec **out);

/** The horizon: bars of the anchor's interval. */
BxStatus bx_output_spec_steps(BxOutputSpec *o, int64_t n);
/** The horizon in business days. */
BxStatus bx_output_spec_business_days(BxOutputSpec *o, int64_t n);
/** Held until "levels" or "next_output". */
BxStatus bx_output_spec_until(BxOutputSpec *o, const char *what);
BxStatus bx_output_spec_epoch(BxOutputSpec *o, int64_t epoch);
/** What the model suggests the output means; checked with the output. */
BxStatus bx_output_spec_suggested_meaning(BxOutputSpec *o, const BxMeaning *m);
/** Refuses what Bentrix would refuse, in its words. @return BX_OK, BX_ARGUMENT. */
BxStatus bx_output_spec_check(const BxOutputSpec *o);
/** The output_spec document; never an arrival. @param out the JSON, or NULL on failure. Free with bx_json_free. */
BxStatus bx_output_spec_json(const BxOutputSpec *o, BxJson **out);
/** output_put on the workbench, after the check. @param out the answer. Free with bx_json_free. */
BxStatus bx_output_spec_put(BxClient *c, const BxOutputSpec *o, const char *bench, BxJson **out);
/** output_put_many: several outputs at one instant, each checked first. */
BxStatus bx_output_specs_put_many(BxClient *c, const BxOutputSpec *const *outputs, size_t count, const char *bench, int all_or_nothing, BxJson **out);

#ifdef __cplusplus
}
#endif

#endif /* BX_OUTPUT_H */
