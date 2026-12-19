"""Read-only durable Windows Sandbox capability evidence for ChromeDEX.

No feature change, process launch, registry write, cleanup, or Sandbox action is
performed here. Evidence is untrusted until handle/final-path and schema checks
pass.
"""
from __future__ import annotations

import json
from pathlib import Path, PureWindowsPath
import re

from .safety import GuardError
from .sandbox_snapshot import (
    FILE_ATTRIBUTE_DIRECTORY,
    FILE_ATTRIBUTE_REPARSE_POINT,
    _close_handle,
    _final_path,
    _handle_info,
    _identity,
    _inside,
    _open_handle,
    _read_locked_handle,
    _reject_reparse_chain,
    _same_path,
)


EVIDENCE_NAMES = (
    "sandbox-capability-probe-post-reboot-admin-20260923.json",
    "sandbox-capability-probe-post-reboot-20260923.json",
    "sandbox-capability-probe-post-enable-20260922.json",
    "sandbox-capability-probe-20260922.json",
)
MAX_EVIDENCE_BYTES = 64 * 1024
FEATURE = "Containers-DisposableClientVM"
FEATURE_STATES = frozenset(
    {
        "Enabled",
        "Disabled",
        "Enable Pending",
        "Disable Pending",
        "Disabled with Payload Removed",
        "UNVERIFIED",
    }
)
TOP_FIELDS = frozenset(
    {
        "status",
        "probe",
        "observed_at",
        "windows",
        "sandbox_feature",
        "wsb_cli",
        "sandbox_launched",
        "feature_changed",
        "policy_changed",
        "reboot_requested",
        "cleanup_performed",
    }
)
WINDOWS_FIELDS = frozenset(
    {
        "major",
        "minor",
        "build",
        "platform",
        "service_pack",
        "wsb_cli_build_floor_24h2",
    }
)
FEATURE_FIELDS = frozenset(
    {
        "feature",
        "available",
        "state",
        "exit_code",
        "stdout_sha256_only",
    }
)
WSB_FIELDS = frozenset(
    {
        "path_present",
        "trusted_location",
        "path",
        "executed",
    }
)
def _baseline(*, status="absent", reason=""):
    return {
        "capability_probe": "not_performed" if status == "absent" else "blocked",
        "capability_evidence_status": status,
        "capability_evidence_reason": reason,
        "observed_at": None,
        "windows_build": None,
        "windows_major": None,
        "windows_minor": None,
        "windows_sandbox_enabled": None,
        "sandbox_feature_available": None,
        "sandbox_feature_state": "UNVERIFIED",
        "wsb_cli_build_floor_24h2": None,
        "wsb_cli_path_present": None,
        "wsb_cli_trusted_location": None,
        "wsb_cli_available": None,
        "wsb_cli_path": None,
        "wsb_cli_executed": False,
        "sandbox_launched": False,
        "feature_changed": False,
        "policy_changed": False,
        "reboot_requested": False,
        "cleanup_performed": False,
        "launch_authorized": False,
        "os_boundary_verified": False,
    }


def _exact_dict(value, fields, code):
    if not isinstance(value, dict) or set(value) != fields:
        raise GuardError(code)
    return value


def _locked_evidence(path, verification_root):
    path = Path(path)
    verification_root = Path(verification_root)
    _reject_reparse_chain(verification_root)
    root_identity = _identity(verification_root)
    expected_root = str(PureWindowsPath(verification_root.absolute()))
    if not _same_path(root_identity["path"], expected_root):
        raise GuardError("sandbox_capability_root_mismatch")

    _reject_reparse_chain(path)
    handle = _open_handle(
        path,
        open_reparse=True,
        deny_mutation=True,
    )
    try:
        before = _handle_info(handle)
        if before["attributes"] & FILE_ATTRIBUTE_REPARSE_POINT:
            raise GuardError("sandbox_capability_reparse_evidence")
        if before["attributes"] & FILE_ATTRIBUTE_DIRECTORY:
            raise GuardError("sandbox_capability_evidence_not_file")
        final = _final_path(handle)
        expected = str(PureWindowsPath(path.absolute()))
        if not _same_path(final, expected):
            raise GuardError("sandbox_capability_final_path_mismatch")
        if not _inside(final, root_identity["path"], allow_equal=False):
            raise GuardError("sandbox_capability_path_escape")
        if before["size"] > MAX_EVIDENCE_BYTES:
            raise GuardError("sandbox_capability_evidence_too_large")
        raw = _read_locked_handle(handle, before["size"])
        after = _handle_info(handle)
    finally:
        _close_handle(handle)
    for field in ("volume_serial", "file_index", "size", "last_write"):
        if before[field] != after[field]:
            raise GuardError("sandbox_capability_changed_during_read")
    return raw


