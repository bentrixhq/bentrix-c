/*
 * The C Bench's walk against a running Bentrix (bentrix --serve over a practice tape): the common tasks - a refusal read as
 * an answer, a step, a buy with a stop and a target, a modify, a part closed, close_all, the account and the deals - through
 * bentrix_bench.h, the layer generated from the Bench table. What it saw is printed as JSON for sdk/python/tests/test_bench.py,
 * which holds it to the engine's own walk over the same tape.
 *
 *   cc -std=c11 -I sdk/c sdk/c/bentrix_client.c sdk/c/bentrix_tools.c sdk/c/bentrix_bench.c sdk/c/benchwalk.c -lm -o benchwalk
 *   LOCALAPPDATA=<the serve's> ./benchwalk            (Windows: link ws2_32)
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bentrix_bench.h"
#include "bentrix_tools.h"

#define CHECK(cond, what)                                                                  \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            fprintf(stderr, "FAILED %d: %s (%s)\n", __LINE__, what, bx_client_last_error()); \
            return 1;                                                                      \
        }                                                                                  \
    } while (0)

#define OK(call) CHECK((call) == BX_OK, #call)

static int ends_with(const char *s, const char *tail) {
    size_t n = strlen(s), t = strlen(tail);
    return n >= t && strcmp(s + n - t, tail) == 0;
}

int main(void) {
    BxClient *c = NULL;
    BxBench *b = NULL;
    BxBench *kept = NULL;
    OK(bx_connect(&c, "c-bench"));
    OK(bx_bench_open(c, NULL, &b));
    const char *const *markets = NULL;
    size_t n_markets = 0;
    OK(bx_bench_markets(b, &markets, &n_markets));
    CHECK(n_markets == 1 && strcmp(markets[0], "XAUUSD") == 0, "the markets");

    /* a refusal is an answer, with its words */
    BxAnswer refused;
    OK(bx_bench_buy(b, 0.001, NULL, &refused));
    CHECK(!refused.ok && refused.kind && strcmp(refused.kind, "volume_out_of_range") == 0, "the refusal's kind");
    CHECK(refused.reason && refused.remedy && strstr(refused.remedy, "volume_min") && refused.docs && ends_with(refused.docs, "go/concept.volume/"), "the refusal's words");

    BxBenchStepOptions h1 = BX_BENCH_STEP_OPTIONS_INIT;
    h1.interval = "H1";
    BxCandle first;
    int moved = 0;
    OK(bx_bench_step(b, &h1, &first, &moved));
    CHECK(moved && first.time > 0 && first.close > 0, "the first step");
    const BxCandle first_saved = first; /* what the first step answered, as the engine's walk keeps it */
    int64_t group = 0;
    OK(bx_bench_group(b, "walk", &group));
    CHECK(group == 1, "a group's number");
    BxBenchBarsOptions bo = BX_BENCH_BARS_OPTIONS_INIT;
    bo.interval = "H1";
    bo.limit = 5;
    BxCandle *closed = NULL;
    size_t n_closed = 0;
    OK(bx_bench_bars(b, &bo, &closed, &n_closed));
    CHECK(n_closed == 1 && closed[0].time == first.time, "the closed candles");
    int64_t closed_time = closed[0].time;
    bx_candles_free(closed, n_closed);
    BxQuote q;
    OK(bx_bench_quote(b, NULL, &q));
    CHECK(q.symbol && q.ask > q.bid, "the quote");
    double sl = nearbyint(q.ask - 30.0), tp = nearbyint(q.ask + 30.0);
    bx_quote_clear(&q);

    BxBenchBuyOptions buy = BX_BENCH_BUY_OPTIONS_INIT;
    buy.sl = sl;
    buy.tp = tp;
    BxAnswer bought;
    OK(bx_bench_buy(b, 0.1, &buy, &bought));
    CHECK(bought.ok, "the buy");
    bx_answer_clear(&bought);
    OK(bx_bench_step(b, &h1, &first, &moved));

    BxPosition *pos = NULL;
    size_t np = 0;
    OK(bx_bench_positions(b, &pos, &np));
    CHECK(np == 1, "the positions");
    CHECK(pos[0].side == BX_SIDE_BUY && pos[0].volume == 0.1 && pos[0].sl == sl && pos[0].tp == tp, "the position");
    int64_t ticket = pos[0].ticket;
    bx_positions_free(pos, np);

    /* only what is named changes */
    BxBenchModifyOptions mo = BX_BENCH_MODIFY_OPTIONS_INIT;
    mo.sl = sl + 5.0;
    BxAnswer answer;
    OK(bx_bench_modify(b, ticket, &mo, &answer));
    CHECK(answer.ok, "the modify");
    bx_answer_clear(&answer);
    OK(bx_bench_positions(b, &pos, &np));
    CHECK(np == 1 && pos[0].sl == sl + 5.0 && pos[0].tp == tp, "only what was named changes");
    bx_positions_free(pos, np);

    /* part of it closed, then the rest with close_all; then close_all with nothing open is an answer */
    BxBenchCloseOptions co = BX_BENCH_CLOSE_OPTIONS_INIT;
    co.lots = 0.04;
    OK(bx_bench_close(b, ticket, &co, &answer));
    CHECK(answer.ok, "the part closed");
    bx_answer_clear(&answer);
    OK(bx_bench_step(b, &h1, &first, &moved));
    OK(bx_bench_positions(b, &pos, &np));
    CHECK(np == 1 && pos[0].volume == 0.06, "the rest");
    bx_positions_free(pos, np);
    OK(bx_bench_close_all(b, NULL, &answer));
    CHECK(answer.ok, "close_all");
    bx_answer_clear(&answer);
    OK(bx_bench_step(b, &h1, &first, &moved));
    OK(bx_bench_positions(b, &pos, &np));
    CHECK(np == 0, "a position stayed");
    bx_positions_free(pos, np);
    OK(bx_bench_close_all(b, NULL, &answer));
    {
        int ok = 0;
        int64_t closed_n = bx_json_int(bx_json_get(answer.raw, "closed"), &ok);
        CHECK(answer.ok && ok && closed_n == 0, "close_all with nothing open");
    }
    bx_answer_clear(&answer);

    /* the account and the deals */
    BxAccount account;
    OK(bx_bench_account(b, &account));
    CHECK(account.equity == account.balance && account.balance != 10000.0, "the account");
    double balance = account.balance;
    CHECK(account.currency && strcmp(account.currency, "USD") == 0, "the account's currency");
    bx_account_clear(&account);
    BxDeal *deals = NULL;
    size_t nd = 0;
    OK(bx_bench_deals(b, &deals, &nd));
    int ins = 0, outs = 0;
    BxJson *seen_deals = bx_json_new_array();
    CHECK(seen_deals != NULL, "memory");
    for (size_t i = 0; i < nd; i++) {
        if (deals[i].entry == BX_DEAL_ENTRY_IN) ins++;
        if (deals[i].entry == BX_DEAL_ENTRY_OUT) outs++;
        BxJson *row = bx_json_new_array();
        CHECK(row != NULL, "memory");
        bx_json_push(row, bx_json_new_string(bx_deal_entry_str(deals[i].entry)));
        bx_json_push(row, bx_json_new_string(bx_side_str(deals[i].side)));
        bx_json_push(row, bx_json_new_number(deals[i].volume));
        bx_json_push(seen_deals, row);
    }
    bx_deals_free(deals, nd);
    CHECK(ins == 1 && outs == 2, "the deals");

    /* the events of the log, and a kept workbench that reads its own book */
    BxEvent *events = NULL;
    size_t ne = 0;
    OK(bx_bench_events(b, &events, &ne));
    size_t logged = 0;
    for (size_t i = 0; i < ne; i++) logged += events[i].seq != INT64_MIN;
    bx_events_free(events, ne);
    CHECK(logged >= 6, "the events");
    OK(bx_bench_keep(b, "kept", &kept));
    OK(bx_bench_positions(kept, &pos, &np));
    CHECK(np == 0, "the kept workbench reads");
    bx_positions_free(pos, np);

    /* past the days' end, advance stands at their last moment */
    int64_t end = 0;
    OK(bx_bench_advance(b, 4102444800000LL, &end));
    CHECK(end > 0 && end < 4102444800000LL, "the days' end");

    /* a workbench resource by its address: the same book as by its three parts */
    {
        BxJson *by_address = NULL, *by_parts = NULL, *vars = bx_json_new_object();
        const char *tail = bx_bench_uri(b) + strlen("bentrix://");
        char *home = (char *)malloc(strlen(tail) + 1);
        CHECK(home != NULL, "memory");
        memcpy(home, tail, strlen(tail) + 1);
        char *owner = strchr(home, '/');
        CHECK(owner != NULL, "an address");
        *owner++ = 0;
        char *rest = strchr(owner, '/');
        CHECK(rest != NULL, "an address");
        *rest++ = 0;
        char *name = strrchr(rest, '/');
        CHECK(name != NULL, "an address");
        name++;
        bx_json_set_string(vars, "home", home);
        bx_json_set_string(vars, "owner", owner);
        bx_json_set_string(vars, "bench", name);
        OK(bx_read_trade_book(c, bx_bench_uri(b), &by_address));
        OK(bx_client_read_resource(c, "bentrix://{home}/{owner}/bench/{bench}/book", vars, &by_parts));
        char *a = NULL, *p = NULL;
        OK(bx_json_dump(by_address, &a));
        OK(bx_json_dump(by_parts, &p));
        CHECK(strcmp(a, p) == 0, "the book by its address");
        bx_string_free(a);
        bx_string_free(p);
        bx_json_free(by_address);
        bx_json_free(by_parts);
        bx_json_free(vars);
        free(home);
    }

    /* what was seen, as the engine's own walk sees it */
    {
        BxJson *seen = bx_json_new_object();
        BxJson *ref = bx_json_new_array(), *first_j = bx_json_new_object(), *bars = bx_json_new_array();
        CHECK(seen && ref && first_j && bars, "memory");
        bx_json_push(ref, bx_json_new_string(refused.outcome_word));
        bx_json_push(ref, bx_json_new_string(refused.kind));
        bx_json_push(ref, bx_json_new_string(refused.reason));
        bx_json_set(seen, "refused", ref);
        bx_json_set_int(first_j, "time", first_saved.time);
        bx_json_set_number(first_j, "open", first_saved.open);
        bx_json_set_number(first_j, "high", first_saved.high);
        bx_json_set_number(first_j, "low", first_saved.low);
        bx_json_set_number(first_j, "close", first_saved.close);
        bx_json_set_number(first_j, "volume", first_saved.volume);
        bx_json_set(seen, "first", first_j);
        bx_json_set_int(seen, "group", group);
        bx_json_push(bars, bx_json_new_int(closed_time));
        bx_json_set(seen, "bars", bars);
        bx_json_set(seen, "deals", seen_deals);
        bx_json_set_number(seen, "balance", balance);
        bx_json_set_int(seen, "end", end);
        char *text = NULL;
        OK(bx_json_dump(seen, &text));
        printf("%s\nPASS\n", text);
        bx_string_free(text);
        bx_json_free(seen);
    }
    bx_answer_clear(&refused);
    bx_bench_free(kept);
    bx_bench_free(b);
    bx_client_close(c);
    return 0;
}
