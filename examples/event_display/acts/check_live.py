"""Exercise the ACTS writer's blocking loopback protocol and indexed replay."""

import argparse
import json
import select
import struct
import subprocess
import tempfile
import time
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def exercise(fixture, checker, *actions, fail=False):
    pending = list(actions)
    posts = []
    session = None

    class Viewer(BaseHTTPRequestHandler):
        timeout = 3

        def do_POST(self):
            nonlocal session
            check(pending, f"Unexpected {self.path} after {actions[-1]}")
            action = pending.pop(0)
            end = action == "end"
            check(self.path == ("/end" if end else "/event"), f"Unexpected {self.path}")
            if session is None:
                session = self.headers.get("X-NH-Session")
            check(session and session == self.headers.get("X-NH-Session"), "Session changed")
            sequence = len(posts) - actions.count("reject") if end else len(posts) + 1
            check(self.headers.get("X-NH-Sequence") == str(sequence), "Bad sequence")

            length = int(self.headers.get("Content-Length", 0))
            if end:
                check(length == 0, "Expected empty /end")
                self.send_response(204)
                self.end_headers()
                return

            check(self.headers.get("X-NH-Format") == "nhe", "Expected NHE format")
            check(self.headers.get_content_type() == "application/x-nhe", "Bad media type")
            check(28 < length <= 32 << 20, "Bad event length")
            body = self.rfile.read(length)
            check(len(body) == length and body[:4] == b"NHE1", "Incomplete NHE record")
            check(body[5] == 2, "Expected NHF2 payload format")
            check(28 + struct.unpack_from("<Q", body, 8)[0] == length, "Bad record boundary")
            posts.append(body)
            if sequence == 1:
                # The handler is synchronous. Watch the listen socket too so a
                # second request cannot hide in the accept queue before Next.
                ready, _, _ = select.select([self.server, self.connection], [], [], 0.25)
                check(not ready and job.poll() is None, "Writer advanced or closed before Next")
            if action == "disconnect":
                self.close_connection = True
                return

            if action == "reject":
                self.send_error(422, "Test rejection")
                return

            reply = json.dumps({"action": action}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(reply)))
            self.end_headers()
            self.wfile.write(reply)

    with tempfile.TemporaryDirectory() as folder, HTTPServer(("127.0.0.1", 0), Viewer) as server:
        server.socket.settimeout(3)
        path = Path(folder) / "fixture.nhe"
        command = [fixture, path, str(server.server_port)]
        if fail:
            command.append("--fail-after-next")
        job = subprocess.Popen(command, cwd=folder)
        try:
            deadline = time.monotonic() + 12
            while job.poll() is None:
                if time.monotonic() >= deadline:
                    raise TimeoutError(f"ACTS fixture stalled during {actions}, pending {pending}")
                if select.select([server], [], [], 0.1)[0]:
                    # Dispatch directly so handler exceptions reach the test.
                    connection, address = server.get_request()
                    with connection:
                        server.finish_request(connection, address)
            check(job.returncode == (1 if fail else 0), f"ACTS fixture exited with {job.returncode}")
            check(not pending, f"Missing requests for {pending}")
            check(not select.select([server], [], [], 0)[0], "Unexpected queued request at exit")
        finally:
            if job.poll() is None:
                job.kill()
                job.wait(timeout=3)

        # The checker validates all three indexed events, including any events
        # reconstructed after Stop or disconnect. Records are contiguous from byte 0.
        if not fail:
            subprocess.run([checker, path], check=True, timeout=5)
        check(path.read_bytes().startswith(b"".join(posts)), "Live and recorded bytes differ")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fixture", type=Path)
    parser.add_argument("checker", type=Path)
    args = parser.parse_args()
    for scenario in (
        ("next", "stop"),
        ("next", "next", "next", "end"),
        ("next", "disconnect"),
        ("next", "reject", "end"),
    ):
        exercise(args.fixture.resolve(), args.checker.resolve(), *scenario)
    exercise(args.fixture.resolve(), args.checker.resolve(), "next", "end", fail=True)
