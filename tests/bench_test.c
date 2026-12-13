/*
 * bench_test.c - the Bench layer (bentrix_bench.h) against the fake workbench test_client.py serves: every kind of answer a
 * member gives (an order's answer, positions, candles, a paged stream, a quote, a number, another workbench, raw JSON), the
 * defaults the table gives, the symbol a member takes from the workbench's one market, the engine a workbench mounts, and
 * what raising refusals does.
 *
 *   bench_test            (the fake's agents folder is found as a person's program finds it: HOME and LOCALAPPDATA)
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bentrix_bench.h"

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
    BxClientOptions co = BX_CLIENT_OPTIONS_INIT;
    co.name = "bench-test";
    CHECK(bx_client_connect(&c, &co) == BX_OK);

    /* ---- opening: the selected one, one by name, one that is not there */
    BxBench *b = NULL;
    CHECK(bx_bench_open(c, NULL, &b) == BX_OK);
    printf("open_selected=%s %s\n", bx_bench_uri(b), bx_bench_name(b));
    bx_bench_free(b);
    BxBenchOptions bo = BX_BENCH_OPTIONS_INIT;
    bo.name = "real1";
    CHECK(bx_bench_open(c, &bo, &b) == BX_OK);
    printf("open_named=%s %s\n", bx_bench_uri(b), bx_bench_name(b));
    bx_bench_free(b);
    bo.name = "bentrix://home/owner/bench/b1";
    CHECK(bx_bench_open(c, &bo, &b) == BX_OK);
    printf("open_address=%s\n", bx_bench_name(b));
    bx_bench_free(b);
    bo.name = "nope";
    say("open_missing", bx_bench_open(c, &bo, &b));
    CHECK(b == NULL);
    BxBenchOptions bare;
    memset(&bare, 0, sizeof bare);
    say("open_bare", bx_bench_open(c, &bare, &b));

    /* the workbench every other case works on: a laboratory's b1, with one market and an engine to mount */
    bo.name = "alpha";
    bo.raise_refusals = 0;
    CHECK(bx_bench_open(c, &bo, &b) == BX_OK);
    const char *const *markets = NULL;
    size_t n_markets = 0;
    CHECK(bx_bench_markets(b, &markets, &n_markets) == BX_OK);
    printf("markets=%lu %s\n", (unsigned long)n_markets, n_markets ? markets[0] : "");

    /* ---- orders: the answer, the options, the symbol taken from the one market */
    BxAnswer a;
    BxBenchBuyOptions buy = BX_BENCH_BUY_OPTIONS_INIT;
    buy.sl = 1.0950;
    buy.tag = "t1";
    CHECK(bx_bench_buy(b, 0.1, &buy, &a) == BX_OK);
    printf("buy_ok=%d outcome=%s word=%s ticket=%lld order=%lld partial=%d reason=%s\n", a.ok, bx_outcome_str(a.outcome), a.outcome_word, (long long)a.ticket, (long long)a.order, a.partial, a.reason ? a.reason : "(none)");
    CHECK(a.raw != NULL && bx_json_get(a.raw, "outcome") != NULL);
    bx_answer_clear(&a);
    bx_answer_clear(&a); /* twice is safe */
    /* a refusal is an answer, not a failure */
    CHECK(bx_bench_sell(b, 100.0, NULL, &a) == BX_OK);
    printf("sell_ok=%d outcome=%s reason=%s kind=%s remedy=%s docs=%s\n", a.ok, bx_outcome_str(a.outcome), a.reason, a.kind, a.remedy, a.docs);
    bx_answer_clear(&a);
    /* a ticket, a pending order's kind and a moment */
    BxBenchPendingOptions pend = BX_BENCH_PENDING_OPTIONS_INIT;
    pend.expires = 1700000000000LL;
    CHECK(bx_bench_pending(b, "buy_limit", 1.09, 0.2, &pend, &a) == BX_OK);
    bx_answer_clear(&a);
    CHECK(bx_bench_close(b, 77, NULL, &a) == BX_OK);
    printf("close=%s ticket=%lld\n", a.outcome_word, (long long)a.ticket); /* the ticket is under last_answer */
    bx_answer_clear(&a);
    int64_t group = 0;
    CHECK(bx_bench_group(b, "basket", &group) == BX_OK);
    printf("group=%lld\n", (long long)group);

    /* ---- reading: positions and orders of the book, the account, deals and events, quote, bars */
    BxPosition *positions = NULL;
    size_t np = 0;
    CHECK(bx_bench_positions(b, &positions, &np) == BX_OK);
    printf("positions=%lu\n", (unsigned long)np);
    if (np > 0) {
        printf("p0=%lld %s %s %.1f %.5f sl=%.5f profit=%.2f tag=%s group=%lld trail_nan=%d opened=%lld\n", (long long)positions[0].ticket, positions[0].symbol, bx_side_str(positions[0].side), positions[0].volume, positions[0].price_open, positions[0].sl, positions[0].profit, positions[0].tag ? positions[0].tag : "(none)", (long long)positions[0].group, isnan(positions[0].trail), (long long)positions[0].opened_ms);
    }
    if (np > 1) printf("p1=%s tag_null=%d group_none=%d\n", bx_side_str(positions[1].side), positions[1].tag == NULL, positions[1].group == INT64_MIN);
    bx_positions_free(positions, np);
    BxOrder *orders = NULL;
    size_t no = 0;
    CHECK(bx_bench_orders(b, &orders, &no) == BX_OK);
    printf("orders=%lu kind0=%s\n", (unsigned long)no, no ? bx_order_kind_str(orders[0].kind) : "");
    bx_orders_free(orders, no);
    BxAccount acct;
    CHECK(bx_bench_account(b, &acct) == BX_OK);
    printf("account=%s %.2f %.2f lev=%lld level_nan=%d\n", acct.currency, acct.balance, acct.equity, (long long)acct.leverage, isnan(acct.margin_level_pct));
    bx_account_clear(&acct);
    BxDeal *deals = NULL;
    size_t nd = 0;
    CHECK(bx_bench_deals(b, &deals, &nd) == BX_OK);
    printf("deals=%lu entry0=%s reason0=%s entry2=%s reason_unknown=%d\n", (unsigned long)nd, bx_deal_entry_str(deals[0].entry), bx_deal_reason_str(deals[0].reason), bx_deal_entry_str(deals[2].entry), deals[1].reason == BX_DEAL_REASON_UNKNOWN);
    bx_deals_free(deals, nd);
    BxEvent *events = NULL;
    size_t ne = 0;
    CHECK(bx_bench_events(b, &events, &ne) == BX_OK);
    printf("events=%lu type0=%s\n", (unsigned long)ne, ne ? events[0].type : "");
    bx_events_free(events, ne);
    BxJson *history = NULL;
    CHECK(bx_bench_order_history(b, &history) == BX_OK);
    printf("order_history=%lu\n", (unsigned long)bx_json_len(history));
    bx_json_free(history);
    BxQuote q;
    CHECK(bx_bench_quote(b, NULL, &q) == BX_OK);
    printf("quote=%s %.5f %.5f %lld\n", q.symbol ? q.symbol : "(none)", q.bid, q.ask, (long long)q.at_ms);
    bx_quote_clear(&q);
    BxBenchQuoteOptions qo = BX_BENCH_QUOTE_OPTIONS_INIT;
    qo.symbol = "GBPUSD";
    CHECK(bx_bench_quote(b, &qo, &q) == BX_OK);
    printf("quote_other_none=%d\n", q.symbol == NULL);
    bx_quote_clear(&q);
    BxCandle *candles = NULL;
    size_t nc = 0;
    CHECK(bx_bench_bars(b, NULL, &candles, &nc) == BX_OK);
    printf("bars=%lu last_close=%.5f first_time=%lld\n", (unsigned long)nc, nc ? candles[nc - 1].close : 0.0, nc ? (long long)candles[0].time : 0LL);
    bx_candles_free(candles, nc);
    BxBenchBarsOptions bars = BX_BENCH_BARS_OPTIONS_INIT;
    bars.interval = "H4";
    bars.limit = 5;
    CHECK(bx_bench_bars(b, &bars, &candles, &nc) == BX_OK);
    bx_candles_free(candles, nc);
    BxJson *raw = NULL;
    CHECK(bx_bench_exposure(b, &raw) == BX_OK);
    printf("exposure_has_total=%d\n", bx_json_get(raw, "total") != NULL);
    bx_json_free(raw);
    const char *frames[] = {"M5", "H1"};
    CHECK(bx_bench_window(b, frames, 2, NULL, &raw) == BX_OK);
    bx_json_free(raw);

    /* ---- the clock */
    BxCandle closed;
    int moved = -1;
    CHECK(bx_bench_step(b, NULL, &closed, &moved) == BX_OK);
    printf("step_moved=%d time=%lld close=%.5f\n", moved, (long long)closed.time, closed.close);
    CHECK(bx_bench_step(b, NULL, &closed, &moved) == BX_OK);
    printf("step_again_moved=%d\n", moved);
    int64_t cursor = 0;
    CHECK(bx_bench_advance(b, 1700000060000LL, &cursor) == BX_OK);
    printf("advance=%lld\n", (long long)cursor);
    BxBenchRewindOptions rw = BX_BENCH_REWIND_OPTIONS_INIT;
    CHECK(bx_bench_rewind(b, 1700000000000LL, &rw, &raw) == BX_OK);
    bx_json_free(raw);
    rw.undo_deals = 1;
    CHECK(bx_bench_rewind(b, 1700000000000LL, &rw, &raw) == BX_OK);
    bx_json_free(raw);

    /* ---- state: another workbench */
    BxBench *kept = NULL;
    CHECK(bx_bench_keep(b, "after-the-fact", &kept) == BX_OK);
    printf("kept=%s %s\n", bx_bench_uri(kept), bx_bench_name(kept));
    bx_bench_free(kept);
    BxBenchCloneOptions cl = BX_BENCH_CLONE_OPTIONS_INIT;
    CHECK(bx_bench_clone(b, &cl, &kept) == BX_OK);
    bx_bench_free(kept);
    CHECK(bx_bench_manifest(b, &raw) == BX_OK);
    bx_json_free(raw);
    bx_bench_free(b);

    /* ---- raising refusals: a refused order is BX_REFUSED, with the venue's sentence and the refusal's kind, and the answer filled */
    bo.name = "alpha";
    bo.raise_refusals = 1;
    CHECK(bx_bench_open(c, &bo, &b) == BX_OK);
    BxStatus st = bx_bench_sell(b, 100.0, NULL, &a);
    say("raised", st);
    printf("raised.kind=%s\n", bx_client_last_error_kind());
    printf("raised.answer_ok=%d\n", a.ok);
    bx_answer_clear(&a);
    bx_bench_free(b);

    /* ---- more than one market: the symbol must be named */
    bo.name = "beta";
    bo.raise_refusals = 0;
    CHECK(bx_bench_open(c, &bo, &b) == BX_OK);
    say("ambiguous", bx_bench_buy(b, 0.1, NULL, &a));
    BxBenchBuyOptions named = BX_BENCH_BUY_OPTIONS_INIT;
    named.symbol = "GBPUSD";
    CHECK(bx_bench_buy(b, 0.1, &named, &a) == BX_OK);
    bx_answer_clear(&a);
    /* options declared without the macro are refused, an out-parameter that is NULL too */
    BxBenchBuyOptions zero;
    memset(&zero, 0, sizeof zero);
    say("bare_options", bx_bench_buy(b, 0.1, &zero, &a));
    say("null_out", bx_bench_buy(b, 0.1, &named, NULL));
    bx_bench_free(b);
    bx_bench_free(NULL);

    bx_client_close(c);
    return 0;
}
