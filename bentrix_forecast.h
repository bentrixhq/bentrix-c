/*
 * bentrix_forecast.h - a model's forecast on the chart, built by hand: the forecast_spec document step by step - a time form (an
 * interval) or an element form (a chart built by price: renko, kagi, line_break, point_figure, range_bars - no interval, its rule
 * in form.elements) - put through forecast_put; and an evaluation's sheet waited on: forecast_eval_make's answer is the run at
 * once, or an ask the person answers in Bentrix's window, watched on the bentrix://forecasts/eval event. A forecast never names
 * its arrival: Bentrix stamps put_ms.
 *
 *   BxForecastSpec *f = NULL;
 *   bx_forecast_spec_time("model_1", "EURUSD", "H1", anchor_ms, &f);
 *   BxForecastStep step = BX_FORECAST_STEP_INIT;   step.close = 1.1005;
 *   bx_forecast_spec_step(f, &step);
 *   bx_forecast_spec_put(client, f, bench, &answer);
 *
 * What a function is handed is copied. A handle is freed by bx_forecast_spec_free (which accepts NULL); a BxJson written through
 * an out-parameter by bx_json_free.
 */
#ifndef BX_FORECAST_H
#define BX_FORECAST_H

#include "bentrix_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The event an evaluation's sheet is watched on. */
#define BX_FORECAST_EVAL_EVENT "bentrix://forecasts/eval"

/** A band of a step: its low and high and, where given, its probability p (NAN where none). */
typedef struct BxBand {
    double lo;
    double hi;
    double p;
} BxBand;

/** One bar of a forecast; everything but close left out where absent (NAN, NULL and 0, INT64_MIN). */
typedef struct BxForecastStep {
    size_t size;
    double close;
    double open;
    double high;
    double low;
    double volume;
    const BxBand *bands;
    size_t bands_count;
    /** Quantiles by level ("0.05"): the levels and their values. */
    const char *const *quantile_levels;
    const double *quantile_values;
    size_t quantiles_count;
    const double *samples;
    size_t samples_count;
    /** When the step is expected - on every step or none; what places an element form on a chart by time. INT64_MIN: none. */
    int64_t expected_ms;
} BxForecastStep;
/** Sets .size and every member to "absent". */
#define BX_FORECAST_STEP_INIT { sizeof(BxForecastStep), 0.0, NAN, NAN, NAN, NAN, NULL, 0, NULL, NULL, 0, NULL, 0, INT64_MIN }

/** The forecast_spec document. anchor_ms is the open of the last closed bar (or the moment of the last closed element) it is made at; step 1 is the one after it. Opaque. */
typedef struct BxForecastSpec BxForecastSpec;
/** A forecast of timeframe's bars, drawn as candles. @param out the forecast, or NULL on failure. Free with bx_forecast_spec_free. */
BxStatus bx_forecast_spec_time(const char *model, const char *symbol, const char *timeframe, int64_t anchor_ms, BxForecastSpec **out);
/** A forecast of a chart built by price: no interval, `elements` its rule as JSON text (NULL for the chart's own). */
BxStatus bx_forecast_spec_elements(const char *model, const char *symbol, const char *chart_type, int64_t anchor_ms, const char *elements, BxForecastSpec **out);
void bx_forecast_spec_free(BxForecastSpec *f);
/** A step, after those before it. */
BxStatus bx_forecast_spec_step(BxForecastSpec *f, const BxForecastStep *step);
BxStatus bx_forecast_spec_epoch(BxForecastSpec *f, int64_t epoch);
BxStatus bx_forecast_spec_note(BxForecastSpec *f, const char *note);
/** How the forecast looks, as JSON text. */
BxStatus bx_forecast_spec_look(BxForecastSpec *f, const char *look);
/** The document. @param out the JSON, or NULL on failure. Free with bx_json_free. */
BxStatus bx_forecast_spec_json(const BxForecastSpec *f, BxJson **out);
/** forecast_put on the workbench: its arrival, its state, where it stands on each chart. @param out the answer. Free with bx_json_free. */
BxStatus bx_forecast_spec_put(BxClient *c, const BxForecastSpec *f, const char *bench, BxJson **out);
/** forecast_put_many: several markets and models at one instant. */
BxStatus bx_forecast_specs_put_many(BxClient *c, const BxForecastSpec *const *forecasts, size_t count, const char *bench, int all_or_nothing, BxJson **out);

/**
 * The run to drive, from forecast_eval_make's answer: its eval at once, or - over days the workbench's laboratory does not hold -
 * the person's answer on the sheet, watched on BX_FORECAST_EVAL_EVENT: started answers the run's id; declined is BX_REFUSED with the
 * kind "declined_by_the_person" (not a failure: nothing was made or fetched); failed is BX_REFUSED with the kind "eval_failed" and
 * Bentrix's why. No tool answers the sheet. idle_limit waits in a row with no move of this ask end the watch with BX_TIMEOUT (never,
 * when 0).
 * @param made forecast_eval_make's answer.
 * @param eval the run's id.
 */
BxStatus bx_forecast_eval_started(BxClient *c, const BxJson *made, int64_t timeout_ms, int idle_limit, int64_t *eval);

#ifdef __cplusplus
}
#endif

#endif /* BX_FORECAST_H */
