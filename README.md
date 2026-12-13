# Bentrix SDK for C

The C client of [Bentrix](https://bentrix.net) — charts, a replay laboratory and trading through your own MetaTrader — for a program or an agent.

It finds the Bentrix running on this computer through the agents folder Bentrix writes at every start, pairs with it under the name you give — the name you see in ☰ › Settings › **Agents**, where the pairing's permissions are set — and calls every tool of Bentrix's capability catalogue over MCP. Nothing is typed: no address, no key.

The client is generated from the catalogue of the Bentrix release it came with, and checks when it connects that the running Bentrix serves the same major version.

## What you need

A C11 compiler, and Bentrix open on the same computer. No library beyond the C library and the platform's own sockets (POSIX, or Winsock on Windows: link `ws2_32`). It compiles without a warning under `-std=c11 -Wall -Wextra -Wpedantic` (gcc and clang) and MSVC's `/W4`; macOS is the same POSIX code and has not been run (`UNVERIFIED`).

## Install

Add the files you use to your build, or build the library with CMake:

| File | What it is |
|---|---|
| `bentrix_client.{h,c}` | the connection: JSON, loopback HTTP, MCP, pairing, jobs and streams |
| `bentrix_tools.{h,c}` | one function for each tool of the catalogue, typed |
| `bentrix_bench.{h,c}` | the workbench object: its records and its calls in plain structs |
| `bentrix_scenario.{h,c}` | a scenario, a copy of a recording, a curriculum and a space built from code |
| `bentrix_forecast.{h,c}`, `bentrix_output.{h,c}` | a model's forecast and its outputs on the chart |

```bash
cc -std=c11 -I bentrix-c bentrix_client.c bentrix_tools.c bentrix_bench.c my_agent.c -lm -o my_agent        # on Windows link ws2_32
# or
cmake -S bentrix-c -B build && cmake --build build && ctest --test-dir build --output-on-failure
```

The CMake build installs the library, its headers, a `Bentrix::client` target and a `bentrix-client.pc` for pkg-config.

## Connect

```c
#include <stdio.h>
#include "bentrix_tools.h"

int main(void) {
    BxClient *c = NULL;
    if (bx_connect(&c, "my-agent") != BX_OK) {
        fprintf(stderr, "%s\n", bx_client_last_error());
        return 1;
    }
    BxJson *state = NULL;
    if (bx_get_state(c, NULL, &state) == BX_OK) {
        /* read it with bx_json_get(state, "key"), bx_json_at(state, i), bx_json_string, bx_json_number */
        bx_json_free(state);
    }
    bx_client_close(c);
    return 0;
}
```

Every function that can fail returns a `BxStatus` (`BX_OK` is 0) and writes its result through an out-parameter, which it sets to `NULL` when it fails. The words of a failure are `bx_client_last_error()`. A function that hands back something to free says which function frees it; a refusal of an order is an answer to read (`BxAnswer`), never a failure of the call.

`BxClientOptions.key` (or `BENTRIX_AGENT_KEY`) presents a key made on this computer (Settings › Agents › Add an agent, or one made on your account page): the key is the bearer, nothing is paired and `local.secret` is not read. Keep a key in your own secret store, never in a repository; it is the whole of the agent's access, and Settings › Agents lists it, narrows it and revokes it.

A key made on **another** computer (`bxr_...`, from that computer's Settings › Agents › Add an agent) goes through the engine library, `libbentrix`, which Bentrix's installer puts in its folder (`BENTRIX_FFI` names the file and `BENTRIX_FFI_DIR` its folder, if it is elsewhere): the library opens a sealed link to that computer and this client talks to it through a door on this one, so no application needs to run here. The same `key` argument and `BENTRIX_AGENT_KEY` carry it; the link ends with the process.

## The workbench

`bentrix_bench.h` is the workbench as plain structs and functions:

```c
#include "bentrix_bench.h"
/* ... with a connected client c: */
BxBench *b = NULL;
if (bx_bench_open(c, NULL, &b) == BX_OK) {        /* the workbench the application shows */
    BxAccount account;
    if (bx_bench_account(b, &account) == BX_OK) {
        printf("equity %.2f\n", account.equity);
        bx_account_clear(&account);
    }
    bx_bench_free(b);
}
```

## Scenarios from code

`bentrix_scenario.h` builds a scenario, a copy of a recording, a curriculum or a space in code. Its text is byte for byte what Bentrix writes for the same thing, and a builder's settings are a struct with a size field and an `_INIT` macro, so a program built against an older header keeps working with a newer library.

## The engine in your own process

`walk.c` and the engine's header `include/bentrix.h` run Bentrix's engine inside your program, with no window. The engine is Bentrix's own library, `libbentrix`, which Bentrix's installer puts in its folder (`%LOCALAPPDATA%\Programs\BENTRIX\libbentrix.dll` on Windows). It runs for a computer signed in to Bentrix with Plus or Pro; with Free, connect to the running application as above.

## Changes

**0.3.906** - the first release of the C client as a repository of its own. Before it, the C++ repository carried one C example (`walk.c`, the engine in your own process) in a folder `c/`; that example is here now, so there is nothing to migrate. The client is generated for the catalogue's major line 5 and refuses a running Bentrix on another one, so a Bentrix of an earlier release (line 4) is refused.

## Documentation

Every function, its arguments, the permission it needs and what it answers: **https://bentrix.net/en/docs/sdk/c/**

## Licence

MIT — see [LICENSE](https://github.com/bentrixhq/bentrix-c/blob/main/LICENSE). It covers this source code only: Bentrix's engine library (`libbentrix`) and the Bentrix application are Bentrix's own, under their own terms.
