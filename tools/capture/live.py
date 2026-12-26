"""Inspect a shared Viewer and request authorized observations, freezes and exports."""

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
        "not-found": 5, "mismatch": 6, "stale": 6, "conflict": 7, "busy": 8}
ARGUMENTS = {"status": (), "latest": (), "show": ("operation", "submission"), "shared": (),
             "observe": ("key", "timeout_ms", "byte_limit"), "job": ("key",),
             "freeze": ("key", "timeout_ms", "operation", "submission"),
             "export": ("key", "timeout_ms", "freeze_id"), "cancel": ("key", "job_id")}
JOBS = ("observe", "freeze", "export", "job", "cancel")


def positive(value):
    return isinstance(value, str) and re.fullmatch("[1-9][0-9]{0,19}", value) and int(value) <= MAX_ID


def check_shared(reply):
    ref = reply["selection"]
    key = ref["primary"]
    pub = ref["publication"]
    output = ref["output"]
    section = ref["section"]
    fields = {"run", "operation", "graph", "submission", "point"}
    if (reply["restricted"] or ref["schema"] != "origo.selection/1"
            or not positive(ref["revision"]) or not positive(reply["cutoff"])
            or not (reply["evictedThrough"] == "0" or positive(reply["evictedThrough"]))
            or key["run"] != reply["run"] or set(key) != fields or not all(map(positive, key.values()))
            or not positive(pub["scene"]) or not positive(pub["sequence"])
            or not (pub["revision"] == "0" or positive(pub["revision"]))
            or ref["focus"] not in ("primary", "output") or ref["focus"] == "output" and not output
            or output is not None and (set(output) != fields or not all(map(positive, output.values()))
                                       or any(output[k] != key[k] for k in ("run", "operation")))):
        raise ValueError("Invalid shared selection")
    if section is not None:
        for obj in (section["instance"], section["geometry"]):
            if (set(obj) != {"slot", "generation"} or not obj["generation"]
                    or not all(type(v) is int and 0 <= v < 2**32
                               for v in (obj["slot"], obj["generation"], section["section"]))):
                raise ValueError("Invalid shared section")
    expired = int(key["operation"]) <= int(reply["evictedThrough"])
    if reply["coverage"] != ("expired" if expired else "live"):
        raise ValueError("Invalid shared coverage")


def check_job(reply, command):
    verb, key, *params = command.split()
    row = reply["job"]
    kind = row.get("kind", "observe")
    if (reply["restricted"] or row["key"] != key or not positive(row["id"])
            or type(row["timeoutMs"]) is not int or not 1 <= row["timeoutMs"] <= 60000
            or kind not in ("observe", "freeze", "export")
            or verb not in (kind, "job", "cancel")
            or row["phase"] not in ("queued", "waiting", "recording", "submitted", "writing", "complete",
                                    "expired", "cancelled", "rejected", "failed")
            or (verb == "cancel" and params != [row["id"]])
            or (verb == "observe" and params != [str(row["timeoutMs"]), row["byteLimit"]])):
        raise ValueError("Wrong live job")
    if row["phase"] == "complete" and row["decision"] != "granted":
        raise ValueError("Inconsistent job completion")
    if row["phase"] in ("submitted", "writing", "complete") and not all(
            positive(row[k]) for k in ("operation", "submission", "point")):
        raise ValueError("Missing live job submission")
    if kind == "observe":
        if row["phase"] == "writing" or "directory" in row or not positive(row["byteLimit"]):
            raise ValueError("Unexpected observation output")
        return
    if (not positive(row["freezeId"]) or row["phase"] in ("waiting", "recording", "submitted")
            or (kind == "freeze" and (row["freezeId"] != row["id"] or row["phase"] == "writing"
                                      or not positive(row["targetOperation"])
                                      or not positive(row["targetSubmission"])))
            or (verb == "freeze" and params != [str(row["timeoutMs"]), row["targetOperation"],
                                                row["targetSubmission"]])
            or (verb == "export" and params != [str(row["timeoutMs"]), row["freezeId"]])):
        raise ValueError("Wrong live snapshot request")
    if row["phase"] in ("writing", "complete"):
        if (not positive(row["cutoff"]) or not positive(row["sequence"])
                or (kind == "freeze" and (row["operation"] != row["targetOperation"]
                                         or row["submission"] != row["targetSubmission"]))):
            raise ValueError("Wrong frozen submission")
    published = kind == "export" and row["phase"] == "complete"
    if (("directory" in row) != published
            or (published and row["directory"] != f"origo-live-{reply['run']}-{row['id']}")):
        raise ValueError("Wrong live export directory")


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
            operations = reply["operations"]
            if not reply["restricted"] and "shared" in operations:
                allowed.append("shared")
            if not reply["restricted"] and operations != allowed:
                if "observe" in operations:
                    allowed.append("observe")
                if "freeze" in operations:
                    allowed.extend(["freeze", "export"])
                    if not all(type(reply[k]) is int and reply[k] > 0
                               for k in ("snapshotSlots", "exportAttempts")):
                        raise ValueError("Missing live snapshot limits")
                if "observe" not in operations and "freeze" not in operations:
                    raise ValueError("Missing live job capability")
                allowed.extend(["job", "cancel"])
                if not all(type(reply[k]) is int and reply[k] > 0
                           for k in ("maxTimeoutMs", "retentionMs", "jobSlots")):
                    raise ValueError("Missing live job limits")
            if operations != allowed:
                raise ValueError("Wrong live capability set")
        elif command == "shared":
            check_shared(reply)
        elif command.partition(" ")[0] in JOBS:
            check_job(reply, command)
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
        return f"{reply['status']}: {reply.get('error', 'request refused')}"
    if "operations" in reply:
        return reply["endpoint"] + "  " + ", ".join(reply["operations"])
    if "selection" in reply:
        ref = reply["selection"]
        key = ref["primary"]
        return (f"Run {key['run']}  share {ref['revision']}  operation {key['operation']}  "
                f"submission {key['submission']}  scene sequence {ref['publication']['sequence']}\n"
                f"{ref['focus']} graph {ref[ref['focus']]['graph']}  "
                f"section {ref['section']}  {reply['coverage']}  cutoff {reply['cutoff']}")
    if "job" in reply:
        row = reply["job"]
        details = "  ".join(f"{k} {row[k]}" for k in (
            "kind", "decision", "operation", "submission", "freezeId", "cutoff", "directory",
            "requiredBytes", "requested", "effective") if k in row)
        return f"Run {reply['run']}  key {row['key']}  job {row['id']}  {row['phase']}  {details}".rstrip()
    row = reply["evidence"]
    return (f"Run {reply['run']}  operation {row['operation']}  "
            f"submission {row['primary']['submission']}  scene sequence {row['sequence']}\n"
            f"Work {row['work']}  presentation {row['presentation']}  cutoff {reply['cutoff']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="write the versioned machine response")
    actions = parser.add_subparsers(dest="action", required=True)
    actions.add_parser("list")
    for name, fields in ARGUMENTS.items():
        action = actions.add_parser(name)
        action.add_argument("endpoint")
        for field in fields:
            action.add_argument(field)
    args = parser.parse_args()
    try:
        if sys.platform != "win32":
            raise OSError("Live capture requires Windows")
        if args.action == "list":
            reply = discover()
        else:
            cmd = args.action
            for field in ARGUMENTS[args.action]:
                value = getattr(args, field)
                if not positive(value):
                    raise ValueError(f"Expected a positive 64-bit {field}")
                cmd += " " + value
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
