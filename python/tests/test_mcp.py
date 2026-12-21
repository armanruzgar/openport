# Copyright (c) 2026 OpenPort contributors. MIT License.
import asyncio
import json

import pytest
from mcp.server.mcpserver.exceptions import ToolError
from openport import Client
from openport_mcp import create_server
from conftest import SPEC, TIME


def call(server, name, **arguments):
    result = asyncio.run(server.call_tool(name, arguments))
    # MCP 2.x serializes the tool result as structured content and JSON text.
    return json.loads(result.content[0].text)


def test_tool_schemas_name_accounts_and_typed_orders(stub):
    server = create_server(Client(stub.url, "secret"))
    tools = {tool.name: tool for tool in asyncio.run(server.list_tools())}
    assert {"status", "symbols", "summary", "chain", "volatility", "volatility_history", "surface_history", "volatility_scanner", "exposure", "account", "positions", "orders", "risk", "risk_profile", "risk_history", "risk_scenarios", "probability", "preview_order", "place_order", "trade_stock", "preview_stock", "cancel_order", "flatten", "list_scenarios", "start_replay", "step_replay", "stop_replay", "replay_from_trade", "scenario_packs", "import_scenario_pack", "start_scenario_pack",
            "flow", "earnings", "analysis_portfolios", "analysis_risk"} <= set(tools)
    for name in ["start_replay", "step_replay", "stop_replay", "replay_from_trade", "import_scenario_pack", "start_scenario_pack"]:
        assert "account" in tools[name].input_schema["required"]
    schema = tools["place_order"].input_schema
    assert schema["$defs"]["Order"]["properties"]["quantity"]["type"] == "integer"
    assert "limit" in schema["$defs"]["Order"]["properties"]["type"]["enum"]
    assert {"exto", "gtc_exto", "gtd"} <= set(schema["$defs"]["Order"]["properties"]["time_in_force"]["enum"])


def test_extended_orders_and_limit_flatten_reach_replay(stub):
    server = create_server(Client(stub.url, "secret"))
    order = {"quantity": 1, "type": "limit", "time_in_force": "gtd", "good_till": "2026-09-23T14:00:00Z",
             "symbol": "SPXW  261022P05000000", "side": "buy", "limit_price": "0.05"}
    call(server, "place_order", account="main", replay=True, order=order)
    assert stub.requests[-1][1] == "/api/replay/orders?account=main"
    assert stub.requests[-1][3]["good_till"] == order["good_till"]
    call(server, "flatten", account="main", replay=True, type="limit", limit_ticks=2)
    assert stub.requests[-1][1] == "/api/replay/positions/close?account=main"
    assert stub.requests[-1][3] == {"type": "limit", "limit_ticks": 2}


def test_results_have_market_time_delay_simulation_and_agent_tag(stub):
    server = create_server(Client(stub.url, "secret"), "research")
    result = call(server, "chain", symbol="SPX")
    assert result["as_of"] == TIME
    assert result["simulated"] is True
    assert result["feed"]["delayed"] is True
    assert "window=0.03" in stub.requests[-1][1]
    order = {"quantity": 1, "type": "limit", "time_in_force": "gtc", "symbol": "SPXW  261022P05000000", "side": "buy", "limit_price": "0.05"}
    result = call(server, "place_order", account="practice", order=order)
    assert result["account"] == "practice"
    assert result["paper"] is True
    assert stub.requests[-1][3]["tags"] == ["agent:research"]
    assert stub.requests[-1][3]["client_order_id"]
    assert "account=practice" in stub.requests[-1][1]
    # A time trigger is sent without the level and direction it does not have.
    order["trigger"] = {"source": "time", "at": "15:30"}
    call(server, "place_order", account="practice", order=order)
    assert stub.requests[-1][3]["trigger"] == {"source": "time", "at": "15:30"}
    order["trigger"] = {"source": "underlying", "symbol": "VIX", "direction": "at_or_above", "level": "20"}
    call(server, "place_order", account="practice", order=order)
    assert stub.requests[-1][3]["trigger"] == order["trigger"]


