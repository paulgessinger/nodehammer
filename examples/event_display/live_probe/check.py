"""Run a real C++ producer and viewer server with a headless control client."""

import argparse
import json
import os
import queue
import signal
import subprocess
import tempfile
import threading
from http.client import HTTPConnection
from pathlib import Path
from urllib.parse import urlsplit


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def request(port, path, headers=None):
    connection = HTTPConnection("127.0.0.1", port, timeout=8)
    try:
        connection.request(
            "GET" if path == "/wait-event" else "POST",
            path,
            headers={"X-NH-Viewer": "probe", **(headers or {})},
        )
        reply = connection.getresponse()
        data = reply.read()
        require(reply.status in (200, 204), f"{path} returned {reply.status}: {data[:200]}")
        return reply.headers, data
    finally:
        connection.close()


def exercise(args, port, steps, monitor=False, replay=False):
    final_action = steps[-1][1]
    failure = {"failed": "HTTP 422", "cancelled": "HTTP 503"}.get(final_action)
    with tempfile.TemporaryDirectory() as folder:
        recording = Path(folder) / "probe.nhe"
        command = [args.probe, "--port", str(port), "--record", recording]
        if replay:
            source = Path(folder) / "source.nhe"
            subprocess.run(
                [args.probe, "--record", source, "--events", str(len(steps))],
                check=True, stdout=subprocess.PIPE, timeout=10,
            )
            command += ["--input", source]
        if monitor:
            command += ["--monitor-ms", "0", "--events", "12"]
        received = {}
        with subprocess.Popen(command, stdout=subprocess.PIPE, text=True) as client:
            try:
                # Pin the first sample until the entire burst has been admitted.
                # Only one successor should survive, even when /end starts the drain.
                if monitor:
                    client.wait(timeout=10)
                for sequence, action in steps:
                    headers, data = request(port, "/wait-event")
                    require(headers.get("X-NH-Sequence") == str(sequence), str(headers))
                    require(headers.get("X-NH-Format") == "nhe", "Expected an NHE record")
                    require((headers.get("X-NH-Monitor") == "1") == monitor, str(headers))
                    require(data.startswith(b"NHE1"), "Missing NHE magic")
                    received[sequence] = data
                    tags = {k: headers[k] for k in ("X-NH-Session", "X-NH-Sequence", "X-NH-Request")}
                    if action == "failed":
                        request(port, "/presented", {**tags, "X-NH-Action": "failed"})
                        continue
                    request(port, "/presented", tags)
                    if not monitor:
                        # Presentation alone must leave this step waiting for a decision.
                        again, same_data = request(port, "/wait-event")
                        require(again.get("X-NH-Request") == tags["X-NH-Request"], "Step changed")
                        require(same_data == data and client.poll() is None, "Producer advanced")
                    request(port, "/advance", {**tags, "X-NH-Action": action})
                stdout, _ = client.communicate(timeout=10)
                require(client.returncode == (1 if failure else 0), stdout)
                if final_action in ("next", "failed"):
                    headers, _ = request(port, "/wait-event")
                    require(headers.get("X-NH-Ended") == tags["X-NH-Session"], "Missing /end")
            finally:
                if client.poll() is None:
                    client.kill()

        rows = [json.loads(line) for line in stdout.splitlines()]
        expected = [(i, "accepted") for i in range(1, 13)] if monitor else steps
        statuses = [(row["sequence"], row["status"]) for row in rows]
        trace = [pair for i, status in expected for pair in ((i, "sending"), (i, status))]
        if failure:
            trace[-1] = (expected[-1][0], "error")
            require(failure in rows[-1]["message"], stdout)
        else:
            trace.append((expected[-1][0], "finished"))
        require(statuses == trace, stdout)
        require(all(row["key"] == f"42/{row['sequence']}" for row in rows), stdout)
        elapsed = [row["elapsed_ms"] for row in rows]
        require(elapsed == sorted(elapsed), stdout)
        result = subprocess.check_output(
            [args.cli, "events", "list", "-i", recording], text=True, timeout=10
        )
        entries = json.loads(result)["events"]
        require([entry["key"] for entry in entries] == [f"42/{i}" for i, _ in expected], result)
        with recording.open("rb") as stream:
            for sequence, data in received.items():
                entry = entries[sequence - 1]
                stream.seek(entry["offset"])
                require(stream.read(entry["length"]) == data, f"Record {sequence} differs")
        if replay:
            require(source.read_bytes() == recording.read_bytes(), "Replay changed the recording")
        print(f"Verified {len(entries)} records, received {steps}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("probe", type=Path)
    parser.add_argument("cli", type=Path)
    parser.add_argument("--web-assets", type=Path)
    args = parser.parse_args()
    command = [args.cli, "viewer", "serve", "--live-events", "--no-browser", "--port", "0"]
    if args.web_assets:
        command += ["--web-assets", args.web_assets]
    with subprocess.Popen(command, stdout=subprocess.PIPE, text=True) as server:
        try:
            lines = queue.Queue()
            threading.Thread(target=lambda: lines.put(server.stdout.readline()), daemon=True).start()
            port = urlsplit(lines.get(timeout=15).strip()).port
            require(port, "viewer serve did not print a URL")
            exercise(args, port, [(1, "next"), (2, "next"), (3, "next")])
            exercise(args, port, [(1, "next"), (2, "next")], replay=True)
            exercise(args, port, [(1, "next"), (2, "stop")])
            exercise(args, port, [(1, "next"), (2, "failed")])
            exercise(args, port, [(1, "next"), (12, "next")], monitor=True)
            exercise(args, port, [(1, "cancelled")])
        finally:
            if server.poll() is None:
                if os.name == "nt":
                    server.terminate()
                else:
                    server.send_signal(signal.SIGINT)
                try:
                    server.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    server.kill()


if __name__ == "__main__":
    main()
