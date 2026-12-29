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
from time import monotonic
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


def wait_event(port, client=None, *, ended=None):
    # A quiet five-second long poll can return an empty 204 or repeat the
    # previous session's end while the new producer is still starting.
    deadline = monotonic() + 30
    while monotonic() < deadline:
        headers, data = request(port, "/wait-event")
        if headers.get("X-NH-Sequence") or (ended and headers.get("X-NH-Ended") == ended):
            return headers, data
        if client is not None:
            require(client.poll() is None, f"Producer exited early with {client.returncode}")
    raise TimeoutError(f"Timed out waiting for {'end of ' + ended if ended else 'an event'}")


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
                    client.wait(timeout=30)
                for sequence, action in steps:
                    headers, data = wait_event(port, None if monitor else client)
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
                        again, same_data = wait_event(port, client)
                        require(again.get("X-NH-Request") == tags["X-NH-Request"], "Step changed")
                        require(same_data == data and client.poll() is None, "Producer advanced")
                    request(port, "/advance", {**tags, "X-NH-Action": action})
                stdout, _ = client.communicate(timeout=10)
                require(client.returncode == (1 if failure else 0), stdout)
                if final_action in ("next", "failed"):
                    headers, _ = wait_event(port, ended=tags["X-NH-Session"])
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


def check_monitor_input_error(args, port):
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / "corrupt.nhe"
        subprocess.run(
            [args.probe, "--record", source, "--events", "2"],
            check=True, stdout=subprocess.PIPE, timeout=10,
        )
        index = subprocess.check_output([args.cli, "events", "list", "-i", source], timeout=10)
        # Leave the index intact so that the first event is admitted before
        # the producer detects the corrupted second record.
        with source.open("r+b") as stream:
            offset = json.loads(index)["events"][1]["offset"] + 32
            stream.seek(offset)
            byte = stream.read(1)[0]
            stream.seek(offset)
            stream.write(bytes([byte ^ 1]))
        result = subprocess.run(
            [args.probe, "--port", str(port), "--monitor-ms", "0", "--input", source],
            stdout=subprocess.PIPE, text=True, timeout=30,
        )
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        require(result.returncode == 1, result.stdout)
        require([row["status"] for row in rows] == ["sending", "accepted", "error"], result.stdout)
        headers, _ = wait_event(port)
        tags = {k: headers[k] for k in ("X-NH-Session", "X-NH-Sequence", "X-NH-Request")}
        require(tags["X-NH-Sequence"] == "1", str(headers))
        request(port, "/presented", tags)
        request(port, "/advance", {**tags, "X-NH-Action": "next"})
        headers, _ = wait_event(port, ended=tags["X-NH-Session"])
        require(headers.get("X-NH-Ended") == tags["X-NH-Session"], "Failed monitor kept session")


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
            check_monitor_input_error(args, port)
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