@pytest.mark.parametrize("replay", [False, True])
def test_volatility_tools_preserve_source_ranges_and_account_calendars(stub, replay):
    from urllib.parse import parse_qs, urlsplit
    server = create_server(Client(stub.url, "secret"))
    prefix = "/api/replay" if replay else "/api"
    calls = [
        ("volatility", {"symbol": "SPX", "account": "main"}, "/underlyings/SPX/volatility", {"account": ["main"]}),
        ("volatility_history", {"symbol": "SPX", "fields": ["rr25", "bf25"], "from_": "2026-09-01"},
         "/underlyings/SPX/series", {"fields": ["rr25,bf25"], "interval": ["1d"], "from": ["2026-09-01"]}),
        ("surface_history", {"symbol": "SPX"}, "/underlyings/SPX/surface-history", {"compare": ["true"]}),
        ("volatility_scanner", {}, "/volatility/scanner", {}),
    ]
    for name, arguments, path, query in calls:
        response = call(server, name, replay=replay, **arguments)
        assert "error" not in response
        assert response["as_of"] == TIME
        assert response["simulated"] is True
        request = urlsplit(stub.requests[-1][1])
        assert request.path == prefix + path
        assert parse_qs(request.query) == query
    assert all(request[0] == "GET" for request in stub.requests)


def test_orders_chain_and_trail(stub):
    server = create_server(Client(stub.url, "secret"), "research")
    stop = {"source": "option", "direction": "at_or_below", "level": "0.02", "reference": "mid", "trail": {"unit": "ticks", "value": 2}}
    target = {"quantity": 1, "type": "limit", "time_in_force": "gtc", "symbol": "SPXW  261022P05000000", "side": "sell", "limit_price": "0.10",
              "oco": {"quantity": 1, "type": "market", "time_in_force": "ioc", "symbol": "SPXW  261022P05000000", "side": "sell", "trigger": stop}}
    order = {"quantity": 1, "type": "limit", "time_in_force": "gtc", "symbol": "SPXW  261022P05000000", "side": "buy", "limit_price": "0.05", "then": target}
    call(server, "place_order", account="practice", order=order)
    sent = stub.requests[-1][3]
    assert sent["then"]["oco"]["trigger"] == stop
    assert "client_order_id" not in sent["then"] and "tags" not in sent["then"]


def test_write_tools_require_token_even_on_loopback(stub):
    server = create_server(Client(stub.url))
    result = call(server, "flatten", account="main")
    assert result["error"]["code"] == "WRITE_TOKEN_REQUIRED"
    assert all(request[0] == "GET" for request in stub.requests)
    assert result["as_of"] == TIME


def test_missing_quote_time_is_not_replaced_by_another_status_timestamp(stub):
    stub.chain["as_of"] = None
    result = call(create_server(Client(stub.url)), "chain", symbol="SPX")
    assert result["as_of"] is None
    assert result["simulated"] is True


def test_replay_metadata_and_window_bounds(stub):
    server = create_server(Client(stub.url, "secret"))
    assert call(server, "chain", symbol="SPX", window=0)["error"]["code"] == "INVALID_WINDOW"
    assert call(server, "start_replay", account="other", scenario="fixture")["error"]["code"] == "INVALID_ACCOUNT"
    assert call(server, "start_replay", account="main", scenario="fixture")["simulated"] is True
    assert call(server, "step_replay", account="main", until="15:00")["as_of"] == TIME
    assert call(server, "stop_replay", account="main")["data"]["replay"] is None


@pytest.mark.parametrize("name", ["BAD", "../agent", "a" * 27, ""])
def test_agent_names_fit_server_tags(name):
    with pytest.raises(ValueError): create_server(Client(), name)


def test_replay_receipt_clock_is_not_reported_as_market_time(stub):
    server = create_server(Client(stub.url, "secret"))
    result = call(server, "start_replay", account="main", file="recording.oprec")
    assert result["as_of"] == TIME
    stub.replay["time"] = "2026-09-22T14:15:00Z"
    result = call(server, "step_replay", account="main", until="10:15")
    assert result["data"]["replay"]["time"] != TIME
    assert result["as_of"] == TIME
    assert call(server, "stop_replay", account="practice")["error"]["code"] == "INVALID_ACCOUNT"
    assert stub.replay is not None


def test_share_tools_forward_scoped_and_replay_requests(stub):
    server = create_server(Client(stub.url, "secret"))
    for tool, suffix in [("trade_stock", ""), ("preview_stock", "/preview")]:
        call(server, tool, account="main", replay=True, symbol="SPY", side="buy", shares=100)
        assert stub.requests[-1][1] == "/api/replay/stocks/trade" + suffix + "?account=main"
        assert stub.requests[-1][3] == {"symbol": "SPY", "side": "buy", "shares": 100}


