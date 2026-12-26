"""Step through two synthetic events or a JSON event map in a running viewer.

    python3 examples/event_display/producer.py 8080
    python3 examples/event_display/producer.py 8080 events.json --format edm4hep
"""

import argparse
import http.client
import json
import math
import sys
import time
import uuid
from contextlib import suppress
from pathlib import Path


class RejectedEvent(ValueError):
    """The viewer has definitely not accepted this step."""


def demo_events():
    """Two collisions with different tracks and measurements in the same layers."""
    for event, bend in enumerate((1, -1), start=1):
        tracks = []
        hits = []
        for i in range(7):
            phi = 2 * math.pi * i / 7
            points = []
            for j in range(61):
                radius = 3 * j
                angle = phi + bend * radius / 240
                points.append(
                    [
                        radius * math.cos(angle),
                        radius * math.sin(angle),
                        radius * (i - 3) / 4,
                    ]
                )
            tracks.append({"pos": points, "charge": bend})
            hits.extend(points[10::10])
        yield f"demo/{event}", {"Tracks": {"Fitted": tracks}, "Hits": {"Tracker": hits}}


def show_and_wait(port, session, sequence, event_format, key, event, *, monitor=False):
    headers = {
        "Content-Type": "application/json",
        "X-NH-Session": session,
        "X-NH-Sequence": str(sequence),
        "X-NH-Format": event_format,
    }
    # Keep the original JSON event key. Multiple reconstruction steps can
    # inspect that same key, each with a fresh sequence number.
    try:
        body = json.dumps({key: event}, allow_nan=False, separators=(",", ":")).encode()
    except (TypeError, ValueError) as exc:
        raise RejectedEvent(str(exc)) from exc
    if len(body) > 32 * 1024 * 1024:
        raise RejectedEvent(f"Event {key!r} exceeds the 32 MiB JSON limit ({len(body)} bytes)")
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=None)
    try:
        connection.request("POST", "/publish" if monitor else "/event", body, headers)
        response = connection.getresponse()
        data = response.read()
        if monitor and response.status == 202:
            return "published"
        if response.status == 422:
            raise RejectedEvent(f"HTTP 422 {response.reason} {data.decode(errors='replace')}")
        if response.status != 200:
            raise RuntimeError(f"HTTP {response.status} {response.reason} {data.decode()}")
        action = json.loads(data).get("action")
        if action != "stop" and (monitor or action != "next"):
            raise RuntimeError(f"Unexpected viewer response {data!r}")
        return action
    finally:
        connection.close()


def finish(port, session, sequence, *, monitor=False):
    headers = {"X-NH-Session": session, "X-NH-Sequence": str(sequence)}
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    try:
        connection.request("POST", "/end", headers=headers)
        response = connection.getresponse()
        if response.status != 204 and not (monitor and response.status == 202):
            raise RuntimeError(f"HTTP {response.status} {response.reason} {response.read().decode()}")
    finally:
        connection.close()


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("port", type=int, help="Local event listener port")
    parser.add_argument("file", type=Path, nargs="?", help="JSON file keyed by event name")
    parser.add_argument("--format", choices=("phoenix", "edm4hep"), default="phoenix")
    parser.add_argument("--monitor", action="store_true", help="Publish without waiting. The viewer follows the latest event.")
    parser.add_argument("--interval", type=float, default=0.1, help="Seconds between monitoring samples")
    parser.add_argument("--repeat", type=int, default=1, help="Number of passes for monitoring")
    args = parser.parse_args()
    if args.repeat < 1 or not math.isfinite(args.interval) or args.interval < 0:
        parser.error("Expected positive repeat count and non-negative interval")
    if args.repeat != 1 and not args.monitor:
        parser.error("--repeat requires --monitor")
    if not 1 <= args.port <= 65535:
        parser.error("port must be in the range 1 to 65535")
    if args.file:
        data = json.loads(args.file.read_bytes())
        if not isinstance(data, dict) or not data:
            parser.error("expected a nonempty JSON event map")
        events = data.items()
    elif args.format == "phoenix":
        events = demo_events()
    else:
        parser.error("supply a JSON file for EDM4hep")

    session = uuid.uuid4().hex
    if args.monitor:
        samples = list(events)
        sequence = 0
        for _ in range(args.repeat):
            for key, event in samples:
                if sequence:
                    time.sleep(args.interval)
                sequence += 1
                action = show_and_wait(
                    args.port, session, sequence, args.format, key, event, monitor=True
                )
                if action == "stop":
                    print("Stopped by viewer.")
                    return
        finish(args.port, session, sequence, monitor=True)
        print(f"Published {sequence} events.")
        return
    for sequence, (key, event) in enumerate(events, start=1):
        print(f"Sending {key} (step {sequence}). Choose Next or Stop in the viewer.", flush=True)
        try:
            action = show_and_wait(args.port, session, sequence, args.format, key, event)
        except RejectedEvent:
            # Only a definite rejection leaves the previous Next open. Keep
            # the original diagnostic even if the viewer has since closed.
            if sequence > 1:
                with suppress(OSError, ValueError, RuntimeError, http.client.HTTPException):
                    finish(args.port, session, sequence - 1)
            raise
        if action == "stop":
            print("Stopped by viewer.")
            return
    finish(args.port, session, sequence)
    print("All events shown.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, http.client.HTTPException) as exc:
        sys.exit(f"Producer failed. {exc}")
