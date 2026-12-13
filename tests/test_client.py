"""The C client against the stub endpoint the other clients are tested against (sdk/python/tests/stub_server.py).

The C test program (client_test.c) is built here with the compiler the machine has, under the strictest warnings and, when the
compiler has them, the sanitizers; the stub records every violation of the 2026-07-28 wire, and each test asserts that the C
client sent none. CC, CFLAGS_EXTRA and BX_SANITIZE (default on) select the compiler and its options.
"""

import json
import os
import pathlib
import shutil
import subprocess
import sys

import pytest

HERE = pathlib.Path(__file__).resolve().parent
C_DIR = HERE.parent
STUB_DIR = C_DIR.parent / "python" / "tests"
sys.path.insert(0, str(STUB_DIR))

from stub_server import TOKEN, Stub  # noqa: E402

CC = os.environ.get("CC") or shutil.which("gcc") or shutil.which("cc") or shutil.which("clang")
SANITIZE = os.environ.get("BX_SANITIZE", "1") != "0"
SECRET = "the-secret"
STRICT = ["-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-Wshadow", "-Wconversion", "-Wno-sign-conversion"]

pytestmark = pytest.mark.skipif(CC is None, reason="no C compiler")


@pytest.fixture(scope="session")
def client_test(tmp_path_factory):
    out = tmp_path_factory.mktemp("build") / "client_test"
    flags = list(STRICT)
    if SANITIZE:
        flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer", "-g"]
    flags += os.environ.get("CFLAGS_EXTRA", "").split()
    cmd = [CC, *flags, "-D_POSIX_C_SOURCE=200809L", "-I", str(C_DIR), str(C_DIR / "bentrix_client.c"), str(HERE / "client_test.c"), "-o", str(out), "-lm"]
    built = subprocess.run(cmd, capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    return out


def run(binary, *args, timeout=60, env_extra=None):
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=1:abort_on_error=0", UBSAN_OPTIONS="print_stacktrace=1", **(env_extra or {}))
    r = subprocess.run([str(binary), *map(str, args)], capture_output=True, text=True, timeout=timeout, env=env)
    return r


def lines(text):
    """name=value lines of the program's output, the last value winning, plus every value in order."""
    out, every = {}, []
    for ln in text.splitlines():
        if "=" in ln:
            k, v = ln.split("=", 1)
            out[k] = v
            every.append((k, v))
    return out, every


def write_agents(folder, url, pid=None, secret=SECRET):
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "endpoint.json").write_text(json.dumps({"url": url, "pid": os.getpid() if pid is None else pid}))
    if secret is not None:
        (folder / "local.secret").write_text(secret + "\n")


def test_json(client_test):
    r = run(client_test, "json")
    assert r.returncode == 0, r.stderr
    assert "json=ok" in r.stdout


def test_arguments_are_checked(client_test):
    r = run(client_test, "arguments")
    assert r.returncode == 0, r.stderr
    assert "arguments=ok" in r.stdout


def test_every_runtime_path_against_the_stub(client_test, tmp_path):
    stream = "bentrix://home/owner/bench/b1/events"
    with Stub(catalogue="1.0.0", pair_secret=SECRET) as stub:
        stub.streams[stream] = [
            {"items": [{"n": 1}, {"n": 2}], "next": "c1"},
            {"__error__": "busy"},
            {"items": [{"n": 3}], "next": "c2"},
            {"items": [{"n": 4}], "next": "c3", "rewound": True},
        ]
        write_agents(tmp_path, stub.url)
        r = run(client_test, "wire", tmp_path, stream)
        assert r.returncode == 0, r.stdout + r.stderr
        got, every = lines(r.stdout)
        assert stub.violations == [], "the C client sent a request the specification refuses"
        # pairing: one body with the secret and the name, no bearer, then the token on every request
        path, headers, body = stub.pair_requests[0]
        assert path == "/mcp/pair" and body == {"secret": SECRET, "client": {"name": "c-test"}}
        assert "Authorization" not in headers
        assert got["url_has_port"] == "1"
        assert json.loads(got["whoami"]) == {"catalogue_version": "1.0.0"}
        assert json.loads(got["create_sse"]) == {"bench": "b1", "uri": "bentrix://bench/b1"}, "the stray response on the stream was taken for the answer"
        step = json.loads(got["step"])
        assert step["moment_ms"] == 5 and step["extra_from_a_newer_server"] is True
        # a null argument is not sent; a non-ASCII argument is
        sent = [p for (m, p) in stub.calls if m == "tools/call" and p["name"] == "fx_replay_step" and p["arguments"].get("n") == 3]
        assert sent and sent[0]["arguments"] == {"n": 3, "unit": "ünïcode ✓"}
        assert got["refused"] == "BX_REFUSED" and "bench b7 is not in lab3" in got["refused.error"]
        assert got["asks"] == "BX_REFUSED" and "input" in got["asks.error"]
        assert got["unknown"] == "BX_RPC" and "Unknown tool" in got["unknown.error"] and got["unknown.kind"] == "-32602"
        pages = json.loads(got["pages"])
        assert [len(p.get("lines", [])) for p in pages] == [1, 1] and pages[1]["lines"][0]["text"] == "b"
        assert json.loads(got["read_resource"])["lines"][0]["text"] == "a"
        reads = [p["uri"] for (m, p) in stub.calls if m == "resources/read" and "journal" in p["uri"]]
        assert reads[0] == "bentrix://home/owner/bench/b1/journal" or reads[0].startswith("bentrix://home/owner/bench/b1/journal")
        assert got["template_missing"] == "BX_ARGUMENT"
        assert got["job_handle"] == "j1" and json.loads(got["job_result"])["moment_ms"] == 9
        assert got["job_now_handle"] == "[]" and json.loads(got["job_now_result"])["moment_ms"] == 5
        items = [json.loads(v)["n"] for (k, v) in every if k == "watch_item"]
        assert items == [1, 2, 3, 4], "the stream's items, in order, across a passing busy"
        assert got["watch_end"] == "BX_DONE" and got["watch_items"] == "4" and got["watch_cursor"] == "c3"
        assert got["watch_after_end"] == "BX_DONE"
        assert stub.stream_after[stream] == [None, "c1", "c1", "c2"]


def test_a_busy_answer_is_retried_after_the_wait_it_names(client_test):
    with Stub(catalogue="1.0.0") as stub:
        stub.busy = 2
        r = run(client_test, "direct", stub.url, TOKEN, "busy")
        got, _ = lines(r.stdout)
        assert r.returncode == 0, r.stdout + r.stderr
        assert got["busy"] == "BX_OK"
        assert [m for (m, _) in stub.calls[:3]] == ["busy", "busy", "tools/call"]


def test_a_busy_answer_that_never_clears_is_given_up_with_its_code(client_test):
    with Stub(catalogue="1.0.0") as stub:
        stub.busy = 50
        r = run(client_test, "direct", stub.url, TOKEN, "busy_exhausted")
        got, _ = lines(r.stdout)
        assert got["busy_exhausted"] == "BX_RPC" and got["busy_exhausted.kind"] == "-40001"
        assert len([c for c in stub.calls if c[0] == "busy"]) == 11, "one attempt and ten retries"