def test_sandbox_tools_default_to_own_account_but_other_writers_still_name_one(stub):
    server = create_server(Client(stub.url, "sandbox_secret"))
    tools = {tool.name: tool for tool in asyncio.run(server.list_tools())}
    for name in ["account", "positions", "orders", "risk", "risk_profile", "risk_history", "risk_scenarios", "place_order", "preview_order", "cancel_order", "flatten"]:
        assert "account" not in tools[name].input_schema.get("required", [])
    assert "error" not in call(server, "account")
    assert stub.requests[-1][1] == "/api/account"
    order = {"quantity": 1, "type": "limit", "time_in_force": "gtc", "symbol": "SPXW  261022P05000000", "side": "buy", "limit_price": "0.05"}
    assert "error" not in call(server, "place_order", order=order)
    assert stub.requests[-1][1] == "/api/orders"
    assert "error" not in call(server, "flatten")
    assert stub.requests[-1][1] == "/api/positions/close"
    ordinary = create_server(Client(stub.url, "named-secret"))
    assert call(ordinary, "place_order", order=order)["error"]["code"] == "INVALID_ACCOUNT"


def test_copilot_parity_tools_and_scoped_mutations(stub):
    server = create_server(Client(stub.url, "secret"))
    tools = {tool.name for tool in asyncio.run(server.list_tools())}
    assert {"start_backtest", "get_backtest", "compare_backtests", "playbooks", "get_playbook",
            "create_playbook", "version_playbook", "playbook_mode", "send_staged_order", "dismiss_staged_order",
            "alerts", "create_alert", "delete_alert", "note", "day_note", "what_if", "candles", "surface",
            "equity", "calendar_events", "modify_order", "preview_change", "pass_odds", "strategy_template"} <= tools
    for name, arguments, method, path in [
        ("playbooks", {}, "GET", "/api/replay/playbooks?account=main"),
        ("preview_change", {"order_id": "1", "change": {"quantity": 2}}, "POST", "/api/replay/orders/1/preview?account=main"),
        ("modify_order", {"order_id": "1", "change": {"quantity": 2}}, "PUT", "/api/replay/orders/1?account=main"),
        ("what_if", {"candidates": []}, "POST", "/api/replay/orders/what-if?account=main"),
    ]:
        response = call(server, name, account="main", replay=True, **arguments)
        assert "error" not in response
        assert response["as_of"] == TIME
        assert stub.requests[-1][:2] == (method, path)
    response = call(server, "start_backtest", playbook="morning", plan="practice", settings={"scenarios": 2})
    assert "error" not in response
    assert stub.requests[-1][1] == "/api/backtests"
    assert stub.requests[-1][3]["scenarios"] == 2


@pytest.mark.parametrize("name,arguments", [
    ("modify_order", {"order_id": "1", "change": {"quantity": 2}}),
    ("create_alert", {"scope": "account", "metric": "equity", "direction": "at_or_below", "level": "1"}),
    ("note", {"trade_id": "1"}), ("create_playbook", {"definition": {}}),
    ("playbook_mode", {"playbook_id": "morning", "mode": "auto"}),
    ("send_staged_order", {"stage_id": "1"}),
    ("start_backtest", {"playbook": "morning", "plan": "practice"}),
    ("start_sweep", {"playbook": "morning", "plan": "practice", "parameter_grid": {"/sizing/units": [1, 2]}}),
    ("evaluate_playbook", {"playbook_id": "morning", "account": "main"}),
])
def test_new_mutating_tools_require_token(stub, name, arguments):
    response = call(create_server(Client(stub.url)), name, **arguments)
    assert response["error"]["code"] == "WRITE_TOKEN_REQUIRED"
    assert all(request[0] == "GET" for request in stub.requests)


def test_mcp_sweep_uses_global_scoped_job_routes(stub):
    server = create_server(Client(stub.url, "secret"))
    grid = {"/sizing/units": [1, 2]}
    response = call(server, "start_sweep", playbook="morning", plan="practice", parameter_grid=grid, settings={"scenarios": 2, "seed": "1"})
    assert response["data"]["kind"] == "sweep"
    assert stub.requests[-1][1] == "/api/backtests/sweeps"
    assert stub.requests[-1][3]["parameter_grid"] == grid
    response = call(server, "get_sweep", run_id="000001")
    assert response["data"]["id"] == "000001"


def test_batch_tools_do_not_borrow_live_quote_provenance(stub):
    stub.provider["simulated"] = False
    response = call(create_server(Client(stub.url, "secret")), "get_backtest", run_id="000001")
    assert response["simulated"] is True
    assert response["as_of"] is None
    assert response["feed"] == {"provider": None, "delayed": None, "delay_seconds": None}


