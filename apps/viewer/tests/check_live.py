"""Use the installed client and a separate host process with a real evidence index."""

import argparse
import json
from pathlib import Path
import subprocess
import sys


def check(condition, reason):
    if not condition:
        raise ValueError(reason)


def cli(client, *args, code=0):
    proc = subprocess.run([sys.executable, "-B", "-I", "-S", client, "--json", *args],
                          capture_output=True, timeout=8)
    check(proc.returncode == code, (args, proc.returncode, proc.stdout, proc.stderr))
    reply = json.loads(proc.stdout)
    check(reply["schema"] == "origo.viewer-live/1", reply)
    return reply


def check_snapshot_reply(live):
    row = dict(key="9", id="11", kind="export", timeoutMs=2000, phase="complete",
               decision="granted", freezeId="7", operation="123", submission="456", point="567",
               sequence="32", cutoff="1234", directory="origo-live-123-11")

    def verify(**changes):
        live.check_job(dict(restricted=False, run="123", job={**row, **changes}), "export 9 2000 7")

    verify()
    for changes in (dict(directory="../other"), dict(directory="origo-live-123-12"),
                    dict(freezeId="8"), dict(cutoff="0"), dict(phase="writing"),
                    dict(decision="failed"), dict(kind="freeze"), dict(point="")):
        try:
            verify(**changes)
        except (KeyError, ValueError):
            continue
        raise ValueError(f"accepted an inconsistent export reply {changes}")


def run(host, client):
    sys.path.insert(0, str(client.parent))
    import live
    import _winapi as win

    check_snapshot_reply(live)
    child = subprocess.Popen([host, "--serve"], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, text=True)
    try:
        def action(message):
            print(message, file=child.stdin, flush=True)
            answer = child.stdout.readline().strip()
            check(answer, message)
            return answer

        endpoint = child.stdout.readline().strip()
        found = cli(client, "list")
        check([s["endpoint"] for s in found["sessions"]].count(endpoint) == 1, found)
        status = cli(client, "status", endpoint)
        check(status["backend"] == "vulkan" and int(status["run"]) == (1 << 60) + 1 and
              status["operations"] == ["status", "latest", "show", "shared"], status)
        check(cli(client, "shared", endpoint, code=5)["status"] == "not-found",
              "private navigation leaked before sharing")
        for command in (("observe", "1", "250", "65536"), ("job", "1"), ("cancel", "1", "1"),
                        ("freeze", "1", "250", "1", "3"), ("export", "2", "250", "1")):
            reply = cli(client, command[0], endpoint, *command[1:], code=3)
            check(reply["status"] == "denied" and "job" not in reply, reply)
        check(cli(client, "observe", endpoint, "01", "200", "100", code=2)["status"] == "invalid",
              "client accepted a noncanonical key")
        # The data client must not have the generic write right, which includes
        # creating another pipe instance. Verify the real ACL, not a policy flag.
        path = live.ROOT + endpoint
        win.WaitNamedPipe(path, live.TIMEOUT_MS)
        try:
            broad = win.CreateFile(path, win.GENERIC_WRITE, 0, 0, win.OPEN_EXISTING, 0, 0)
        except PermissionError:
            pass
        else:
            win.CloseHandle(broad)
            raise ValueError("Pipe granted generic write access")
        latest = cli(client, "latest", endpoint)
        check(latest["evidence"]["primary"]["submission"] == 3, latest)
        check(cli(client, "show", endpoint, "1", "3") == latest, "wrong lookup")
        check(cli(client, "show", endpoint, "1", "4", code=6)["status"] == "mismatch",
              "wrong submission matched")
        # Bind protocol version, PID, backend, session, Run and device generation.
        for field in range(2, len(endpoint.split("."))):
            wrong = endpoint.split(".")
            wrong[field] += "1"
            reply = live.exchange(endpoint, (".".join(wrong) + " latest").encode("ascii"))
            check(reply == {"schema": "origo.viewer-live/1", "status": "stale"}, reply)
        for suffix in (b" shared 1", b" share 1 3", b" open-report", b" export",
                       b" export 1 250 3 ../out", b" freeze 2 250 1 0",
                       b" latest\x00", b" edit", b" show 01 3", b" start"):
            denied = live.exchange(endpoint, endpoint.encode("ascii") + suffix)
            check(denied["status"] == "invalid" and "evidence" not in denied, denied)
        try:
            live.exchange(endpoint, b"x" * 257)
        except (OSError, ValueError):
            pass
        else:
            raise ValueError("Oversized request received a response")
        action("lock")
        check(cli(client, "status", endpoint)["operations"] == ["status"], "wrong lock")
        check(cli(client, "shared", endpoint, code=3)["status"] == "restricted",
              "measurement exposed a shared reference")
        locked = cli(client, "show", endpoint, "1", "3", code=3)
        check(locked["status"] == "restricted" and "evidence" not in locked, locked)
        action("unlock")
        check(cli(client, "latest", endpoint) == latest, "lock changed live evidence")
        # A silent peer cannot block the producer. The next client can use the same endpoint.
        silent = live.connect(endpoint)
        try:
            action("rotate")
            check(cli(client, "show", endpoint, "1", "3", code=4)["status"] == "expired",
                  "missed eviction")
        finally:
            win.CloseHandle(silent)
        check(cli(client, "show", endpoint, "2", "4", code=5)["status"] == "not-found",
              "claimed a sparse operation existed")
        check(cli(client, "latest", endpoint)["evidence"]["operation"] == 9, "stale cache")
        restarted = action("restart")
        check(restarted != endpoint and live.query(restarted, "status")["run"] == status["run"],
              "restart reused the session or changed the run")
        check(live.exchange(restarted, (endpoint + " latest").encode())["status"] == "stale",
              "restarted service accepted old identity")
        cli(client, "status", endpoint, code=1)
        replacement = action("reenter")
        new = live.query(replacement, "status")
        check(new["run"] != status["run"] and new["deviceGeneration"] != status["deviceGeneration"],
              "re-entry kept old Run or device generation")
        check(live.exchange(replacement, (restarted + " latest").encode())["status"] == "stale",
              "old endpoint jumped to new Run")
        idle = live.connect(replacement)
        try:
            action("revoke")
            cli(client, "latest", replacement, code=1)
            print("exit", file=child.stdin, flush=True)
            check(child.wait(timeout=3) == 0, "shutdown blocked on silent client")
        finally:
            win.CloseHandle(idle)
        print("Live pipe: identity, access, rotation, timeout, restart and shutdown passed")
    finally:
        if child.poll() is None:
            child.kill()
            child.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", type=Path)
    parser.add_argument("client", type=Path)
    args = parser.parse_args()
    run(args.host.resolve(), args.client.resolve())