def test_a_server_that_does_not_answer_in_time_is_a_timeout(client_test):
    with Stub(catalogue="1.0.0") as stub:
        stub.wait_for_delay = 1.5
        r = run(client_test, "direct", stub.url, TOKEN, "timeout")
        got, _ = lines(r.stdout)
        assert got["timeout"] == "BX_TIMEOUT"


def test_nothing_listening_is_an_io_failure(client_test):
    with Stub() as stub:
        url = stub.url
    r = run(client_test, "direct", url, TOKEN, "unreachable")
    got, _ = lines(r.stdout)
    assert got["unreachable"] == "BX_IO"


def test_no_endpoint_file_says_not_running(client_test, tmp_path):
    got, _ = lines(run(client_test, "connect", tmp_path).stdout)
    assert got["connect"] == "BX_NOT_RUNNING" and str(tmp_path).replace("\\", "/") in got["connect.error"].replace("\\", "/")


def test_a_stale_endpoint_file_is_refused_before_anyone_is_asked(client_test, tmp_path):
    p = subprocess.Popen([sys.executable, "-c", "pass"])
    p.wait()
    with Stub(catalogue="1.0.0") as stub:
        write_agents(tmp_path, stub.url, pid=p.pid)
        got, _ = lines(run(client_test, "connect", tmp_path).stdout)
        assert got["connect"] == "BX_NOT_RUNNING" and "stale" in got["connect.error"]
        assert stub.pair_requests == []


@pytest.mark.parametrize("content", ["not json", "[]", '{"url": "http://example.com/mcp", "pid": 1}', '{"pid": 1}'])
def test_an_endpoint_file_that_is_not_one_is_refused(client_test, tmp_path, content):
    (tmp_path / "endpoint.json").write_text(content)
    got, _ = lines(run(client_test, "connect", tmp_path).stdout)
    assert got["connect"] == "BX_NOT_RUNNING"


def test_a_wrong_secret_is_a_pairing_refusal_and_the_secret_is_not_in_the_words(client_test, tmp_path):
    with Stub(catalogue="1.0.0", pair_secret="another") as stub:
        write_agents(tmp_path, stub.url)
        r = run(client_test, "connect", tmp_path)
        got, _ = lines(r.stdout)
        assert got["connect"] == "BX_PAIRING_REFUSED" and SECRET not in r.stdout


def test_no_secret_file_is_a_pairing_refusal(client_test, tmp_path):
    with Stub(catalogue="1.0.0") as stub:
        write_agents(tmp_path, stub.url, secret=None)
        got, _ = lines(run(client_test, "connect", tmp_path).stdout)
        assert got["connect"] == "BX_PAIRING_REFUSED"
        assert stub.pair_requests == []


def test_a_pairing_answer_without_a_token_is_refused(client_test, tmp_path):
    with Stub(catalogue="1.0.0", pair_answer={"nothing": 1}) as stub:
        write_agents(tmp_path, stub.url)
        got, _ = lines(run(client_test, "connect", tmp_path).stdout)
        assert got["connect"] == "BX_PAIRING_REFUSED"


def test_a_catalogue_of_another_major_is_incompatible(client_test, tmp_path):
    with Stub(catalogue="2.0.0") as stub:
        write_agents(tmp_path, stub.url)
        got, _ = lines(run(client_test, "connect", tmp_path, "1.4.0").stdout)
        assert got["connect"] == "BX_INCOMPATIBLE" and "2.0.0" in got["connect.error"]


def test_the_same_major_with_another_minor_is_compatible(client_test, tmp_path):
    with Stub(catalogue="1.9.0") as stub:
        write_agents(tmp_path, stub.url)
        got, _ = lines(run(client_test, "connect", tmp_path, "1.4.0").stdout)
        assert got["connect"] == "BX_OK"


def test_the_agents_folder_pointer_is_followed_while_its_process_lives(client_test, tmp_path, monkeypatch):
    # The well-known folder holds only a pointer {folder, pid}; the account's own folder holds the endpoint and the secret.
    well_known = tmp_path / "home" / ".local" / "share" / "bentrix" / "agents"
    own = tmp_path / "account"
    with Stub(catalogue="1.0.0", pair_secret=SECRET) as stub:
        write_agents(own, stub.url)
        well_known.mkdir(parents=True)
        (well_known / "agents-folder.json").write_text(json.dumps({"folder": str(own), "pid": os.getpid()}))
        env = dict(os.environ, HOME=str(tmp_path / "home"), LOCALAPPDATA="")
        # no agents_folder given: the client finds the application by the pointer
        r = subprocess.run([str(client_test), "connect", ""], capture_output=True, text=True, env=env)
        got, _ = lines(r.stdout)
        assert r.returncode == 0, r.stdout + r.stderr
        assert got["connect"] == "BX_OK", got


@pytest.mark.parametrize(
    "case, sent",
    [
        ("unicode_name", "=?base64?aMOpbGxv?="),
        ("padded_name", "=?base64?IHBhZGRlZCA=?="),
        ("sentinel_lookalike", None),  # encoded too: anything but the literal
        ("busy", "agent_whoami"),  # plain ASCII goes as it is
    ],
)
def test_the_name_header_is_plain_or_the_sentinel_python_writes(client_test, case, sent):
    """A raw one-shot server records the request bytes: the stub decodes nothing, so the header's exact text is read here."""
    import socket
    import threading

    srv = socket.socket()
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    seen = []

    def serve():
        conn, _ = srv.accept()
        data = b""
        while b"\r\n\r\n" not in data:
            data += conn.recv(4096)
        head, _, body = data.partition(b"\r\n\r\n")
        want = int([ln.split(b":")[1] for ln in head.split(b"\r\n") if ln.lower().startswith(b"content-length")][0])
        while len(body) < want:
            body += conn.recv(4096)
        seen.append(head.decode("latin-1"))
        payload = json.dumps({"jsonrpc": "2.0", "id": 1, "result": {"structuredContent": {}}}).encode()
        conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %d\r\n\r\n" % len(payload) + payload)
        conn.close()

    t = threading.Thread(target=serve, daemon=True)
    t.start()
    r = run(client_test, "direct", f"http://127.0.0.1:{srv.getsockname()[1]}/mcp", TOKEN, case)
    t.join(5)
    srv.close()
    assert r.returncode == 0, r.stdout + r.stderr
    name = [ln for ln in seen[0].split("\r\n") if ln.startswith("Mcp-Name:")][0].split(": ", 1)[1]
    if sent is None:
        assert name.startswith("=?base64?") and name != "=?base64?literal?="
    else:
        assert name == sent
    # the other mirrored headers, as the specification names them
    assert "Mcp-Method: tools/call" in seen[0] and f"Authorization: Bearer {TOKEN}" in seen[0]
    assert "MCP-Protocol-Version: 2026-07-28" in seen[0]


# ---- the engine library and the client in one program ---------------------------------------------------------------

LIBDIR = os.environ.get("BX_LIBBENTRIX_DIR")  # the folder holding libbentrix.so (cargo build -p bentrix-ffi)
FFI_INCLUDE = C_DIR.parent.parent / "crates" / "bentrix-ffi" / "include"
needs_engine = pytest.mark.skipif(not LIBDIR, reason="BX_LIBBENTRIX_DIR names no libbentrix (cargo build -p bentrix-ffi)")


