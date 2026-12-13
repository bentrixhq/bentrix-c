/*
 * bentrix_client.h - Bentrix's client of a running Bentrix, for C11 (the other half beside bentrix.h, the engine in
 * your own process). Two files a program adds to any build: this header and bentrix_client.c. No dependency beyond the
 * C library and the platform's own sockets (POSIX, or Winsock: link ws2_32 on Windows). C++ includes it as it is.
 *
 *   #include "bentrix_client.h"
 *   BxClient *c = NULL;
 *   if (bx_client_connect(&c, NULL) != BX_OK) {            // NULL options: find the running Bentrix, pair, connect
 *       fprintf(stderr, "%s (%s)\n", bx_client_last_error(), bx_client_last_error_kind());
 *       return 1;
 *   }
 *   BxJson *state = NULL;
 *   if (bx_client_call(c, "get_state", NULL, &state) == BX_OK) {
 *       // read it with bx_json_get(state, "key"), bx_json_at(state, i), bx_json_number / bx_json_string
 *       bx_json_free(state);
 *   }
 *   bx_client_close(c);
 *
 * Conventions, the engine header's own (bentrix.h):
 *   - Every symbol starts bx_, every type Bx, every macro and enumerator BX_. Nothing else is exported.
 *   - A function that can fail returns a BxStatus (BX_OK is 0) and writes its result through an out-parameter. An
 *     out-parameter is set to NULL or zero when the function fails, so a caller's cleanup is one unconditional sequence.
 *   - The words of a failure are bx_client_last_error() and bx_client_last_error_kind() (the server's machine word,
 *     "" when it gave none), valid on this thread until its next bx_client_* or bx_json_* call. They are the client's
 *     own: bx_last_error() of bentrix.h is the engine's, and a program that links both reads the one that matches the
 *     call it made. For the same reason the client's strings are released with bx_string_free, never the engine's bx_free
 *     (the two libraries may not share an allocator).
 *   - A handle (BxClient, BxJob, BxWatch, BxJson) is released by the function named in the comment of the function that
 *     gave it. Every releaser accepts NULL. A string a function returns directly (bx_client_last_error, bx_client_url) is
 *     borrowed, and the comment says until when.
 *   - A BxClient is used by one thread at a time; two clients are independent. There is no global initialiser: Winsock
 *     is started inside bx_client_connect and counted.
 *   - Time is int64_t milliseconds since 1970 UTC, named _ms.
 */
#ifndef BX_CLIENT_H
#define BX_CLIENT_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** What a call came to. Branch on it; the words are bx_client_last_error(). */
typedef enum BxStatus {
    BX_OK = 0,
    /** A tool ran and answered isError (the product's own sentence), or needs input only Bentrix's window can give. Not a failure of the call: an order's refusal is an answer, see the Bench layer. */
    BX_REFUSED = 1,
    /** The request itself was refused (a JSON-RPC error): the kind is the server's code. */
    BX_RPC = 2,
    /** No running Bentrix was found: no readable endpoint file, or a stale one. */
    BX_NOT_RUNNING = 3,
    /** Bentrix refused to pair: a wrong or missing secret. */
    BX_PAIRING_REFUSED = 4,
    /** The server's catalogue is on another major line than the one this client was built from. */
    BX_INCOMPATIBLE = 5,
    /** Nothing arrived within the wait (a stream's pull, a job's wait, a call's own limit). */
    BX_TIMEOUT = 6,
    /** The caller gave something this function cannot use (a NULL it needs, an options struct with size 0, a template it cannot fill). */
    BX_ARGUMENT = 7,
    /** An allocation failed. */
    BX_MEMORY = 8,
    /** The transport failed: no connection, a send or a read that broke, an answer that is not HTTP or not JSON. */
    BX_IO = 9,
    /** A stream has ended (the workbench's clock went back behind its cursor: read on from bx_watch_cursor()). */
    BX_DONE = 10
} BxStatus;

/** The name of a status, for a log line: "BX_OK", "BX_REFUSED", .... Borrowed, static. */
const char *bx_status_str(BxStatus s);

