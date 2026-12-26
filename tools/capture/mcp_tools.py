"""Restricted Viewer and offline investigation operations for the external MCP adapter."""

import os
import secrets
import stat

import live
import verify_package as reader


# The maximum endpoint contains three decimal fields and a 32-character session.
ENDPOINT_LIMIT = len(f"origo.viewer.v1.{2**32 - 1}.vulkan.{'f' * 32}.{live.MAX_ID}.{live.MAX_ID}")
ID_LIMIT = len(str(live.MAX_ID))
HANDLE_BYTES = 16
REPORT_ARGUMENTS = {"handle": 2 * HANDLE_BYTES, **dict.fromkeys(reader.REPORT_FIELDS, reader.REPORT_FIELD_BYTES)}


def report_parent(path):
    info = path.lstat()
    reader.require(stat.S_ISDIR(info.st_mode) and reader.not_reparse_point(info), "Invalid return directory")
    return info


class CaptureTools:
    """One stdio client. Only the launching user chooses files and permissions."""

    def __init__(self, *, online=False, snapshot=None, selection=None, reports=None):
        if bool(snapshot) != bool(selection) or reports and not snapshot:
            raise ValueError("Provide --snapshot and --selection together before enabling reports")
        if not online and not snapshot:
            raise ValueError("Enable --live or supply a snapshot and its selection")
        self.snapshot = snapshot
        self.selection = selection
        self.reports = reports
        self.parent = report_parent(reports) if reports else None
        self.opened = None
        self.handle = None
        self.tools = {}
        if online:
            self.tools.update(
                list_sessions=("List authorized local Viewer endpoints. Never auto-select a session.", {}),
                shared_selection=("Read the user's current shared reference and its live coverage.",
                                  {"endpoint": ENDPOINT_LIMIT}),
                show_submission=("Read one submission. Use the exact endpoint and decimal primary IDs.",
                                 {"endpoint": ENDPOINT_LIMIT, "operation": ID_LIMIT, "submission": ID_LIMIT}))
        if snapshot:
            self.tools["open_snapshot"] = (
                "Verify the configured frozen snapshot against the saved selection and return its evidence.", {})
        if reports:
            self.tools["write_report"] = (
                "Return an independent report for the handle from open_snapshot. Creates a new directory "
                "with the verified evidence. Never overwrites or navigates the Viewer.", REPORT_ARGUMENTS)

    def call(self, name, arguments):
        if name not in self.tools:
            return dict(status="denied")
        limits = self.tools[name][1]
        if (not isinstance(arguments, dict) or arguments.keys() != limits.keys()
                or any(not isinstance(value, str) or not 0 < len(value) <= limits[key]
                       for key, value in arguments.items())):
            return dict(status="invalid")
        online = name in ("list_sessions", "shared_selection", "show_submission")
        try:
            if name == "list_sessions":
                return live.discover()
            if name == "shared_selection":
                return live.query(arguments["endpoint"], "shared")
            if name == "show_submission":
                operation, submission = arguments["operation"], arguments["submission"]
                if not live.positive(operation) or not live.positive(submission):
                    return dict(status="invalid")
                reply = live.query(arguments["endpoint"], f"show {operation} {submission}")
                if reply["status"] == "ok":
                    # A JSON number can lose a native identity in JavaScript clients.
                    row = reply["evidence"]
                    for key in ("run", "operation", "scene", "sequence", "revision", "colorRevision"):
                        if key in row and row[key] is not None:
                            row[key] = str(row[key])
                    for graph in (row["primary"], row.get("output")):
                        if graph:
                            for key in ("graph", "submission", "point"):
                                graph[key] = str(graph[key])
                return reply
            if name == "open_snapshot":
                return self.open_snapshot()
            if name == "write_report":
                return self.write_report(arguments)
        except PermissionError:
            return dict(status="denied")
        except OSError:
            return dict(status="unavailable" if online else "io-error")
        except (ValueError, LookupError, TypeError, AttributeError, RecursionError):
            return dict(status="invalid" if online else "verification-failed")

    def read(self):
        return reader.selected_snapshot(self.snapshot, reader.read_selection(self.selection))

    def open_snapshot(self):
        item = self.read()
        identity = (item.source, item.selection)
        if self.opened != identity:
            self.opened = identity
            self.handle = secrets.token_hex(HANDLE_BYTES)
        return dict(status="ok", handle=self.handle, source=item.source,
                    selection=item.selection, **item.result)

    def write_report(self, arguments):
        if self.handle != arguments["handle"]:
            return dict(status="stale")
        # Check again, then publish those same bytes. No second read after validation.
        item = self.read()
        if (item.source, item.selection) != self.opened:
            return dict(status="stale")
        if not os.path.samestat(report_parent(self.reports), self.parent):
            return dict(status="denied")
        try:
            result = reader.write_investigation(item, self.reports, arguments)
        except FileExistsError:
            return dict(status="conflict")
        except ValueError:
            return dict(status="invalid")
        return dict(status="ok", **result)