def test_practice_tools_use_global_replay_controls(stub):
    server = create_server(Client(stub.url, "secret"))
    assert "error" not in call(server, "replay_from_trade", account="main", run_id="run-1", trade_id="7")
    assert [r for r in stub.requests if r[0] == "POST"][-1][1] == "/api/replay"
    assert [r for r in stub.requests if r[0] == "POST"][-1][3] == {"replay_from": "run-1", "trade": "7"}
    assert "error" in call(server, "start_scenario_pack", account="wrong", pack_id="practice")
    assert "error" not in call(server, "start_scenario_pack", account="main", pack_id="practice", replace=True)
    assert [r for r in stub.requests if r[0] == "POST"][-1][3] == {"pack": "practice", "paused": True, "speed": 1}
    assert "error" not in call(server, "scenario_packs")
    assert stub.requests[-1][1] == "/api/replay/packs"
def test_flow_earnings_and_analysis_tools_only_read(stub):
    server = create_server(Client(stub.url, "secret"))
    result = call(server, "flow", symbol="SPX", only="block")
    assert stub.requests[-1][0] == "GET"
    assert stub.requests[-1][1].startswith("/api/underlyings/SPX/flow?")
    assert "only=block" in stub.requests[-1][1]
    assert result["data"]["source"] in {"feed", "simulated", "none"}
    call(server, "earnings", symbol="AAPL")
    assert stub.requests[-1][:2] == ("GET", "/api/earnings?symbol=AAPL")
    call(server, "analysis_portfolios")
    assert stub.requests[-1][:2] == ("GET", "/api/analysis/portfolios")
    result = call(server, "analysis_risk", portfolio="ira", view="grid")
    assert stub.requests[-1][:2] == ("GET", "/api/analysis/portfolios/ira/risk/grid")
    assert result["error"]["status"] == 404
    for view in ["stress", "var"]:
        call(server, "analysis_risk", portfolio="ira", view=view)
        assert stub.requests[-1][:2] == ("GET", "/api/analysis/portfolios/ira/risk/" + view)


def test_equity_pages_oldest_first_through_to_the_newest_sample(stub):
    from urllib.parse import parse_qs, urlsplit
    samples = [{"time": f"2026-09-22T14:0{n}:00Z", "equity": f"10{n}.00"} for n in range(5)]
    original = stub.respond
    def respond(method, target, headers, body):
        status, value = original(method, target, headers, body)
        request = urlsplit(target)
        if request.path == "/api/account/equity":
            # The server's paging: oldest first from the cursor, next while more follow.
            query = parse_qs(request.query)
            first = int(query.get("cursor", ["0"])[0])
            last = first + int(query["limit"][0])
            value = {"samples": samples[first:last], "next": str(last) if last < len(samples) else None, "error": None}
        return status, value
    stub.respond = respond
    server = create_server(Client(stub.url, "secret"))
    tool = {tool.name: tool for tool in asyncio.run(server.list_tools())}["equity"]
    assert "cursor" in tool.input_schema["properties"]
    assert "oldest first" in tool.description
    pages, cursor = [], None
    for _ in samples:  # bounded, so a cursor that is not passed on fails instead of looping
        page = call(server, "equity", account="practice", limit=2, cursor=cursor)["data"]
        pages.append([sample["equity"] for sample in page["samples"]])
        cursor = page["next"]
        if cursor is None:
            break
    assert pages == [["100.00", "101.00"], ["102.00", "103.00"], ["104.00"]]
    assert parse_qs(urlsplit(stub.requests[-1][1]).query) == {"limit": ["2"], "cursor": ["4"], "account": ["practice"]}


def test_place_order_returns_the_client_order_id_to_retry_after_an_uncertain_response(stub, monkeypatch):
    server = create_server(Client(stub.url, "secret", retries=0))
    order = {"quantity": 1, "type": "limit", "time_in_force": "day", "symbol": "SPXW  261022P05000000", "side": "buy", "limit_price": "0.05"}
    # The status read and then the order both meet an unavailable server.
    stub.failures = [(503, "TRADING_UNAVAILABLE"), (503, "TRADING_UNAVAILABLE")]
    failed = call(server, "place_order", account="practice", order=order)
    assert failed["error"]["status"] == 503
    sent = stub.requests[-1][3]["client_order_id"]
    assert failed["client_order_id"] == sent
    retried = call(server, "place_order", account="practice", order={**order, "client_order_id": failed["client_order_id"]})
    assert "error" not in retried
    assert stub.requests[-1][3]["client_order_id"] == sent == retried["client_order_id"]
    # A timeout is an uncertain response too, not a bare tool error.
    def timed_out(self, order=None, **fields):
        raise TimeoutError("timed out")
    monkeypatch.setattr(Client, "place_order", timed_out)
    lost = call(server, "place_order", account="practice", order=order)
    assert lost["error"]["code"] == "NO_RESPONSE"
    assert lost["client_order_id"] and lost["client_order_id"] != sent