def _global_symbols(args):
    out = subprocess.run(["nm", *args], capture_output=True, text=True, check=True).stdout
    names = set()
    for ln in out.splitlines():
        parts = ln.split()
        if len(parts) == 3 and parts[1] in "TDBRWVC" and not parts[2].startswith("_"):
            names.add(parts[2].split("@")[0])
    return names


@needs_engine
def test_the_client_defines_no_symbol_the_engine_library_defines(tmp_path):
    """The client, the generated tool layer and the Bench layer together: every global they define is bx_-prefixed and none is a
    name libbentrix exports."""
    mine = set()
    for src in ("bentrix_client.c", "bentrix_tools.c", "bentrix_bench.c"):
        obj = tmp_path / (src + ".o")
        built = subprocess.run([CC, "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-c", "-I", str(C_DIR), str(C_DIR / src), "-o", str(obj)], capture_output=True, text=True)
        assert built.returncode == 0, built.stderr
        mine |= _global_symbols(["--defined-only", str(obj)])
    engine = _global_symbols(["-D", "--defined-only", str(pathlib.Path(LIBDIR) / "libbentrix.so")])
    assert len(mine) > 500, "the three objects define the whole API (535 when this was written)"
    assert all(n.startswith("bx_") for n in mine), f"a global the C SDK defines is not bx_-prefixed: {sorted(n for n in mine if not n.startswith('bx_'))}"
    assert mine & engine == set(), f"one name in both libraries: {sorted(mine & engine)}"
    # the three that stand for the same idea in each library are different names on purpose
    assert {"bx_client_last_error", "bx_client_last_error_kind", "bx_string_free"} <= mine
    assert {"bx_last_error", "bx_last_error_kind", "bx_free"} <= engine
    assert not ({"bx_last_error", "bx_free", "bx_last_error_kind"} & mine)


