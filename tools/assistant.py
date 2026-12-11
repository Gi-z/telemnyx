#!/usr/bin/env python3
# A Telnyx AI Assistant you can call (or chat with) to ask how the devices are doing: the brief's
# "ingest -> assistant" stretch goal. It reads the public query API through two webhook tools:
#
#   get_fleet   GET /metrics               every device's status, last seen, alert, SIM
#   get_device  GET /devices/{device_id}   one device, with its last 60 readings
#
#   python3 tools/assistant.py apply                     create it, or update it to match this file
#   python3 tools/assistant.py chat "Is esp32c6-01 ok?"   ask by text (no phone number needed)
#   python3 tools/assistant.py show                       its id, and the TeXML app for a number
#
# Nothing in the backend changes: the assistant is one more reader of the query API, like
# Grafana.
# To call it, a Telnyx number with voice must point at the assistant's TeXML app (README §6).
# Uses TELNYX_API_KEY and QUERY_URL (default below) from .env. Standard library only.

import argparse
import json
import os
import sys
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "backend", "tools"))

from provision import API_BASE, ENV_PATH, read_env, require

NAME = "telemnyx device line"
DEFAULT_QUERY_URL = "https://telemnyx-query-e4dfa6fb-8.telnyxcompute.com"
HTTP_TIMEOUT = 60  # s; chat waits for the model and its tool calls

INSTRUCTIONS = """You answer questions about telemnyx IoT devices: small boards with a temperature,
humidity and pressure sensor and a motion sensor, reporting over a Telnyx cellular SIM.

Always call a tool before answering; never guess or reuse an old answer. Use get_fleet for any
question about status, the latest reading, alerts or the SIM, even for one device: it is smaller
and faster. Use get_device only for history or trends ("has it been warming up?"). Device ids
are lowercase, like esp32c6-01, esp32c6-02 or sim-canary; a caller saying "board one" or
"E S P one" means esp32c6-01, and "board two" means esp32c6-02.

How to read the data:
- device_health.status: ok (reporting), overdue (late), silent (stopped; silent_class says why:
  device_silent means the device itself, sim_problem means the SIM is disabled or out of data),
  never_seen.
- device_health.last_seen_s: seconds since the last reading.
- device_health.last_reading: temp_c (Celsius), rh_pct (humidity %), pressure_hpa, motion_count
  (motion events since the reading before), wifi_rssi_dbm.
- device_health.alert: active is true when the temperature is over the threshold; reason says why.
- device_health.counters: accepted, duplicate, late, gaps, rejected readings since first seen.
- sim_health: status (enabled, disabled, ...), consumed_mb, data_limit_mb, used_pct.

You are speaking on a phone call, so answer in one to three short sentences. Round numbers (one
decimal for temperature, whole seconds and percent). Say times as "12 seconds ago", never as
timestamps. Lead with whether the device is OK. Mention the SIM only if asked or if it's the
problem. If a tool fails, say the device backend couldn't be reached."""

GREETING = "Hi, this is the telemnyx device line. Which device would you like to check?"


def fillers(what: str) -> list:
    # spoken on a call while the query API answers (1.5-4 s), so the caller isn't left in silence
    return [
        {"type": "request_start", "content": f"One moment, checking {what}."},
        {"type": "request_response_delayed", "content": "Still checking.", "timing_ms": 4000},
    ]


def tools(query_url: str) -> list:
    return [
        {
            "type": "webhook",
            "timeout_ms": 10000,
            "webhook": {
                "name": "get_fleet",
                "description": "Status of every device: health, last seen, latest reading, "
                "alert, delivery counters and SIM status.",
                "url": f"{query_url}/metrics",
                "method": "GET",
                "messages": fillers("the devices"),
            },
        },
        {
            "type": "webhook",
            "timeout_ms": 10000,
            "webhook": {
                "name": "get_device",
                "description": "One device's last 60 readings, for history and trends. Larger "
                "and slower than get_fleet.",
                "url": f"{query_url}/devices/{{device_id}}",
                "method": "GET",
                "messages": fillers("its history"),
                "path_parameters": {
                    "type": "object",
                    "properties": {
                        "device_id": {
                            "type": "string",
                            "description": "Device id, lowercase, e.g. esp32c6-01.",
                        }
                    },
                    "required": ["device_id"],
                },
            },
        },
    ]