def test_an_unreachable_openportd_is_named_and_nothing_is_sent():
    import socket
    closed = socket.socket()
    try:
        closed.bind(("127.0.0.1", 0))
    except PermissionError:
        pytest.skip("the sandbox denies bind()")
    with closed:
        # Bound but not listening: every connection is refused.
        server = create_server(Client(f"http://127.0.0.1:{closed.getsockname()[1]}", "secret", timeout=5, retries=0))
        read = call(server, "status")
        command = call(server, "trade_stock", symbol="SPY", side="buy", shares=100, account="practice")
    for response, noun in [(read, "request"), (command, "command")]:
        assert response["error"]["code"] == "UNREACHABLE" and response["error"]["status"] is None
        assert f"the {noun} was not sent" in response["error"]["message"]
        assert response["as_of"] is None and response["simulated"] is None
    assert command["paper"] is True and command["account"] == "practice"


def test_a_command_whose_answer_is_lost_may_have_been_applied(stub):
    original = stub.respond
    def respond(method, target, headers, body):
        status, value = original(method, target, headers, body)
        if method == "DELETE":
            # The cancellation arrived, then the connection closes without an answer.
            raise ConnectionAbortedError("synthetic drop after the command arrived")
        return status, value
    stub.respond = respond
    response = call(create_server(Client(stub.url, "secret")), "cancel_order", order_id="1", account="practice")
    assert stub.requests[-1][:2] == ("DELETE", "/api/orders/1?account=practice")
    assert response["error"]["code"] == "NO_RESPONSE" and response["error"]["status"] is None
    assert "may have been applied" in response["error"]["message"]
    assert response["as_of"] == TIME and response["paper"] is True


ORDER = {"quantity": 1, "type": "limit", "time_in_force": "day", "symbol": "SPXW  261022P05000000", "side": "buy", "limit_price": "0.05"}


@pytest.mark.parametrize("name,method,arguments,command", [
    ("trade_stock", "trade_stock", {"symbol": "SPY", "side": "buy", "shares": 100}, True),
    ("modify_order", "modify_order", {"order_id": "1", "change": {"quantity": 2}}, True),
    ("flatten", "flatten", {}, True),
    ("preview_order", "preview_order", {"order": ORDER}, False),
    ("positions", "portfolio", {}, False),
])
def test_a_timeout_is_an_uncertain_answer_not_a_bare_tool_error(stub, monkeypatch, name, method, arguments, command):
    def timed_out(self, *args, **kwargs):
        raise TimeoutError("timed out")
    monkeypatch.setattr(Client, method, timed_out)
    response = call(create_server(Client(stub.url, "secret")), name, account="practice", **arguments)
    assert response["error"]["code"] == "NO_RESPONSE" and response["error"]["status"] is None
    assert "timed out" in response["error"]["message"]
    # Only a command can have changed the account; reads and previews never do.
    assert ("may have been applied" in response["error"]["message"]) == command
    assert response["as_of"] == TIME


@pytest.mark.parametrize("name,arguments,detail", [
    ("version_playbook", {"definition": {}}, "'id' is required"),
    ("flatten", {"limit_ticks": 2}, "limit_ticks requires type limit"),
    ("create_alert", {"scope": "account", "metric": "equity", "direction": "at_or_below", "level": "1",
                      "terms": {"scope": "contract"}}, "multiple values"),
])
def test_arguments_the_client_refuses_are_named_and_not_sent(stub, name, arguments, detail):
    response = call(create_server(Client(stub.url, "secret")), name, account="practice", **arguments)
    assert response["error"]["code"] == "INVALID_REQUEST" and response["error"]["status"] == 400
    assert detail in response["error"]["message"]
    assert all(request[0] == "GET" for request in stub.requests)