@needs_engine
def test_both_libraries_linked_in_one_program_each_frees_its_own_strings(tmp_path):
    exe = tmp_path / "both_test"
    flags = list(STRICT) + (["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer", "-g"] if SANITIZE else [])
    cmd = [CC, *flags, "-D_POSIX_C_SOURCE=200809L", "-I", str(C_DIR), "-I", str(FFI_INCLUDE), str(C_DIR / "bentrix_client.c"), str(C_DIR / "bentrix_tools.c"), str(C_DIR / "bentrix_bench.c"), str(HERE / "both_test.c"), "-o", str(exe), f"-L{LIBDIR}", "-lbentrix", f"-Wl,-rpath,{LIBDIR}", "-lm"]
    built = subprocess.run(cmd, capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    tape = tmp_path / "tape"
    tape.mkdir()
    with Stub(catalogue="1.0.0", pair_secret=SECRET) as stub:
        agents = tmp_path / "agents"
        write_agents(agents, stub.url)
        # a suite's tape opens the engine of a debug build with no account (bentrix-shell embed.rs `Paid::NotAsked`)
        r = run(exe, tape, agents, timeout=300, env_extra={"BENTRIX_ENGINE_UNPAID": "1"})
        assert r.returncode == 0, r.stdout + r.stderr
        assert "both=ok" in r.stdout
        assert stub.violations == []


# ---- the header, read by every compiler a user may have --------------------------------------------------------------


def test_the_header_compiles_as_cpp_and_as_c_alone(tmp_path):
    cxx = os.environ.get("CXX") or shutil.which("g++") or shutil.which("c++") or shutil.which("clang++")
    if cxx is None:
        pytest.skip("no C++ compiler")
    src = tmp_path / "h.cpp"
    src.write_text('#include "bentrix_client.h"\nint main() { BxClient *c = nullptr; BxClientOptions o = BX_CLIENT_OPTIONS_INIT; (void)c; (void)o; return bx_status_str(BX_DONE)[0] == 0; }\n')
    r = subprocess.run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-fsyntax-only", "-I", str(C_DIR), str(src)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    # a translation unit that includes nothing but the header: it names every type it uses
    only = tmp_path / "h.c"
    only.write_text('#include "bentrix_client.h"\nint main(void) { return 0; }\n')
    r = subprocess.run([CC, "-std=c99", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-fsyntax-only", "-I", str(C_DIR), str(only)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr


@pytest.mark.skipif(shutil.which("clang") is None, reason="no clang")
def test_clang_agrees():
    out = HERE.parent / "_clang_client_test"
    cmd = ["clang", *STRICT, "-D_POSIX_C_SOURCE=200809L", "-fsanitize=address,undefined", "-I", str(C_DIR), str(C_DIR / "bentrix_client.c"), str(HERE / "client_test.c"), "-o", str(out), "-lm"]
    try:
        assert subprocess.run(cmd, capture_output=True, text=True).returncode == 0
        assert run(out, "json").returncode == 0
    finally:
        if out.exists():
            out.unlink()


# ---- the generated tool layer ----------------------------------------------------------------------------------------

TOOLS_VERSION = __import__("re").search(r'#define BX_CATALOGUE_VERSION "([^"]+)"', (C_DIR / "bentrix_tools.h").read_text()).group(1)


@pytest.fixture(scope="session")
def tools_test(tmp_path_factory):
    out = tmp_path_factory.mktemp("tools") / "tools_test"
    flags = list(STRICT) + (["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer", "-g"] if SANITIZE else [])
    cmd = [CC, *flags, "-D_POSIX_C_SOURCE=200809L", "-I", str(C_DIR), str(C_DIR / "bentrix_client.c"), str(C_DIR / "bentrix_tools.c"), str(HERE / "tools_test.c"), "-o", str(out), "-lm"]
    built = subprocess.run(cmd, capture_output=True, text=True)
    assert built.returncode == 0, built.stderr[-3000:]
    return out


def calls_of(stub):
    return [(m, p) for (m, p) in stub.calls if not (m == "tools/call" and p["name"] == "agent_whoami" and p.get("arguments") == {})][0:0] + list(stub.calls)


def test_the_generated_functions_put_exactly_their_arguments_on_the_wire(tools_test, tmp_path):
    with Stub(catalogue=TOOLS_VERSION, pair_secret=SECRET) as stub:
        home = tmp_path / "home"
        agents = home / ".local" / "share" / "bentrix" / "agents"
        write_agents(agents, stub.url)
        env = dict(os.environ, HOME=str(home), LOCALAPPDATA="")
        r = subprocess.run([str(tools_test)], capture_output=True, text=True, env=env, timeout=60)
        assert r.returncode == 0, r.stdout + r.stderr
        got, _ = lines(r.stdout)
        assert stub.violations == []
        sent = [(m, p) for (m, p) in stub.calls if m != "tools/call" or p["name"] != "agent_whoami" or True][1:]  # the first is connect's own whoami
        by = {}
        for m, p in sent:
            by.setdefault(p.get("name") or p.get("uri"), []).append((m, p))
        market = [p["arguments"] for (_, p) in by["order_market"]]
        assert market[0] == {"bench": "bentrix://home/owner/bench/b1", "symbol": "EURUSD", "side": "buy", "volume": 0.1}
        assert market[1] == {"bench": "b", "symbol": "EURUSD", "side": "sell", "volume": 0.5, "sl": 1.095, "tag": "scalp"}
        assert market[2] == {"bench": "b", "symbol": "EURUSD", "side": "sell", "volume": 0.5, "sl": 0, "tag": "scalp", "group": 7}, "zero is a value"
        assert market[3] == {"bench": "b", "symbol": "EURUSD", "side": "buy", "volume": 1.0}, "a struct from an older header: what its size does not cover is absent"
        assert len(market) == 4, "a refused call sends nothing"
        assert got["market_bare"] == "BX_ARGUMENT" and "BX_ORDER_MARKET_OPTIONS_INIT" in got["market_bare.error"]
        assert got["market_null_symbol"] == "BX_ARGUMENT" and "symbol is required" in got["market_null_symbol.error"]
        assert by["keys_set"][0][1]["arguments"] == {"action": "add", "keys": ["alpha", 'beta\n"q"']}
        infers = [p["arguments"] for (_, p) in by["model_infer"]]
        assert infers == [{"name": "m1", "input": [1.5, -2.0, 0.25]}, {"name": "m1", "input": []}]
        assert got["infer_dangling"] == "BX_ARGUMENT"
        assert [p["arguments"] for (_, p) in by["bench_matrix"]] == [{"bench": "b", "dry_run": True, "family": "robustness"}, {"bench": "b", "dry_run": False, "family": "robustness"}]
        assert got["whoami"] == "BX_OK"
        reads = [p["uri"] for (m, p) in sent if m == "resources/read"]
        assert reads == ["bentrix://home/owner/bench/b1/bars/EURUSD/H1"] * 2
        assert got["resource"] == "BX_RPC" and got["pages"] == "BX_RPC"
        waits = [p["arguments"] for (_, p) in by["wait_for"]]
        assert waits[0] == {"uri": "bentrix://agents/a1/log", "timeout_ms": 200, "after": "c5"}
        assert got["wait"] == "BX_OK"
        assert by["feedback_report"][0][1]["arguments"] == {"queue": "bug", "text": "it broke"} and got["task"] == "BX_RPC"
        assert by["job_cancel"][0][1]["arguments"] == {"job": "j9"} and got["tool_job_cancel"] == "BX_RPC"


def test_every_header_compiles_as_cpp_with_its_initialisers(tmp_path):
    """A C++ program includes the six headers and declares an options struct with its `_INIT` macro: the header is C++ as well as C."""
    cxx = os.environ.get("CXX") or shutil.which("g++") or shutil.which("c++") or shutil.which("clang++")
    if cxx is None:
        pytest.skip("no C++ compiler")
    src = tmp_path / "all.cpp"
    includes = "".join(f'#include "{h}.h"\n' for h in ("bentrix_client", "bentrix_tools", "bentrix_bench", "bentrix_scenario", "bentrix_forecast", "bentrix_output"))
    body = (
        "int main() {\n"
        "    BxOrderMarketOptions order = BX_ORDER_MARKET_OPTIONS_INIT;\n    BxBenchBuyOptions buy = BX_BENCH_BUY_OPTIONS_INIT;\n"
        "    BxCopyTimeSettings time = BX_COPY_TIME_SETTINGS_INIT;\n    BxCopyLimits limits = BX_COPY_LIMITS_INIT;\n    BxCopyStartOptions start = BX_COPY_START_OPTIONS_INIT;\n"
        "    BxMeaning meaning = BX_MEANING_INIT;\n"
        "    (void)order; (void)buy; (void)time; (void)limits; (void)start; (void)meaning;\n    return 0;\n}\n"
    )
    src.write_text(includes + body)
    r = subprocess.run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-fsyntax-only", "-I", str(C_DIR), str(src)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr[-2500:]


def test_every_source_compiles_strict_with_no_define_of_its_own(tmp_path):
    """A program that adds the sources to its build writes no -D of its own: under a strict -std=c11 the POSIX calls the client makes
    (nanosleep, clock_gettime, kill) are declared only when the file asks for them, so each file does.

    Mutation (2026-12-05): bentrix_client.c's `#define _POSIX_C_SOURCE` removed - red, the three calls are implicit declarations."""
    for name in ("bentrix_client", "bentrix_tools", "bentrix_bench", "bentrix_scenario", "bentrix_forecast", "bentrix_output"):
        r = subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-fsyntax-only", "-I", str(C_DIR), str(C_DIR / f"{name}.c")], capture_output=True, text=True)
        assert r.returncode == 0, f"{name}.c: {r.stderr[-1500:]}"


def test_the_tool_layer_compiles_as_cpp(tmp_path):
    cxx = os.environ.get("CXX") or shutil.which("g++") or shutil.which("c++") or shutil.which("clang++")
    if cxx is None:
        pytest.skip("no C++ compiler")
    src = tmp_path / "t.cpp"
    src.write_text('#include "bentrix_tools.h"\nint main() { BxOrderMarketOptions o = BX_ORDER_MARKET_OPTIONS_INIT; (void)o; return 0; }\n')
    r = subprocess.run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-fsyntax-only", "-I", str(C_DIR), str(src)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr[-2000:]


# ---- the Bench layer ---------------------------------------------------------------------------------------------------

B1, B2, B3 = "bentrix://home/owner/bench/b1", "bentrix://home/owner/bench/b2", "bentrix://home/owner/bench/b3"


class BenchStub(Stub):
    """A fake workbench: the tools and resources the Bench layer reads, in the engine's own shapes."""

    def __init__(self, **kw):
        super().__init__(**kw)
        self.mounted = False
        self.live = False
        self.cursor = 1700000000000
        self.stepped = 0
        self.names = []

    def _tool(self, name, args):
        if name == "get_state":
            return {"laboratories": [{"benches": [{"uri": B1, "name": "alpha"}, {"uri": B2, "name": "beta"}]}], "accounts": [{"benches": [{"uri": B3, "name": "real1"}]}], "selected": B2}
        if name == "select_bench":
            self.mounted = True
            return {}
        if name == "resource_read":
            return self._resource(args["uri"])
        if name == "order_market":
            if args["volume"] >= 100:
                return {"outcome": "refused", "reason": "not enough free margin", "kind": "no_money", "remedy": "lower the volume", "docs": "https://bentrix.net/docs/x"}
            return {"outcome": "filled", "ticket": 11, "order": 10, "partial": True}
        if name == "order_pending":
            return {"outcome": "placed", "order": 21}
        if name == "order_close":
            return {"outcome": "closed", "last_answer": {"ticket": args["ticket"], "kind": None}}
        if name == "group_open":
            return {"group": 4}
        if name == "bars_get":
            return {"bars": [[1700000000000, 1.1, 1.2, 1.0, 1.15, 100], [1700000060000, 1.15, 1.25, 1.1, 1.2, 90], [1700000120000, 1.2, 1.3, 1.1, 1.25, 10]], "last_forming": True}
        if name == "bars_window":
            return {"markets": {"EURUSD": {"M1": {"rows": [[1700000060000, 1.15, 1.25, 1.1, 1.2, 90]]}}}}
        if name == "replay_step":
            if args.get("unit") == "tick":
                self.live = True
                return {"cursor_ms": self.cursor}
            if self.stepped == 0:
                self.stepped = 1
                self.cursor = 1700000060000
            return {"cursor_ms": self.cursor}
        if name == "replay_seek":
            return {"cursor_ms": args["to_ms"]}
        if name == "bench_clone":
            return {"uri": "bentrix://home/owner/bench/b9", "name": args.get("name") or "clone"}
        if name == "bench_manifest":
            return {"digest": "x"}
        return None

    def _resource(self, uri):
        if uri == B1:
            return {"engine": "ready" if self.mounted else "none", "markets": ["EURUSD"], "cursor_ms": self.cursor}
        if uri == B2:
            return {"engine": "ready", "markets": [{"symbol": "EURUSD"}, {"symbol": "GBPUSD"}]}
        base, _, query = uri.partition("?")
        tail = base[len(B1) + 1 :] if base.startswith(B1 + "/") else None
        if tail == "book":
            return {
                "positions": [
                    {"ticket": 11, "symbol": "EURUSD", "side": "buy", "volume": 0.1, "price_open": 1.1, "price_current": 1.101, "sl": 1.095, "tp": 0, "profit": 12.5, "commission": -0.7, "swap": 0, "opened_ms": 1700000000000, "identifier": 11, "magic": 0, "tag": "t1", "group": 3, "trail": None},
                    {"ticket": 12, "symbol": "EURUSD", "side": "sideways", "volume": 0.2, "price_open": 1.1, "price_current": 1.1, "sl": 0, "tp": 0, "profit": 0, "commission": 0, "swap": 0, "opened_ms": 1700000000001, "identifier": 12, "magic": 0},
                ],
                "orders": [{"ticket": 20, "symbol": "EURUSD", "kind": "buy_limit", "volume": 0.1, "price": 1.09, "sl": 0, "tp": 0, "magic": 0}],
                "account": {},
            }
        if tail == "account":
            return {"bench": B1, "source": "laboratory", "currency": "USD", "balance": 10000.0, "equity": 10012.5, "margin": 100.0, "free_margin": 9912.5, "leverage": 500}
        if tail == "deals":
            if "after=c1" in query:
                return {"items": [{"ticket": 3, "entry": "in_out", "side": "sell", "symbol": "EURUSD", "volume": 0.1, "price": 1.1, "time_ms": 3, "profit": 0, "commission": 0, "swap": 0, "magic": 0, "order": 1, "position": 1}]}
            return {
                "items": [
                    {"ticket": 1, "entry": "in", "side": "buy", "symbol": "EURUSD", "volume": 0.1, "price": 1.1, "time_ms": 1, "profit": 0, "commission": -0.7, "swap": 0, "magic": 0, "order": 1, "position": 1, "reason": "order"},
                    {"ticket": 2, "entry": "out", "side": "sell", "symbol": "EURUSD", "volume": 0.1, "price": 1.2, "time_ms": 2, "profit": 10, "commission": 0, "swap": 0, "magic": 0, "order": 2, "position": 1},
                ],
                "next": "c1",
            }
        if tail == "events":
            return {"items": [{"seq": 1, "type": "order_filled", "time_ms": 5}]}
        if tail == "orders":
            return {"items": [{"ticket": 1}, {"ticket": 2}]}
        if tail == "quotes":
            return {"items": [{"symbol": "EURUSD", "bid": 1.1, "ask": 1.1002, "digits": 5, "at_ms": 1700000000000 if self.live else None}]}
        if tail == "exposure":
            return {"bench": B1, "total": {"long_notional": 1.0}, "by_symbol": []}
        raise KeyError(uri)

    def _dispatch(self, msg):
        if msg["method"] == "tools/call":
            params = msg["params"]
            try:
                body = self._tool(params["name"], params.get("arguments", {}))
            except KeyError as gone:
                self.calls.append(("tools/call", {k: v for k, v in params.items() if k != "_meta"}))
                return 200, {"jsonrpc": "2.0", "id": msg["id"], "result": {"resultType": "complete", "isError": True, "content": [{"type": "text", "text": f"unknown resource {gone}"}]}}, False
            if body is not None:
                self.calls.append(("tools/call", {k: v for k, v in params.items() if k != "_meta"}))
                return 200, {"jsonrpc": "2.0", "id": msg["id"], "result": {"resultType": "complete", "content": [{"type": "text", "text": json.dumps(body)}], "structuredContent": body}}, False
        return super()._dispatch(msg)


@pytest.fixture(scope="session")
def bench_test(tmp_path_factory):
    out = tmp_path_factory.mktemp("bench") / "bench_test"
    flags = list(STRICT) + (["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer", "-g"] if SANITIZE else [])
    cmd = [CC, *flags, "-D_POSIX_C_SOURCE=200809L", "-I", str(C_DIR), str(C_DIR / "bentrix_client.c"), str(C_DIR / "bentrix_bench.c"), str(HERE / "bench_test.c"), "-o", str(out), "-lm"]
    built = subprocess.run(cmd, capture_output=True, text=True)
    assert built.returncode == 0, built.stderr[-3000:]
    return out


def test_the_bench_layer_answers_in_records_and_sends_the_table_s_arguments(bench_test, tmp_path):
    with BenchStub(pair_secret=SECRET) as stub:
        home = tmp_path / "home"
        write_agents(home / ".local" / "share" / "bentrix" / "agents", stub.url)
        env = dict(os.environ, HOME=str(home), LOCALAPPDATA="", ASAN_OPTIONS="detect_leaks=1")
        r = subprocess.run([str(bench_test)], capture_output=True, text=True, env=env, timeout=120)
        assert r.returncode == 0, r.stdout + r.stderr
        got, every = lines(r.stdout)
        assert stub.violations == []
        # opening
        assert got["open_selected"] == f"{B2} beta" and got["open_named"] == f"{B3} real1" and got["open_address"] == "alpha"
        assert got["open_missing"] == "BX_ARGUMENT" and "no workbench is named 'nope'" in got["open_missing.error"] and "'alpha'" in got["open_missing.error"] and "'real1'" in got["open_missing.error"]
        assert got["open_bare"] == "BX_ARGUMENT" and "BX_BENCH_OPTIONS_INIT" in got["open_bare.error"]
        assert got["markets"] == "1 EURUSD"
        # orders
        assert got["buy_ok"] == "1 outcome=filled word=filled ticket=11 order=10 partial=1 reason=(none)"
        assert got["sell_ok"] == "0 outcome=refused reason=not enough free margin kind=no_money remedy=lower the volume docs=https://bentrix.net/docs/x"
        assert got["group"] == "4"
        assert got["close"] == "closed ticket=77", "a real account's answer holds the order's facts under last_answer"
        calls = [p for (m, p) in stub.calls if m == "tools/call" and p["name"] not in ("resource_read", "get_state", "agent_whoami")]
        by = {}
        for p in calls:
            by.setdefault(p["name"], []).append(p["arguments"])
        assert by["order_market"][0] == {"bench": B1, "side": "buy", "volume": 0.1, "symbol": "EURUSD", "sl": 1.095, "tag": "t1"}
        assert by["order_market"][1] == {"bench": B1, "side": "sell", "volume": 100.0, "symbol": "EURUSD"}
        assert by["order_pending"][0] == {"bench": B1, "kind": "buy_limit", "price": 1.09, "volume": 0.2, "symbol": "EURUSD", "expires_ms": 1700000000000}
        assert by["order_close"][0] == {"bench": B1, "ticket": 77}
        assert by["group_open"][0] == {"bench": B1, "label": "basket"}
        assert stub.calls.count(("tools/call", {"name": "select_bench", "arguments": {"bench": B1}})) == 1, "an unmounted workbench is selected once"
        # the book's records
        assert got["positions"] == "2"
        assert got["p0"] == "11 EURUSD buy 0.1 1.10000 sl=1.09500 profit=12.50 tag=t1 group=3 trail_nan=1 opened=1700000000000"
        assert got["p1"] == " tag_null=1 group_none=1", "a side this version does not know is the _UNKNOWN word (its _str is empty); an absent string NULL, an absent whole number INT64_MIN"
        assert got["orders"] == "1 kind0=buy_limit"
        assert got["account"] == "USD 10000.00 10012.50 lev=500 level_nan=1"
        assert got["deals"] == "3 entry0=in reason0=order entry2=in_out reason_unknown=1", "two pages followed, an absent word unknown"
        assert got["events"] == "1 type0=order_filled" and got["order_history"] == "2"
        assert got["quote"] == "EURUSD 1.10000 1.10020 -9223372036854775808", "before the first tick the quote has no moment (at_ms is absent: INT64_MIN)"
        assert got["quote_other_none"] == "1"
        assert got["bars"] == "2 last_close=1.20000 first_time=1700000000000", "the candle still forming is not among the closed ones"
        assert got["exposure_has_total"] == "1"
        bars = by["bars_get"]
        assert bars[0] == {"bench": B1, "timeframe": "M1", "limit": 100, "symbol": "EURUSD"}
        assert bars[1] == {"bench": B1, "timeframe": "H4", "limit": 5, "symbol": "EURUSD"}
        window = by["bars_window"][0]
        assert window == {"bench": B1, "include_forming": True, "frames": ["M5", "H1"], "limit": 100, "symbol": "EURUSD"}
        # the clock
        assert got["step_moved"] == "1 time=1700000060000 close=1.20000"
        assert got["step_again_moved"] == "0"
        assert got["advance"] == "1700000060000"
        seeks = by["replay_seek"]
        assert seeks[0] == {"bench": B1, "to_ms": 1700000060000, "stop_at_end": True}
        assert seeks[1] == {"bench": B1, "to_ms": 1700000000000, "undo_deals": False} and seeks[2] == {"bench": B1, "to_ms": 1700000000000, "undo_deals": True}
        ticks = [a for a in by["replay_step"] if a.get("unit") == "tick"]
        assert len(ticks) == 1, "a workbench that lived through no tick steps one first, once"
        # state
        assert got["kept"] == "bentrix://home/owner/bench/b9 after-the-fact"
        clones = by["bench_clone"]
        assert clones[0] == {"bench": B1, "state": True, "name": "after-the-fact"} and clones[1] == {"bench": B1, "state": True}
        assert by["bench_manifest"][0] == {"bench": B1}
        # raising refusals, a market to name, the options and out-parameters
        assert got["raised"] == "BX_REFUSED" and "not enough free margin" in got["raised.error"] and got["raised.kind"] == "no_money" and got["raised.answer_ok"] == "0"
        assert got["ambiguous"] == "BX_ARGUMENT" and "name the symbol" in got["ambiguous.error"] and "EURUSD, GBPUSD" in got["ambiguous.error"]
        assert got["bare_options"] == "BX_ARGUMENT" and got["null_out"] == "BX_ARGUMENT"
        assert {"bench": B2, "side": "buy", "volume": 0.1, "symbol": "GBPUSD"} in by["order_market"]


# ---- the records are the engine's -------------------------------------------------------------------------------------


def test_the_c_records_are_the_python_records_field_for_field():
    """Python's `bentrix.core` records are held to the engine's own answers (sdk/python/tests/test_bench.py's census: a field
    declared and not answered, or answered and not declared, is red); the C structs are the same fields, in the same order."""
    import re

    sys.path.insert(0, str(C_DIR.parent / "python"))
    try:
        core = pytest.importorskip("bentrix.core")
    finally:
        sys.path.pop(0)
    header = (C_DIR / "bentrix_bench.h").read_text()
    for name in ("Position", "Order", "Account", "Deal", "Event", "Quote", "Tick", "Candle"):
        body = re.search(r"typedef struct Bx%s \{\n(.*?)\n\} Bx%s;" % (name, name), header, re.S).group(1)
        fields = [m.group(1) for m in re.finditer(r"^    [A-Za-z_0-9 ]+?[ *]([a-z_0-9]+);$", body, re.M)]
        python = core._fields(getattr(core, name))
        assert fields == python, f"{name}: C has {fields}, Python has {python}"


# ---- the scenario builders ---------------------------------------------------------------------------------------------


@pytest.fixture(scope="session")
def scenario_test(tmp_path_factory):
    out = tmp_path_factory.mktemp("scenario") / "scenario_test"
    flags = list(STRICT) + (["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer", "-g"] if SANITIZE else [])
    sources = [str(C_DIR / "bentrix_client.c"), str(C_DIR / "bentrix_tools.c"), str(C_DIR / "bentrix_scenario.c"), str(HERE / "scenario_test.c")]
    built = subprocess.run([CC, *flags, "-D_POSIX_C_SOURCE=200809L", "-I", str(C_DIR), *sources, "-o", str(out), "-lm"], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr[-4000:]
    return out


def test_the_scenario_builders_write_the_models_text(scenario_test):
    """Every kind, every setting, both forms of at, a market name that needs escaping, numbers of every layout, two clocks and
    Appendix K2's six fixtures: the text each builder writes is the Rust model's own `to_text()` byte for byte, and what is
    handed to a function is copied (the sources are freed before the text is read)."""
    r = run(scenario_test)
    assert r.returncode == 0 and "every check passed" in r.stdout, r.stdout[-3000:] + r.stderr[-2000:]


def test_the_scenario_door_methods_ask_the_tools_with_the_text(scenario_test, tmp_path):
    fixture = run(scenario_test, "text", "fixture").stdout
    k4 = run(scenario_test, "text", "k4").stdout
    space = run(scenario_test, "text", "space").stdout
    assert fixture.startswith("bentrix-recipe:{") and k4.startswith("bentrix-scenario-set:{")
    with Stub(catalogue=TOOLS_VERSION, pair_secret=SECRET) as stub:
        home = tmp_path / "home"
        write_agents(home / ".local" / "share" / "bentrix" / "agents", stub.url)
        env = dict(os.environ, HOME=str(home), LOCALAPPDATA="")
        r = subprocess.run([str(scenario_test), "door"], capture_output=True, text=True, env=env, timeout=60)
        assert r.returncode == 0, r.stdout + r.stderr
        got, _ = lines(r.stdout)
        assert stub.violations == []
        asked = [(p["name"], p["arguments"]) for (m, p) in stub.calls if m == "tools/call" and p["name"].startswith("scenario_") and p["name"] != "scenario_random"]
        assert asked == [
            ("scenario_validate", {"text": fixture}),
            ("scenario_create", {"laboratory": "bentrix://lab/generated", "text": fixture, "workbench": "bentrix://lab/generated/bench/one"}),
            ("scenario_create", {"laboratory": "bentrix://lab/generated", "text": fixture}),
            ("scenario_create", {"laboratory": "bentrix://lab/generated", "set": k4}),
            ("scenario_inspect", {"set": k4}),
        ]
        spaces = [(p["name"], p["arguments"]) for (m, p) in stub.calls if m == "tools/call" and p["name"] in ("space_validate",)]
        assert spaces == [("space_validate", {"text": space})]
        random = [p["arguments"] for (m, p) in stub.calls if m == "tools/call" and p["name"] == "scenario_random"]
        assert random == [{"seed": 7, "space": space, "index": 2, "count": 3}]


def test_a_number_is_written_as_the_shortest_digits_python_agrees_on(scenario_test):
    """The shortest digits that read back as the same double, over 160,000 doubles: random bit patterns, the powers of two (where
    the interval below a double is half the one above - the case a printf-based search can get wrong), the denormals, whole
    numbers and short decimals. Python's repr is the shortest round-tripping digits too; the two texts must be the same number."""
    import random
    import struct
    from decimal import Decimal

    rng = random.Random(20261205)
    doubles = []
    while len(doubles) < 60000:
        x = struct.unpack("<d", struct.pack("<Q", rng.getrandbits(64)))[0]
        if x == x and x not in (float("inf"), float("-inf")):
            doubles.append(x)
    doubles += [2.0**k for k in range(-1074, 1024)] + [-(2.0**k) for k in range(-1074, 1024, 7)]
    doubles += [float(rng.randint(-10**15, 10**15)) for _ in range(20000)]
    doubles += [rng.randint(-10**9, 10**9) / 10 ** rng.randint(0, 9) for _ in range(40000)]
    doubles += [rng.uniform(-1e6, 1e6) for _ in range(40000)]
    doubles += [5e-324 * rng.randint(1, 10**6) for _ in range(5000)]
    doubles = [x for x in doubles if x != 0.0]
    lines = "".join(f"{struct.unpack('<Q', struct.pack('<d', x))[0]:016x}\n" for x in doubles)
    out = subprocess.run([str(scenario_test), "numbers"], input=lines, capture_output=True, text=True, timeout=300, env=dict(os.environ, ASAN_OPTIONS="detect_leaks=1"))
    assert out.returncode == 0, out.stderr[-2000:]
    texts = out.stdout.split("\n")[:-1]
    assert len(texts) == len(doubles), (len(texts), len(doubles))
    bad = [(x, t) for x, t in zip(doubles, texts) if t == "ERR" or Decimal(t) != Decimal(repr(x)) or float(t) != x]
    assert not bad, bad[:5]
    assert len(doubles) >= 160000, len(doubles)


# ---- the copy builders -------------------------------------------------------------------------------------------------------


@pytest.fixture(scope="session")
def copy_test(tmp_path_factory):
    out = tmp_path_factory.mktemp("copy") / "copy_test"
    flags = list(STRICT) + (["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer", "-g"] if SANITIZE else [])
    sources = [str(C_DIR / "bentrix_client.c"), str(C_DIR / "bentrix_tools.c"), str(C_DIR / "bentrix_scenario.c"), str(HERE / "copy_test.c")]
    built = subprocess.run([CC, *flags, "-D_POSIX_C_SOURCE=200809L", "-I", str(C_DIR), *sources, "-o", str(out), "-lm"], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr[-4000:]
    return out


def test_the_copy_builders_write_the_models_text(copy_test):
    """Every kind of a copy with every setting called out of order, a scenario's, a text already holding transforms edited and every kind at its
    neutral value: the text each program writes is the Rust model's own `Recipe::to_text()` byte for byte; a text wraps to itself, with or without
    spaces; and a refusal is in Bentrix's words and changes nothing."""
    r = run(copy_test)
    assert r.returncode == 0 and "every check passed" in r.stdout, r.stdout[-3000:] + r.stderr[-2000:]


def test_a_failed_allocation_never_writes_a_text_with_a_member_left_out(copy_test, tmp_path_factory, tmp_path):
    """The copy's and the scenario's texts under an allocator that fails the Nth call, for every N: BX_OK writes the same text, a failure writes
    none and a copy's is BX_MEMORY. GNU ld's --wrap puts the counting allocator under the library.

    Mutations (2026-12-05): cp_put's `tx_str(&t, q)` guarded `if (q)` again - red, {"id":,"kind":...} comes back as BX_OK; tx_str given back
    its NULL-piece check - red the same way; bx_copy_limits' piece guarded - red."""
    base = run(copy_test, "text", "base1").stdout
    path = tmp_path / "base1.txt"
    path.write_text(base, newline="\n")
    out = tmp_path_factory.mktemp("alloc") / "alloc_test"
    flags = list(STRICT) + (["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer", "-g"] if SANITIZE else [])
    sources = [str(C_DIR / "bentrix_client.c"), str(C_DIR / "bentrix_tools.c"), str(C_DIR / "bentrix_scenario.c"), str(HERE / "alloc_test.c")]
    built = subprocess.run([CC, *flags, "-D_POSIX_C_SOURCE=200809L", "-I", str(C_DIR), *sources, "-Wl,--wrap=malloc", "-Wl,--wrap=realloc", "-Wl,--wrap=calloc", "-lm", "-o", str(out)], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr[-4000:]
    r = run(out, path, timeout=300)
    assert r.returncode == 0 and "every check passed" in r.stdout, r.stdout[-3000:] + r.stderr[-3000:]


def test_a_copy_asks_the_tools_with_its_text(copy_test, tmp_path):
    base0 = run(copy_test, "text", "base0").stdout
    assert base0.startswith("bentrix-recipe:{")
    with Stub(catalogue=TOOLS_VERSION, pair_secret=SECRET) as stub:
        stub.tool_answers["transformed_preview"] = {"text": base0}
        stub.tool_answers["transformed_create"] = {"market": "SYN-WILD"}
        r = subprocess.run([str(copy_test), "door"], capture_output=True, text=True, env=_with_agents(tmp_path, stub), timeout=60)
        assert r.returncode == 0, r.stdout + r.stderr
        got, _ = lines(r.stdout)
        assert got == {"start": "BX_OK", "start_text": "base0", "start_plain": "BX_OK", "preview": "BX_OK", "preview_plain": "BX_OK", "create": "BX_OK", "create_plain": "BX_OK"}, r.stdout
        assert stub.violations == []
        bench = "bentrix://lab/one/bench/two"
        second = {"bench": bench, "symbol": "GBPUSD"}
        asked = [(p["name"], p["arguments"]) for (m, p) in stub.calls if m == "tools/call" and p["name"].startswith("transformed_")]
        assert asked == [
            ("transformed_preview", {"bench": bench, "days": 1, "symbol": "EURUSD", "span_from": "2024-01-03", "span_to": "2024-02-01", "reads": "candles", "seed": 5}),
            ("transformed_preview", {"bench": bench, "days": 1}),
            ("transformed_preview", {"text": base0, "days": 3, "from": "2024-01-04", "candle_minutes": 60, "with": second}),
            ("transformed_preview", {"text": base0, "days": 1, "with": second}),
            ("transformed_create", {"laboratory": "bentrix://lab/generated", "text": base0, "name": "wild", "workbench": bench, "on_changed": "this_computer", "with": second}),
            ("transformed_create", {"laboratory": "bentrix://lab/generated", "text": base0, "name": "plain"}),
        ]


# ---- the forecast and the output helpers -----------------------------------------------------------------------------------


def _build_helper(tmp_path_factory, name, sources):
    out = tmp_path_factory.mktemp(name) / name
    flags = list(STRICT) + (["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer", "-g"] if SANITIZE else [])
    built = subprocess.run([CC, *flags, "-D_POSIX_C_SOURCE=200809L", "-I", str(C_DIR), str(C_DIR / "bentrix_client.c"), str(C_DIR / "bentrix_tools.c"), *[str(s) for s in sources], "-o", str(out), "-lm"], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr[-4000:]
    return out


@pytest.fixture(scope="session")
def forecast_test(tmp_path_factory):
    return _build_helper(tmp_path_factory, "forecast_test", [C_DIR / "bentrix_forecast.c", HERE / "forecast_test.c"])


@pytest.fixture(scope="session")
def output_test(tmp_path_factory):
    return _build_helper(tmp_path_factory, "output_test", [C_DIR / "bentrix_output.c", HERE / "output_test.c"])


def _with_agents(tmp_path, stub):
    home = tmp_path / "home"
    write_agents(home / ".local" / "share" / "bentrix" / "agents", stub.url)
    return dict(os.environ, HOME=str(home), LOCALAPPDATA="", ASAN_OPTIONS="detect_leaks=1")


def test_the_forecast_documents(forecast_test):
    r = run(forecast_test)
    assert r.returncode == 0 and "every check passed" in r.stdout, r.stdout[-2000:] + r.stderr[-2000:]


def test_a_forecast_is_put_and_put_many_through_the_tools(forecast_test, tmp_path):
    with Stub(catalogue=TOOLS_VERSION, pair_secret=SECRET) as stub:
        r = subprocess.run([str(forecast_test), "door", "put"], capture_output=True, text=True, env=_with_agents(tmp_path, stub), timeout=60)
        assert r.returncode == 0, r.stdout + r.stderr
        assert stub.violations == []
        calls = {p["name"]: p["arguments"] for (m, p) in stub.calls if m == "tools/call" and p["name"].startswith("forecast_put")}
        assert calls["forecast_put"]["bench"] == "bentrix://home/owner/bench/b1" and calls["forecast_put"]["forecast"]["model"] == "m1"
        assert "put_ms" not in calls["forecast_put"]["forecast"], "a forecast never names its arrival"
        many = calls["forecast_put_many"]
        assert many["all_or_nothing"] is True and [f["model"] for f in many["forecasts"]] == ["m1", "m2"]


SHEET = "bentrix://forecasts/eval"


def _sheet(forecast_test, tmp_path, ask, pages):
    with Stub(catalogue=TOOLS_VERSION, pair_secret=SECRET) as stub:
        stub.streams[SHEET] = pages
        r = subprocess.run([str(forecast_test), "sheet", ask], capture_output=True, text=True, env=_with_agents(tmp_path, stub), timeout=60)
        assert r.returncode == 0, r.stdout + r.stderr
        got, _ = lines(r.stdout)
        return got, list(stub.stream_after.get(SHEET, []))


def test_the_run_the_person_started_is_the_one_waited_for(forecast_test, tmp_path):
    pages = [
        {"items": [{"ask": "bentrix://ask/1", "state": "declined"}, {"ask": "bentrix://ask/2", "state": "asked"}], "next": "2"},
        {"items": [{"ask": "bentrix://ask/2", "state": "made_laboratory"}], "next": "3"},
        {"items": [{"ask": "bentrix://ask/2", "state": "started", "eval": 11}], "next": "4"},
    ]
    got, afters = _sheet(forecast_test, tmp_path, "bentrix://ask/2", pages)
    assert got["status"] == "BX_OK" and got["eval"] == "11", "another ask's decline is not this ask's"
    assert afters == ["0", "2", "3"], "the cursor moves with each page"


def test_a_decline_is_not_a_failure_and_a_failure_says_why(forecast_test, tmp_path):
    got, _ = _sheet(forecast_test, tmp_path, "bentrix://ask/2", [{"items": [{"ask": "bentrix://ask/2", "state": "declined"}], "next": "1"}])
    assert got["status"] == "BX_REFUSED" and got["kind"] == "declined_by_the_person" and "declined" in got["error"]
    got, _ = _sheet(forecast_test, tmp_path, "bentrix://ask/2", [{"items": [{"ask": "bentrix://ask/2", "state": "failed", "why": "the laboratory was not made"}], "next": "1"}])
    assert got["status"] == "BX_REFUSED" and got["kind"] == "eval_failed" and got["error"] == "the laboratory was not made"


def test_a_sheet_nobody_answers_ends_after_its_idle_waits(forecast_test, tmp_path):
    got, afters = _sheet(forecast_test, tmp_path, "bentrix://ask/2", [])
    assert got["status"] == "BX_TIMEOUT" and "no answer on the sheet" in got["error"]
    assert len(afters) == 3, "idle_limit 3 waits, no more"


def test_the_output_documents_and_their_refusals(output_test):
    r = run(output_test)
    assert r.returncode == 0 and "every check passed" in r.stdout, r.stdout[-3000:] + r.stderr[-2000:]


def test_an_output_is_checked_before_it_is_sent_and_never_names_its_arrival(output_test, tmp_path):
    with Stub(catalogue=TOOLS_VERSION, pair_secret=SECRET) as stub:
        r = subprocess.run([str(output_test), "door"], capture_output=True, text=True, env=_with_agents(tmp_path, stub), timeout=60)
        assert r.returncode == 0, r.stdout + r.stderr
        got, _ = lines(r.stdout)
        assert stub.violations == []
        assert got["bad"] == "BX_ARGUMENT" and got["put_many_bad"] == "BX_ARGUMENT" and got["meaning_profit"] == "BX_ARGUMENT", "a refusal is made before anything is sent"
        sent = [(p["name"], p["arguments"]) for (m, p) in stub.calls if m == "tools/call" and p["name"].startswith("output_")]
        names = [n for n, _ in sent]
        assert names == ["output_put", "output_put_many", "output_meaning_set", "output_meaning_set", "output_meaning_set"], names
        put = sent[0][1]
        assert put["output"]["horizon"] == {"steps": 4} and "put_ms" not in put["output"] and put["output"]["kind"] == "scalar"
        assert sent[1][1]["all_or_nothing"] is True and [o["output"] for o in sent[1][1]["outputs"]] == ["dir", "e"]
        assert sent[4][1]["meaning"]["high_means"] == "sell" and sent[4][1]["output"] == "o1" and sent[4][1]["model"] == "m1"