def api(key: str, method: str, path: str, body=None) -> dict:
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(
        f"{API_BASE}{path}",
        data=data,
        method=method,
        headers={
            "Authorization": f"Bearer {key}",
            "Content-Type": "application/json",
            "User-Agent": "telemnyx-tools/1",
        },
    )
    try:
        with urllib.request.urlopen(req, timeout=HTTP_TIMEOUT) as resp:
            raw = resp.read()
    except urllib.error.HTTPError as e:
        sys.exit(f"Telnyx API error: {method} {path} -> HTTP {e.code} {e.read()[:500]!r}")
    return json.loads(raw) if raw else {}


def find(key: str):
    """
        The assistant named NAME, or None.
    """
    listed = api(key, "GET", "/ai/assistants")
    for a in listed.get("data", []):
        if a.get("name") == NAME:
            return a
    return None


def apply(key: str, query_url: str):
    spec = {
        "name": NAME,
        "description": "Answers questions about telemnyx devices from the public query API.",
        "instructions": INSTRUCTIONS,
        "greeting": GREETING,
        "tools": tools(query_url),
        "telephony_settings": {"supports_unauthenticated_web_calls": True},
        # messaging creates the assistant's messaging profile. US replies by SMS also need 10DLC
        # registration (README §6).
        "enabled_features": ["telephony", "messaging"],
    }
    existing = find(key)
    if existing:
        result = api(key, "POST", f"/ai/assistants/{existing['id']}", spec)
        print(f"Updated {NAME}: {result.get('id', existing['id'])}")
    else:
        result = api(key, "POST", "/ai/assistants", spec)
        print(f"Created {NAME}: {result.get('id')}")
    show(key)


def show(key: str):
    found = find(key)
    if not found:
        sys.exit(f"No assistant named {NAME!r}. Run: python3 tools/assistant.py apply")
    a = api(key, "GET", f"/ai/assistants/{found['id']}")  # the list leaves out the tools
    telephony = a.get("telephony_settings") or {}
    print(f"id: {a['id']}")
    print(f"model: {a.get('model')}")
    print(f"tools: {[t.get('webhook', {}).get('name') for t in a.get('tools', [])]}")
    print(f"TeXML app for a phone number: {telephony.get('default_texml_app_id')}")
    messaging = a.get("messaging_settings") or {}
    print(f"messaging profile for a number: {messaging.get('default_messaging_profile_id')}")


def chat(key: str, question: str):
    a = find(key)
    if not a:
        sys.exit(f"No assistant named {NAME!r}. Run: python3 tools/assistant.py apply")
    conversation = api(key, "POST", "/ai/conversations", {"name": "telemnyx chat test"})
    conversation_id = (conversation.get("data") or conversation).get("id")
    reply = api(
        key,
        "POST",
        f"/ai/assistants/{a['id']}/chat",
        {"content": question, "conversation_id": conversation_id},
    )
    answer = reply.get("content")
    if not answer:
        # the reply can come back before a tool call finishes: take the newest assistant message
        # with text from the conversation instead.
        messages = api(key, "GET", f"/ai/conversations/{conversation_id}/messages")
        for msg in messages.get("data") or []:
            if msg.get("role") == "assistant" and msg.get("text"):
                answer = msg["text"]
                break
    print(answer or "(no answer)")


def main():
    parser = argparse.ArgumentParser(description="The telemnyx AI Assistant (Telnyx).")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("apply", help="Create the assistant, or update it to match this file.")
    sub.add_parser("show", help="Print its id, model, tools and TeXML app.")
    ask = sub.add_parser("chat", help="Ask one question by text.")
    ask.add_argument("question")
    args = parser.parse_args()

    env = read_env(ENV_PATH)
    key = require(env, "TELNYX_API_KEY")
    query_url = env.get("QUERY_URL") or DEFAULT_QUERY_URL

    if args.command == "apply":
        apply(key, query_url.rstrip("/"))
    elif args.command == "show":
        show(key)
    else:
        chat(key, args.question)


if __name__ == "__main__":
    main()