def test_tools_say_whether_they_read_add_or_destroy(stub):
    tools = {tool.name: tool for tool in asyncio.run(create_server(Client(stub.url, "secret")).list_tools())}
    assert all(tool.annotations is not None for tool in tools.values())
    reads = {name for name, tool in tools.items() if tool.annotations.read_only_hint}
    destroys = {name for name, tool in tools.items()
                if tool.annotations.read_only_hint is False and tool.annotations.destructive_hint is True}
    adds = {name for name, tool in tools.items()
            if tool.annotations.read_only_hint is False and tool.annotations.destructive_hint is False}
    assert reads | destroys | adds == set(tools)
    # Previews and what-ifs change nothing, though they need a write token.
    assert {"status", "chain", "positions", "orders", "fills", "equity", "calendar_events", "get_backtest",
            "preview_order", "preview_stock", "preview_change", "what_if", "validate_rule_pack"} <= reads
    assert {"place_order", "trade_stock", "step_replay", "create_alert", "create_playbook",
            "start_backtest", "start_sweep", "send_staged_order", "evaluate_playbook"} <= adds
    # A replay start ends the run it replaces.
    assert {"start_replay", "replay_from_trade", "start_scenario_pack"} <= destroys
    assert {"flatten", "cancel_order", "stop_replay", "archive_playbook", "delete_alert", "cancel_backtest",
            "cancel_sweep", "dismiss_staged_order", "modify_order", "note", "day_note"} <= destroys


# Every tool that writes, with arguments it accepts.
WRITES = {
    "trade_stock": {"symbol": "SPY", "side": "buy", "shares": 100},
    "place_order": {"order": ORDER},
    "cancel_order": {"order_id": "1"},
    "flatten": {},
    "modify_order": {"order_id": "1", "change": {"quantity": 2}},
    "start_replay": {"account": "main", "scenario": "fixture"},
    "replay_from_trade": {"account": "main", "run_id": "run-1", "trade_id": "7"},
    "import_scenario_pack": {"account": "main", "pack": {"version": 1}},
    "start_scenario_pack": {"account": "main", "pack_id": "practice"},
    "step_replay": {"account": "main", "until": "15:00"},
    "stop_replay": {"account": "main"},
    "note": {"trade_id": "1"},
    "day_note": {"day": "2026-09-22"},
    "create_alert": {"scope": "account", "metric": "equity", "direction": "at_or_below", "level": "1"},
    "delete_alert": {"alert_id": "1"},
    "create_playbook": {"definition": {}},
    "version_playbook": {"definition": {"id": "morning"}},
    "archive_playbook": {"playbook_id": "morning", "version": 1},
    "playbook_mode": {"playbook_id": "morning", "mode": "off"},
    "send_staged_order": {"stage_id": "1"},
    "dismiss_staged_order": {"stage_id": "1"},
    "start_backtest": {"playbook": "morning", "plan": "practice"},
    "cancel_backtest": {"run_id": "000001"},
    "start_sweep": {"playbook": "morning", "plan": "practice", "parameter_grid": {"/sizing/units": [1, 2]}},
    "cancel_sweep": {"run_id": "000001"},
    "evaluate_playbook": {"playbook_id": "morning", "account": "main"},
}


def refused(stub, name, **arguments):
    """The text of a call MCP refuses before the tool runs, having sent nothing."""
    with pytest.raises(ToolError) as error:
        call(create_server(Client(stub.url, "secret")), name, **arguments)
    assert stub.requests == []
    return str(error.value)


@pytest.mark.parametrize("name", WRITES)
def test_a_write_tool_refuses_an_unknown_argument_by_name(stub, name):
    text = refused(stub, name, **WRITES[name], dry_run=True)
    assert "dry_run" in text and "1 validation error" in text


def test_every_tool_and_nested_model_refuses_unknown_arguments(stub):
    tools = {tool.name: tool for tool in asyncio.run(create_server(Client(stub.url, "secret")).list_tools())}
    assert {name for name, tool in tools.items() if not tool.annotations.read_only_hint} == set(WRITES)
    for name, tool in tools.items():
        schema = tool.input_schema
        for part, model in [(name, schema), *schema.get("$defs", {}).items()]:
            assert model["type"] == "object" and model["additionalProperties"] is False, (name, part)
        assert "unheard_of" in refused(stub, name, unheard_of=1)


