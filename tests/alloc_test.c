/*
 * The builders under an allocator that fails: a text is either what Bentrix writes or no text at all. One run of a copy's edits (a
 * transform with a regime track, the limits, the anchor), a scenario with a track and a number is made once as it should be, then
 * again with the Nth allocation failing, for every N it makes. A run that answers BX_OK must write the same texts; a run that fails
 * must write none, and a copy's failure is BX_MEMORY. (A text with a member left out - {"id":,"kind":...} - is the defect this holds.)
 *
 *   cc -std=c11 -I sdk/c sdk/c/bentrix_client.c sdk/c/bentrix_tools.c sdk/c/bentrix_scenario.c sdk/c/tests/alloc_test.c \
 *      -Wl,--wrap=malloc -Wl,--wrap=realloc -Wl,--wrap=calloc -lm -o alloc_test
 *   ./alloc_test <a copy's text, in a file>      (copy_test text base1 writes one)
 *
 * GNU ld's --wrap puts the counting allocator between the library and the C library; it is a test of the builders only.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bentrix_scenario.h"
#include "bentrix_tools.h"

static long fail_at = -1, count = 0;
static const char *stage = "";
#define STEP(call)                  \
    do {                            \
        stage = #call;              \
        st = (call);                \
        if (st != BX_OK) goto done; \
    } while (0)

void *__real_malloc(size_t n);
void *__real_realloc(void *p, size_t n);
void *__real_calloc(size_t a, size_t b);

void *__wrap_malloc(size_t n) {
    if (fail_at >= 0 && count++ == fail_at) return NULL;
    if (fail_at < 0) count++;
    return __real_malloc(n);
}
void *__wrap_realloc(void *p, size_t n) {
    if (fail_at >= 0 && count++ == fail_at) return NULL;
    if (fail_at < 0) count++;
    return __real_realloc(p, n);
}
void *__wrap_calloc(size_t a, size_t b) {
    if (fail_at >= 0 && count++ == fail_at) return NULL;
    if (fail_at < 0) count++;
    return __real_calloc(a, b);
}

typedef struct Made {
    char *copy, *scenario, *number;
} Made;

static void unmake(Made *m) {
    free(m->copy);
    free(m->scenario);
    free(m->number);
    memset(m, 0, sizeof *m);
}

/* Every step of the run, in the order it is made; the first that fails ends it and answers its status. */
static BxStatus run(const char *base, Made *out) {
    BxStatus st;
    BxCopy *c = NULL;
    BxTrack *track = NULL;
    BxScenario *s = NULL;
    memset(out, 0, sizeof *out);
    STEP(bx_track_new("mood", &track));
    STEP(bx_track_model(track, "markov"));
    STEP(bx_track_regime(track, "calm", NULL));
    STEP(bx_copy_from_text(base, &c));
    {
        BxCopyTimeSettings t = BX_COPY_TIME_SETTINGS_INIT;
        t.shuffle_days = 3;
        t.within = "weekday";
        t.pace_num = 1;
        t.pace_den = 2;
        STEP(bx_copy_time(c, &t));
    }
    {
        double hours[24];
        for (int i = 0; i < 24; i++) hours[i] = 1.0 + i / 24.0;
        BxCopyVolScaleSettings v = BX_COPY_VOL_SCALE_SETTINGS_INIT;
        v.factor = 1.25;
        v.hours = hours;
        v.hours_count = 24;
        v.track = track;
        STEP(bx_copy_vol_scale(c, &v));
    }
    {
        BxCopyNoiseSettings n = BX_COPY_NOISE_SETTINGS_INIT;
        n.share = 0.2;
        STEP(bx_copy_noise(c, &n));
    }
    {
        BxCopyLimits l = BX_COPY_LIMITS_INIT;
        l.departure = 0.5;
        l.spread_ratio = 2.0;
        STEP(bx_copy_limits(c, &l));
    }
    STEP(bx_copy_anchor(c, "path"));
    STEP(bx_copy_without(c, "noise"));
    STEP(bx_copy_text(c, &out->copy));
    STEP(bx_scenario_new("SYN-ALLOC", &s));
    STEP(bx_scenario_base(s, "vol", 0.1));
    STEP(bx_scenario_track(s, track));
    STEP(bx_scenario_trend(s, NULL));
    STEP(bx_scenario_at_minutes(s, 90.5, NULL));
    STEP(bx_scenario_text(s, &out->scenario));
    STEP(bx_recipe_number(0.1234567, &out->number));
done:
    bx_scenario_free(s);
    bx_track_free(track);
    bx_copy_free(c);
    if (st != BX_OK) unmake(out);
    return st;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: alloc_test <file holding a copy's text>\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    static char base[1 << 16];
    size_t n = fread(base, 1, sizeof base - 1, f);
    base[n] = 0;
    fclose(f);

    Made ref;
    count = 0;
    BxStatus st = run(base, &ref);
    long total = count;
    if (st != BX_OK || !ref.copy || !ref.scenario || !ref.number) {
        printf("FAIL: the run does not make its texts with a working allocator: %s\n", bx_client_last_error());
        return 1;
    }
    int failed = 0, refused = 0;
    for (long k = 0; k < total + 2; k++) {
        Made got;
        fail_at = k;
        count = 0;
        st = run(base, &got);
        fail_at = -1;
        if (st == BX_OK) {
            if (!got.copy || !got.scenario || !got.number || strcmp(got.copy, ref.copy) != 0 || strcmp(got.scenario, ref.scenario) != 0 || strcmp(got.number, ref.number) != 0) {
                printf("FAIL: allocation %ld failed and the run answered BX_OK with other texts:\n%s\n%s\n", k, got.copy ? got.copy : "(none)", ref.copy);
                failed++;
            }
        } else {
            refused++;
            if (got.copy || got.scenario || got.number) {
                printf("FAIL: allocation %ld failed and a text came back with %s\n", k, bx_status_str(st));
                failed++;
            }
            if (st != BX_MEMORY) {
                printf("FAIL: allocation %ld failed in %s and the run answered %s, not BX_MEMORY (%s)\n", k, stage, bx_status_str(st), bx_client_last_error());
                failed++;
            }
        }
        unmake(&got);
    }
    unmake(&ref);
    if (failed) {
        printf("alloc: %d failed over %ld allocations\n", failed, total);
        return 1;
    }
    printf("alloc: every check passed over %ld allocations, %d runs refused\n", total, refused);
    return 0;
}