/** The words of this thread's last failure. Borrowed: valid until this thread's next bx_client_* or bx_json_* call. Never NULL. */
const char *bx_client_last_error(void);
/** The server's machine word for the last failure (busy, expired, insufficient_scope, ...), "" when it gave none. Borrowed as bx_client_last_error. Never NULL. */
const char *bx_client_last_error_kind(void);
/**
 * Set this thread's error to a formatted sentence (and an empty kind) and answer status: for the generated tool layer and for a
 * program's own wrappers that want to fail the way the client does.
 */
BxStatus bx_client_fail(BxStatus status, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
/** Like bx_client_fail, with the kind the words carry (a tool's machine word, an order's refusal kind). A NULL kind is empty. */
BxStatus bx_client_fail_kind(BxStatus status, const char *kind, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;
/** Release a string this library handed back. Accepts NULL. */
void bx_string_free(char *p);

/* ---- JSON ------------------------------------------------------------------------------------------------------ */

/** A JSON value. Opaque. Parsed, built by hand or read out of an answer; every reader below is non-failing. */
typedef struct BxJson BxJson;

typedef enum BxJsonType { BX_JSON_NULL = 0, BX_JSON_BOOL, BX_JSON_INT, BX_JSON_DOUBLE, BX_JSON_STRING, BX_JSON_ARRAY, BX_JSON_OBJECT } BxJsonType;

/** Parse text (UTF-8, at most 256 levels deep). @return BX_OK, BX_IO on bad JSON, BX_MEMORY. Free *out with bx_json_free. */
BxStatus bx_json_parse(const char *text, BxJson **out);
/** Write a value as compact JSON: an object member that is null is left out (an argument not given is absent, never null). Free *out with bx_string_free. @return BX_ARGUMENT for a number that is not finite. */
BxStatus bx_json_dump(const BxJson *j, char **out);
/** Release a value and everything under it. Accepts NULL. */
void bx_json_free(BxJson *j);

/** The value's type; BX_JSON_NULL for NULL. */
BxJsonType bx_json_type(const BxJson *j);
/** An object's member by key, or NULL. Borrowed from j: valid until j is freed or changed. */
const BxJson *bx_json_get(const BxJson *j, const char *key);
/** An array's element, or NULL out of range. Borrowed from j. */
const BxJson *bx_json_at(const BxJson *j, size_t i);
/** An array's length, an object's member count, 0 for anything else. */
size_t bx_json_len(const BxJson *j);
/** The key of an object's i-th member (members keep the order they were written in), or NULL. Borrowed from j. */
const char *bx_json_key_at(const BxJson *j, size_t i);
/** A number as a double (an integer is converted), NAN where the value is not a number. */
double bx_json_number(const BxJson *j);
/** A whole number as int64_t; 0 and *ok = 0 where the value is not an integer (or a double with an integer value in range). ok may be NULL. */
int64_t bx_json_int(const BxJson *j, int *ok);
/** A string's text, or NULL where the value is not a string. Borrowed from j: valid until j is freed or changed. */
const char *bx_json_string(const BxJson *j);
/** A boolean as 1 or 0; def where the value is not a boolean. */
int bx_json_bool(const BxJson *j, int def);

/** A new null / true-or-false / integer / double / string value, or NULL on allocation failure. Free with bx_json_free, or hand to bx_json_set / bx_json_push, which take it over. */
BxJson *bx_json_new_null(void);
BxJson *bx_json_new_bool(int b);
BxJson *bx_json_new_int(int64_t i);
BxJson *bx_json_new_number(double d);
BxJson *bx_json_new_string(const char *s);
BxJson *bx_json_new_object(void);
BxJson *bx_json_new_array(void);
/** Put value under key of an object, replacing a member of that key. TAKES OVER value, on success and on failure alike. @return BX_OK, BX_ARGUMENT (j is not an object), BX_MEMORY. */
BxStatus bx_json_set(BxJson *j, const char *key, BxJson *value);
/** Append value to an array. TAKES OVER value, on success and on failure alike. @return BX_OK, BX_ARGUMENT (j is not an array), BX_MEMORY. */
BxStatus bx_json_push(BxJson *j, BxJson *value);
/** A deep copy of a value, or NULL on allocation failure (or for NULL). Free with bx_json_free. */
BxJson *bx_json_clone(const BxJson *j);
/** A new array of strings / whole numbers / doubles from a C array, or NULL on allocation failure (a NULL string is left as null). Free with bx_json_free, or hand to bx_json_set. */
BxJson *bx_json_new_strings(const char *const *items, size_t count);
BxJson *bx_json_new_ints(const int64_t *items, size_t count);
BxJson *bx_json_new_numbers(const double *items, size_t count);
/** Shorthands that make the value and put it: a string, a number, an integer, a boolean. */
BxStatus bx_json_set_string(BxJson *j, const char *key, const char *s);
BxStatus bx_json_set_number(BxJson *j, const char *key, double d);
BxStatus bx_json_set_int(BxJson *j, const char *key, int64_t i);
BxStatus bx_json_set_bool(BxJson *j, const char *key, int b);

/* ---- the connection -------------------------------------------------------------------------------------------- */

typedef struct BxClient BxClient;

/**
 * How to connect. Declare with BX_CLIENT_OPTIONS_INIT; a struct whose size is 0 is refused with BX_ARGUMENT, never read as zeros.
 * url and token together are used exactly as given; otherwise the running application is found through its agents folder
 * and paired with.
 */
typedef struct BxClientOptions {
    size_t size;                    /**< sizeof(BxClientOptions): set by BX_CLIENT_OPTIONS_INIT. */
    const char *url;                /**< The endpoint, http://127.0.0.1:<port>/..., or NULL to discover it. */
    const char *token;              /**< The bearer token of an existing pairing, or NULL to pair. */
    const char *agents_folder;      /**< Where Bentrix's agents folder is, or NULL for the default. */
    const char *name;               /**< The name to pair under, or NULL for BENTRIX_AGENT_NAME, else "bentrix-c-sdk". */
    const char *catalogue_version;  /**< The catalogue major line this client was built against (its BX_CATALOGUE_VERSION, "4.14.0" now): a server on another major is BX_INCOMPATIBLE. NULL: no check. */
    int64_t timeout_ms;             /**< One call's limit in milliseconds; INT64_MIN for the default (60 000). */
    const char *key;                /**< A key made on this computer (Settings > Agents > Add an agent), presented as the bearer: nothing is paired. NULL or "" is BENTRIX_AGENT_KEY, else a pairing. A key for another computer (bxr_...) is carried over a sealed link by the engine library (libbentrix, opened at run time), through BENTRIX_AGENT_HOST when set, else the relay. */
} BxClientOptions;

/** Sets .size and every field to "absent". */
#define BX_CLIENT_OPTIONS_INIT { sizeof(BxClientOptions), NULL, NULL, NULL, NULL, NULL, INT64_MIN, NULL }

/**
 * Find the running Bentrix, pair, connect (or use the url and token given).
 * @param out the client, or NULL on failure. Free with bx_client_close.
 * @param options NULL for all defaults.
 * @return BX_OK, BX_NOT_RUNNING, BX_PAIRING_REFUSED, BX_INCOMPATIBLE, BX_ARGUMENT, BX_IO, BX_MEMORY.
 */
BxStatus bx_client_connect(BxClient **out, const BxClientOptions *options);
/** Release a client. Accepts NULL. */
void bx_client_close(BxClient *c);
/** The endpoint's address. Borrowed: valid until bx_client_close. */
const char *bx_client_url(const BxClient *c);

/**
 * One tool by its wire name. args is a JSON object (NULL: none; a member that is null is left out). The answer is the tool's
 * structured content, or its text read as JSON, or an empty object.
 * @param out the answer, or NULL on failure. Free with bx_json_free.
 * @return BX_OK; BX_REFUSED where the tool answered isError (the words are its own sentence, the kind its machine word) or needs
 *         input only Bentrix's window can give; BX_RPC, BX_IO, BX_TIMEOUT, BX_ARGUMENT, BX_MEMORY.
 */
BxStatus bx_client_call(BxClient *c, const char *tool, const BxJson *args, BxJson **out);

/**
 * One resource by its URI template and its variables (a JSON object, or NULL): {name} and {?a,b} are filled, a null optional
 * is left out, and a bench given as a bentrix://<home>/<owner>/bench/<name> address stands for its three parts.
 * @param out the resource's JSON, or NULL on failure. Free with bx_json_free.
 */
BxStatus bx_client_read_resource(BxClient *c, const char *uri_template, const BxJson *vars, BxJson **out);
/** Every page of a cursor-paged resource, following `next` until it is absent. @param out a JSON array of the pages, or NULL on failure. Free with bx_json_free. */
BxStatus bx_client_read_pages(BxClient *c, const char *uri_template, const BxJson *vars, BxJson **out);

/**
 * Wait once on an event's stream: the server answers {items, next} when something arrives or timeout_ms passes (items empty).
 * Give `next` back as `after` to read on; NULL or "" asks only for what is new. The wait is given its time and fifteen seconds more.
 * @param out {items, next}, or NULL on failure. Free with bx_json_free.
 */
BxStatus bx_client_wait(BxClient *c, const char *uri_template, const BxJson *vars, const char *after, int64_t timeout_ms, BxJson **out);

/** Refuse a server on another major line of the catalogue: asks agent_whoami. @return BX_OK, BX_INCOMPATIBLE, or what bx_client_call returns. */
BxStatus bx_client_verify_catalogue(BxClient *c, const char *expected_version);

/* ---- jobs ------------------------------------------------------------------------------------------------------ */

typedef struct BxJob BxJob;

/**
 * A long operation: whether the server answered at once or with a handle.
 * @param out the job, or NULL on failure. Free with bx_job_free.
 */
BxStatus bx_client_call_job(BxClient *c, const char *tool, const BxJson *args, BxJob **out);
/** The job's handle ("" where the server answered at once). Borrowed: valid until bx_job_free. */
const char *bx_job_handle(const BxJob *job);
/**
 * Poll until the job completes. timeout_ms 0 waits as long as it takes.
 * @param out the result, or NULL on failure. Free with bx_json_free.
 * @return BX_OK; BX_TIMEOUT while it is still going; BX_REFUSED where it failed or was cancelled (the words say how).
 */
BxStatus bx_job_wait(BxJob *job, int64_t timeout_ms, BxJson **out);
/** Ask the server to cancel it. */
BxStatus bx_job_cancel(BxJob *job);
/** Release a job (it keeps running on the server). Accepts NULL. */
void bx_job_free(BxJob *job);

/* ---- streams: pulled, in the shape of sqlite3_step ------------------------------------------------------------- */

typedef struct BxWatch BxWatch;

/**
 * Begin watching a stream (an event's URI template and its variables). `after` is the cursor to read since, or NULL for only what is new.
 * @param out the watch, or NULL on failure. Free with bx_watch_close.
 */
BxStatus bx_client_watch(BxClient *c, const char *uri_template, const BxJson *vars, const char *after, BxWatch **out);
/**
 * The next item. Waits up to timeout_ms for one.
 *   while ((st = bx_watch_next(w, 5000, &item)) == BX_OK) { ...; bx_json_free(item); }
 * @param out the item, or NULL when the status is not BX_OK. Free with bx_json_free.
 * @return BX_OK; BX_TIMEOUT when nothing came in the wait (call again to wait on); BX_DONE when the stream ended;
 *         BX_REFUSED, BX_RPC, BX_IO on a failure.
 */
BxStatus bx_watch_next(BxWatch *w, int64_t timeout_ms, BxJson **out);
/** The cursor to give a new watch to read on from where this one stopped. Borrowed: valid until the next bx_watch_next or bx_watch_close. */
const char *bx_watch_cursor(const BxWatch *w);
/** Release a watch. Accepts NULL. */
void bx_watch_close(BxWatch *w);

/* ---- finding the running application (also what bx_client_connect does) ---------------------------------------- */

/** The folder Bentrix writes its endpoint and secret into, its pointer followed while its process lives. Free *out with bx_string_free. */
BxStatus bx_client_agents_dir(char **out);

#ifdef __cplusplus
}
#endif

#endif /* BX_CLIENT_H */
