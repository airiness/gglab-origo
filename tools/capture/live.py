"""Query an explicitly shared Viewer without starting or controlling the host."""

import argparse
import ctypes
from ctypes import wintypes
import json
import os
import re
import sys

if sys.platform == "win32":
    import _winapi as win


ROOT = "\\\\.\\pipe\\"
SCHEMA = "origo.viewer-live/1"
ENDPOINT = re.compile(
    r"origo\.viewer\.v1\.(?P<pid>[1-9][0-9]{0,9})\.(?P<backend>vulkan|d3d12)\."
    r"(?P<session>[a-f0-9]{32})\.(?P<run>[1-9][0-9]{0,19})\.(?P<generation>[1-9][0-9]{0,19})"
)
MAX_ID = (1 << 64) - 1
MAX_RESPONSE = 4096
MAX_CANDIDATES = 16
TIMEOUT_MS = 1500
# Request only data writes, never permission to create another pipe instance.
FILE_WRITE_DATA = 2
SECURITY_SQOS_PRESENT = 0x100000
SECURITY_IDENTIFICATION = 0x10000
EXIT = {"ok": 0, "unavailable": 1, "invalid": 2, "denied": 3, "restricted": 3, "expired": 4,
        "not-found": 5, "mismatch": 6, "stale": 6}


def registration(endpoint):
    match = ENDPOINT.fullmatch(endpoint)
    if not match or any(int(match[k]) > MAX_ID for k in ("run", "generation")):
        raise ValueError("Invalid Viewer endpoint")
    return match


def check_server(handle, expected):
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    pid = wintypes.ULONG()
    server = wintypes.ULONG()
    local = wintypes.DWORD()
    pipe = wintypes.HANDLE(handle)
    if not (kernel.GetNamedPipeServerProcessId(pipe, ctypes.byref(pid))
            and kernel.GetNamedPipeServerSessionId(pipe, ctypes.byref(server))
            and kernel.ProcessIdToSessionId(os.getpid(), ctypes.byref(local))):
        raise ctypes.WinError(ctypes.get_last_error())
    if pid.value != int(expected["pid"]) or server.value != local.value:
        raise ValueError("Wrong Viewer process or Windows session")


def connect(endpoint):
    expected = registration(endpoint)
    path = ROOT + endpoint
    win.WaitNamedPipe(path, TIMEOUT_MS)
    flags = win.FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION
    handle = win.CreateFile(path, win.GENERIC_READ | FILE_WRITE_DATA, 0, 0,
                            win.OPEN_EXISTING, flags, 0)
    try:
        check_server(handle, expected)
        # The entire response fits one local write. Keep the default byte reader
        # so the client never needs generic write access to change pipe modes.
        return handle
    except BaseException:
        win.CloseHandle(handle)
        raise


def complete(transfer):
    operation, error = transfer
    if error == win.ERROR_IO_PENDING:
        if win.WaitForSingleObject(operation.event, TIMEOUT_MS) != win.WAIT_OBJECT_0:
            operation.cancel()
            operation.GetOverlappedResult(True)
            raise TimeoutError("Viewer did not respond")
    count, error = operation.GetOverlappedResult(True)
    if error:
        raise ctypes.WinError(error)
    return operation, count


def exchange(endpoint, message):
    handle = connect(endpoint)
    try:
        _, count = complete(win.WriteFile(handle, message, overlapped=True))
        if count != len(message):
            raise OSError("Incomplete request")
        response, _ = complete(win.ReadFile(handle, MAX_RESPONSE, overlapped=True))
        return json.loads(response.getbuffer())
    finally:
        win.CloseHandle(handle)


def query(endpoint, command):
    expected = registration(endpoint)
    reply = exchange(endpoint, (endpoint + " " + command).encode("ascii"))
    if not isinstance(reply, dict) or reply.get("schema") != SCHEMA:
        raise ValueError("Wrong live response schema")
    if reply.get("status") == "stale":
        return reply
    if (reply.get("endpoint") != endpoint or reply.get("application") != "viewer"
            or reply.get("backend") != expected["backend"] or reply.get("run") != expected["run"]
            or reply.get("deviceGeneration") != expected["generation"]
            or type(reply.get("restricted")) is not bool or reply.get("status") not in EXIT):
        raise ValueError("Wrong live response identity")
    if reply["status"] == "ok":
        if command == "status":
            allowed = ["status"] if reply["restricted"] else ["status", "latest", "show"]
            if reply.get("operations") != allowed:
                raise ValueError("Wrong live capability set")
        else:
            row = reply["evidence"]
            selection = f"show {row['operation']} {row['primary']['submission']}"
            if (reply["restricted"] or row["run"] != int(expected["run"])
                    or command not in ("latest", selection)):
                raise ValueError("Wrong live submission")
    return reply


def discover():
    # Registration is only a hint. Verify each endpoint independently and never auto-select.
    candidates = []
    with os.scandir(ROOT) as entries:
        for entry in entries:
            if ENDPOINT.fullmatch(entry.name):
                if len(candidates) == MAX_CANDIDATES:
                    raise ValueError("Too many endpoints; specify a Viewer explicitly")
                candidates.append(entry.name)
    sessions = []
    unavailable = 0
    for endpoint in sorted(candidates):
        try:
            reply = query(endpoint, "status")
            if reply["status"] != "ok":
                raise ValueError("Unavailable session")
            sessions.append(reply)
        except (OSError, ValueError, TypeError, KeyError, RecursionError):
            unavailable += 1
    return dict(schema=SCHEMA, status="ok", sessions=sessions, unavailable=unavailable)


def human(reply):
    if "sessions" in reply:
        return "\n".join([f"{len(reply['sessions'])} Viewer(s), {reply['unavailable']} unavailable",
                          *(human(row) for row in reply["sessions"])])
    if reply["status"] != "ok":
        return f"{reply['status']}: {reply.get('error', 'no submission returned')}"
    if "operations" in reply:
        return reply["endpoint"] + "  " + ", ".join(reply["operations"])
    row = reply["evidence"]
    return (f"Run {reply['run']}  operation {row['operation']}  "
            f"submission {row['primary']['submission']}  scene sequence {row['sequence']}\n"
            f"Work {row['work']}  presentation {row['presentation']}  cutoff {reply['cutoff']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="write the versioned machine response")
    actions = parser.add_subparsers(dest="action", required=True)
    actions.add_parser("list")
    for name in ("status", "latest", "show"):
        action = actions.add_parser(name)
        action.add_argument("endpoint")
        if name == "show":
            action.add_argument("operation")
            action.add_argument("submission")
    args = parser.parse_args()
    try:
        if sys.platform != "win32":
            raise OSError("Live capture requires Windows")
        if args.action == "list":
            reply = discover()
        else:
            cmd = args.action
            if cmd == "show":
                for value in (args.operation, args.submission):
                    if not re.fullmatch("[1-9][0-9]{0,19}", value) or int(value) > MAX_ID:
                        raise ValueError("Expected a positive 64-bit ID")
                cmd += f" {args.operation} {args.submission}"
            reply = query(args.endpoint, cmd)
        text = json.dumps(reply) if args.json else human(reply)
        code = EXIT[reply["status"]]
    except (OSError, ValueError, TypeError, KeyError, RecursionError) as error:
        if isinstance(error, PermissionError):
            status = "denied"
        else:
            status = "unavailable" if isinstance(error, OSError) else "invalid"
        reply = dict(schema=SCHEMA, status=status, error=str(error))
        text = json.dumps(reply) if args.json else human(reply)
        code = EXIT[status]
    print(text)
    return code


if __name__ == "__main__":
    sys.exit(main())