def _validate_evidence(value):
    value = _exact_dict(
        value,
        TOP_FIELDS,
        "invalid_sandbox_capability_evidence",
    )
    if value["status"] != "PASS" or value["probe"] != "read_only":
        raise GuardError("invalid_sandbox_capability_evidence")
    if not isinstance(value["observed_at"], str) or not re.fullmatch(
        r"\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}[+-]\d{2}:\d{2}",
        value["observed_at"],
    ):
        raise GuardError("invalid_sandbox_capability_evidence")

    windows = _exact_dict(
        value["windows"],
        WINDOWS_FIELDS,
        "invalid_sandbox_capability_windows",
    )
    for field in ("major", "minor", "build", "platform"):
        if type(windows[field]) is not int or windows[field] < 0:
            raise GuardError("invalid_sandbox_capability_windows")
    if not isinstance(windows["service_pack"], str):
        raise GuardError("invalid_sandbox_capability_windows")
    if type(windows["wsb_cli_build_floor_24h2"]) is not bool:
        raise GuardError("invalid_sandbox_capability_windows")
    if windows["wsb_cli_build_floor_24h2"] != (windows["build"] >= 26100):
        raise GuardError("sandbox_capability_build_floor_mismatch")

    feature = _exact_dict(
        value["sandbox_feature"],
        FEATURE_FIELDS,
        "invalid_sandbox_capability_feature",
    )
    if feature["feature"] != FEATURE:
        raise GuardError("invalid_sandbox_capability_feature")
    if type(feature["available"]) is not bool:
        raise GuardError("invalid_sandbox_capability_feature")
    if feature["state"] not in FEATURE_STATES:
        raise GuardError("invalid_sandbox_capability_feature")
    if type(feature["exit_code"]) is not int:
        raise GuardError("invalid_sandbox_capability_feature")
    if feature["stdout_sha256_only"] is not True:
        raise GuardError("invalid_sandbox_capability_feature")

    wsb = _exact_dict(
        value["wsb_cli"],
        WSB_FIELDS,
        "invalid_sandbox_capability_wsb",
    )
    for field in ("path_present", "trusted_location", "executed"):
        if type(wsb[field]) is not bool:
            raise GuardError("invalid_sandbox_capability_wsb")
    if wsb["executed"] is not False:
        raise GuardError("sandbox_capability_wsb_execution_forbidden")
    if wsb["path_present"] is False and (
        wsb["trusted_location"] is not False or wsb["path"] is not None
    ):
        raise GuardError("invalid_sandbox_capability_wsb")
    if wsb["trusted_location"] is True:
        if not isinstance(wsb["path"], str) or not wsb["path"]:
            raise GuardError("invalid_sandbox_capability_wsb")
    elif wsb["path"] is not None:
        raise GuardError("invalid_sandbox_capability_wsb")

    for field in (
        "sandbox_launched",
        "feature_changed",
        "policy_changed",
        "reboot_requested",
        "cleanup_performed",
    ):
        if value[field] is not False:
            raise GuardError("sandbox_capability_mutation_evidence_invalid")
    return value
def public_sandbox_capability(home):
    """Return only verified public capability facts; fail closed on bad evidence."""
    home = Path(home)
    verification = home / "verification"
    evidence = next(
        (
            verification / name
            for name in EVIDENCE_NAMES
            if (verification / name).exists()
        ),
        None,
    )
    if evidence is None:
        return _baseline()
    try:
        raw = _locked_evidence(evidence, verification)
        try:
            value = json.loads(raw.decode("utf8"))
        except (UnicodeError, ValueError) as exc:
            raise GuardError("invalid_sandbox_capability_json") from exc
        checked = _validate_evidence(value)
    except GuardError as exc:
        return _baseline(status="blocked", reason=exc.code)

    feature = checked["sandbox_feature"]
    wsb = checked["wsb_cli"]
    if feature["state"] == "Enabled":
        enabled = True
    elif feature["state"] in {
        "Disabled",
        "Disabled with Payload Removed",
    }:
        enabled = False
    else:
        enabled = None

    if wsb["path_present"] is False:
        cli_available = False
    elif wsb["trusted_location"] is True:
        cli_available = True
    else:
        cli_available = None

    return {
        "capability_probe": "performed",
        "capability_evidence_status": "verified",
        "capability_evidence_reason": "",
        "observed_at": checked["observed_at"],
        "windows_build": checked["windows"]["build"],
        "windows_major": checked["windows"]["major"],
        "windows_minor": checked["windows"]["minor"],
        "windows_sandbox_enabled": enabled,
        "sandbox_feature_available": feature["available"],
        "sandbox_feature_state": feature["state"],
        "wsb_cli_build_floor_24h2": checked["windows"][
            "wsb_cli_build_floor_24h2"
        ],
        "wsb_cli_path_present": wsb["path_present"],
        "wsb_cli_trusted_location": wsb["trusted_location"],
        "wsb_cli_available": cli_available,
        "wsb_cli_path": wsb["path"] if wsb["trusted_location"] else None,
        "wsb_cli_executed": False,
        "sandbox_launched": False,
        "feature_changed": False,
        "policy_changed": False,
        "reboot_requested": False,
        "cleanup_performed": False,
        "launch_authorized": False,
        "os_boundary_verified": False,
    }