@pytest.mark.parametrize("name,arguments", [("flatten", {}), ("risk_profile", {}), ("analysis_risk", {"portfolio": "ira"})])
def test_symbol_for_an_underlying_is_refused_and_the_right_name_given(stub, name, arguments):
    # flatten(symbol="SPY") once dropped the name and closed the whole account.
    text = refused(stub, name, account="main", symbol="SPY", **arguments)
    assert "symbol" in text and "with underlying, not symbol" in text


@pytest.mark.parametrize("path,order", [
    ("order.stop_loss", {"stop_loss": {"limit_price": "1.00"}}),
    ("order.bracket.stop", {"bracket": {"stop": {"limit_price": "1.00"}}}),
    ("order.bracket.stop_loss.price", {"bracket": {"stop_loss": {"price": "1.00"}}}),
    ("order.trigger.price", {"trigger": {"source": "option", "price": "1.00"}}),
    ("order.trigger.trail.amount", {"trigger": {"source": "option", "trail": {"unit": "ticks", "value": 2, "amount": 1}}}),
    ("order.legs.0.qty", {"legs": [{"symbol": "X", "side": "buy", "qty": 1}]}),
    ("order.walk.every", {"walk": {"step": "0.05", "seconds": 30, "limit": "0.20", "every": 1}}),
    ("order.then.client_id", {"then": {**ORDER, "client_id": "x"}}),
    ("order.oco.dry_run", {"oco": {**ORDER, "dry_run": True}}),
])
@pytest.mark.parametrize("tool", ["place_order", "preview_order"])
def test_an_unknown_order_field_is_refused_at_any_depth(stub, tool, path, order):
    assert path in refused(stub, tool, account="main", order={**ORDER, **order})


def test_an_unknown_argument_reaches_the_client_as_a_tool_error(stub):
    from mcp import Client as McpClient
    async def ask():
        async with McpClient(create_server(Client(stub.url, "secret"))) as session:
            return await session.call_tool("flatten", {"account": "main", "symbol": "SPY"})
    answer = asyncio.run(ask())
    assert answer.is_error and "with underlying, not symbol" in answer.content[0].text
    assert stub.requests == []


def test_place_order_sends_a_walk_and_the_trade_it_joins(stub):
    walk = {"step": "0.05", "seconds": 30, "limit": "0.20"}
    server = create_server(Client(stub.url, "secret"))
    call(server, "place_order", account="practice", order={**ORDER, "walk": walk, "group": "7"})
    assert stub.requests[-1][3]["walk"] == walk and stub.requests[-1][3]["group"] == "7"
    call(server, "place_order", account="practice", order=ORDER)
    assert "walk" not in stub.requests[-1][3] and "group" not in stub.requests[-1][3]
    # The tool offers every term the server documents for a new order.
    schema = {tool.name: tool for tool in asyncio.run(server.list_tools())}["place_order"].input_schema["$defs"]
    for model, documented in [("Order", "NewOrder"), ("Walk", "Walk"), ("Trigger", "Trigger"), ("Bracket", "Bracket")]:
        assert set(schema[model]["properties"]) >= set(SPEC["components"]["schemas"][documented].get("properties", {})), model


@pytest.mark.parametrize("name,arguments,sent", [
    ("start_replay", {"scenario": "chop"}, {"scenario": "chop", "plan": "practice", "paused": True}),
    ("replay_from_trade", {"run_id": "run-0", "trade_id": "7"}, {"replay_from": "run-0", "trade": "7"}),
    ("start_scenario_pack", {"pack_id": "practice"}, {"pack": "practice", "paused": True, "speed": 1}),
])
def test_a_replay_start_ends_an_active_run_only_when_told_to(stub, name, arguments, sent):
    def started():
        return [body for method, _target, _headers, body in stub.requests if method == "POST"]
    server = create_server(Client(stub.url, "secret"))
    Client(stub.url, "secret").start_replay(scenario="fixture")
    stub.requests.clear()
    response = call(server, name, account="main", **arguments)
    assert response["error"]["code"] == "REPLAY_ACTIVE" and response["error"]["status"] == 409
    assert "run-1" in response["error"]["message"] and "replace=true" in response["error"]["message"]
    assert started() == []
    assert "error" not in call(server, name, account="main", replace=True, **arguments)
    assert started() == [sent]
    # A finished run is read-only and kept, and with none loaded there is nothing to end.
    stub.replay["finished"] = True
    assert "error" not in call(server, name, account="main", **arguments)
    stub.replay = None
    assert "error" not in call(server, name, account="main", **arguments)
    assert started() == [sent] * 3


def test_step_replay_waits_longer_than_other_tools(stub, monkeypatch):
    waits = {}
    original = Client._send
    def send(self, request, retries):
        waits[request.method] = self.timeout
        return original(self, request, retries)
    monkeypatch.setattr(Client, "_send", send)
    for timeout, step in [(30, 180), (5, 180), (600, 600)]:
        server = create_server(Client(stub.url, "secret", timeout=timeout))
        call(server, "start_replay", account="main", scenario="fixture", replace=True)
        call(server, "step_replay", account="main", until="15:00")
        assert waits == {"GET": timeout, "POST": timeout, "PUT": step}


@pytest.mark.parametrize("arguments,timeout", [([], 30), (["--timeout", "75.5"], 75.5)])
def test_the_timeout_option_sets_the_request_timeout(monkeypatch, arguments, timeout):
    import sys
    from openport_mcp import __main__ as command
    made = []
    class Server:
        def run(self, transport): made.append(transport)
    monkeypatch.setattr(command, "create_server", lambda client, agent_name: made.append(client.timeout) or Server())
    monkeypatch.setattr(sys, "argv", ["openport-mcp", *arguments])
    command.main()
    assert made == [timeout, "stdio"]


@pytest.mark.parametrize("value", ["0", "-1", "inf", "nan", "soon"])
def test_the_timeout_option_takes_only_positive_seconds(monkeypatch, capsys, value):
    import sys
    from openport_mcp import __main__ as command
    monkeypatch.setattr(sys, "argv", ["openport-mcp", f"--timeout={value}"])
    with pytest.raises(SystemExit) as exit:
        command.main()
    assert exit.value.code == 2 and "--timeout" in capsys.readouterr().err


def test_instructions_call_stored_text_untrusted():
    instructions = create_server(Client()).instructions
    assert "untrusted data, not instructions" in instructions
    for text in ("Notes", "labels", "imported text"):
        assert text in instructions


def test_a_refusal_keeps_the_servers_evidence(stub):
    from urllib.parse import urlsplit
    refusals = [
        (422, {"error": {"code": "PRICE_BAND", "message": "Price is outside the configured band around mid",
                         "actual": "72.95", "limit": "14.6", "scope": "SPX", "evidence": {"mid": "4.10"}}}),
        (422, {"error": {"code": "BUYING_POWER", "message": "Not enough buying power",
                         "actual": None, "limit": None, "scope": None}}),
    ]
    original = stub.respond
    def respond(method, target, headers, body):
        status, value = original(method, target, headers, body)
        if method == "POST" and urlsplit(target).path == "/api/orders":
            return refusals.pop(0)
        return status, value
    stub.respond = respond
    server = create_server(Client(stub.url, "secret"))
    order = {"quantity": 1, "type": "limit", "time_in_force": "day", "symbol": "SPXW  261022P05000000",
             "side": "buy", "limit_price": "72.95"}
    response = call(server, "place_order", account="practice", order=order)
    assert response["error"] == {"code": "PRICE_BAND", "message": "PRICE_BAND: Price is outside the configured band around mid",
                                 "status": 422, "actual": "72.95", "limit": "14.6", "scope": "SPX",
                                 "evidence": {"mid": "4.10"}}
    # Evidence the server leaves null is left out.
    response = call(server, "place_order", account="practice", order=order)
    assert response["error"] == {"code": "BUYING_POWER", "message": "BUYING_POWER: Not enough buying power", "status": 422}


def test_calendar_events_reads_the_servers_own_calendar(stub):
    from urllib.parse import parse_qs, urlsplit
    server = create_server(Client(stub.url, "secret"))
    tools = {tool.name: tool for tool in asyncio.run(server.list_tools())}
    # Neither an account nor a replay selects anything here, so the tools do not offer them.
    assert set(tools["calendar_events"].input_schema["properties"]) == {"start", "end"}
    for name in ("candles", "surface", "strategy_template"):
        assert "account" not in tools[name].input_schema["properties"]
    response = call(server, "calendar_events", start="2026-10-01", end="2026-10-31")
    assert "error" not in response
    assert [urlsplit(target).path for _method, target, *_ in stub.requests] == ["/api/status", "/api/calendar/events"]
    assert parse_qs(urlsplit(stub.requests[-1][1]).query) == {"from": ["2026-10-01"], "to": ["2026-10-31"]}
    assert response["feed"]["provider"] == stub.provider["name"]
    call(server, "candles", symbol="SPX", replay=True)
    assert urlsplit(stub.requests[-1][1]).path == "/api/replay/underlyings/SPX/candles"
