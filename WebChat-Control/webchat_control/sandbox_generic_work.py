"""Generic non-production Sandbox work-request contract for ChromeDEX.

This stage seals a practical Chat Work request from WCC-managed workspaces.
It does not launch Windows Sandbox, execute build/test commands, register a
production workflow, apply host changes, delete, retry, or clean up.
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path, PureWindowsPath
import re

from .sandbox_boundary_prepare import HOME, _write_exclusive
from .sandbox_phase_d import _current_source as _current_control_source
from .sandbox_phase_d import _current_work
from .sandbox_snapshot import (
    _identity,
    _inside,
    _reject_reparse_chain,
    _same_path,
    _stable_file,
    collect_source,
)
from .safety import GuardError


GENERIC_WORK_POLICY = "chromedex-generic-sandbox-work-request-v1"
GENERIC_WORK_CONFIRMATION = "PREPARE_GENERIC_SANDBOX_WORK_REQUEST_ONCE"
WORKSPACE_ROOT = HOME / "workspaces"
REQUEST_ROOT = HOME / ".runtime" / "generic-sandbox-work-requests"
REQUEST_ID = re.compile(r"^[a-f0-9]{32}$")
WORK_ID = re.compile(r"^[a-f0-9]{32}$")
MAX_SOURCE_FILES = 1024
MAX_SOURCE_BYTES = 64 * 1024 * 1024
MAX_REQUESTS = 256
OPERATION = "edit_build_test_patch_preview"
REQUESTED_OUTPUTS = ("patch", "build", "test-report")


def _canonical(value):
    return json.dumps(
        value,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
        allow_nan=False,
    ).encode("utf8")


def _seal(body):
    return {
        **body,
        "request_sha256": hashlib.sha256(_canonical(body)).hexdigest(),
    }


def _verify_sealed(value):
    if not isinstance(value, dict):
        raise GuardError("generic_work_request_invalid")
    digest = value.get("request_sha256")
    if (
        not isinstance(digest, str)
        or len(digest) != 64
        or any(ch not in "0123456789abcdef" for ch in digest)
    ):
        raise GuardError("generic_work_request_invalid")
    unsigned = {
        key: child
        for key, child in value.items()
        if key != "request_sha256"
    }
    if hashlib.sha256(_canonical(unsigned)).hexdigest() != digest:
        raise GuardError("generic_work_request_digest_mismatch")
    return value


def _goal(value):
    if not isinstance(value, str):
        raise GuardError("generic_work_goal_invalid")
    value = value.strip()
    if not 1 <= len(value) <= 2000:
        raise GuardError("generic_work_goal_invalid")
    if any(ord(ch) < 32 and ch not in "\r\n\t" for ch in value):
        raise GuardError("generic_work_goal_invalid")
    return value


def _workspace_identity():
    if not WORKSPACE_ROOT.is_dir():
        raise GuardError("generic_work_workspace_root_missing")
    _reject_reparse_chain(WORKSPACE_ROOT)
    identity = _identity(WORKSPACE_ROOT)
    expected = str(PureWindowsPath(WORKSPACE_ROOT.absolute()))
    if not _same_path(identity["path"], expected):
        raise GuardError("generic_work_workspace_root_mismatch")
    return identity


def _source_for_work(work):
    raw_root = work.get("root")
    if not isinstance(raw_root, str) or not raw_root:
        raise GuardError("generic_work_root_invalid")
    source = Path(raw_root)
    if not source.is_absolute() or not source.is_dir():
        raise GuardError("generic_work_root_invalid")
    _reject_reparse_chain(source)
    source_identity = _identity(source)
    expected = str(PureWindowsPath(source.absolute()))
    if not _same_path(source_identity["path"], expected):
        raise GuardError("generic_work_root_mismatch")

    workspace_identity = _workspace_identity()
    if not _inside(
        source_identity["path"],
        workspace_identity["path"],
        allow_equal=False,
    ):
        raise GuardError("generic_work_root_outside_workspace")

    snapshot = collect_source(
        source,
        max_files=MAX_SOURCE_FILES,
        max_bytes=MAX_SOURCE_BYTES,
    )
    return {
        "root_final_path": source_identity["path"],
        "root_volume_serial": source_identity["volume_serial"],
        "root_file_index": source_identity["file_index"],
        "source_sha256": snapshot["content_manifest_sha256"],
        "source_file_count": snapshot["file_count"],
        "source_bytes": snapshot["bytes"],
    }


def _request_body(*, work_id, generation, goal):
    if (
        not isinstance(work_id, str)
        or WORK_ID.fullmatch(work_id) is None
    ):
        raise GuardError("generic_work_id_invalid")
    if type(generation) is not int or generation < 1:
        raise GuardError("generic_work_generation_invalid")

    current = _current_work(work_id)
    if current["generation"] != generation:
        raise GuardError("generic_work_stale_generation")
    if current.get("session_state") not in {"active", "ready"}:
        raise GuardError("generic_work_session_not_ready")

    source = _source_for_work(current)
    control = _current_control_source()
    return {
        "schema_version": 1,
        "event": "generic_sandbox_work_request_prepared",
        "policy": GENERIC_WORK_POLICY,
        "work_id": work_id,
        "generation": generation,
        "lane": current.get("lane"),
        "role": current.get("role"),
        "goal": _goal(goal),
        "operation": OPERATION,
        "requested_outputs": list(REQUESTED_OUTPUTS),
        **source,
        "control_source_sha256": control["source_sha256"],
        "control_source_file_count": control["file_count"],
        "control_source_bytes": control["bytes"],
        "request_scope": "wcc_workspace_non_production",
        "production_root_accessed": False,
        "sandbox_job_created": False,
        "sandbox_launch_authorized": False,
        "host_apply_authorized": False,
        "host_delete_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }


def _ensure_request_root():
    runtime = REQUEST_ROOT.parent
    if not runtime.is_dir():
        raise GuardError("generic_work_runtime_missing")
    _reject_reparse_chain(runtime)
    if not REQUEST_ROOT.exists():
        REQUEST_ROOT.mkdir(exist_ok=False)
    _reject_reparse_chain(REQUEST_ROOT)
    identity = _identity(REQUEST_ROOT)
    expected = str(PureWindowsPath(REQUEST_ROOT.absolute()))
    if not _same_path(identity["path"], expected):
        raise GuardError("generic_work_request_root_mismatch")
    return identity


def _read_request(path, root_final):
    data, final, _ = _stable_file(path, root_final, 2 * 1024 * 1024)
    expected = str(PureWindowsPath(Path(path).absolute()))
    if not _same_path(final, expected):
        raise GuardError("generic_work_request_path_mismatch")
    try:
        value = json.loads(data.decode("utf8"))
    except (UnicodeError, ValueError) as exc:
        raise GuardError("generic_work_request_invalid") from exc
    return _verify_sealed(value)


def load_request(request_id):
    if (
        not isinstance(request_id, str)
        or REQUEST_ID.fullmatch(request_id) is None
    ):
        raise GuardError("generic_work_request_id_invalid")
    if not REQUEST_ROOT.is_dir():
        raise GuardError("generic_work_request_missing")
    _reject_reparse_chain(REQUEST_ROOT)
    root_identity = _identity(REQUEST_ROOT)
    expected_root = str(PureWindowsPath(REQUEST_ROOT.absolute()))
    if not _same_path(root_identity["path"], expected_root):
        raise GuardError("generic_work_request_root_mismatch")
    path = REQUEST_ROOT / (request_id + ".json")
    if not path.is_file():
        raise GuardError("generic_work_request_missing")
    value = _read_request(path, root_identity["path"])
    if value.get("request_sha256", "")[:32] != request_id:
        raise GuardError("generic_work_request_filename_mismatch")
    return value


def verify_request_current(request_id):
    value = load_request(request_id)
    current = _current_work(value["work_id"])
    if current["generation"] != value["generation"]:
        raise GuardError("generic_work_stale_generation")
    source = _source_for_work(current)
    for field in (
        "root_final_path",
        "root_volume_serial",
        "root_file_index",
        "source_sha256",
        "source_file_count",
        "source_bytes",
    ):
        if source[field] != value[field]:
            raise GuardError("generic_work_source_changed")
    control = _current_control_source()
    if (
        control["source_sha256"] != value["control_source_sha256"]
        or control["file_count"] != value["control_source_file_count"]
        or control["bytes"] != value["control_source_bytes"]
    ):
        raise GuardError("generic_work_control_source_changed")
    return {
        "request": value,
        "work": current,
        "source": source,
        "control_source": control,
        "production_root_accessed": False,
        "sandbox_job_created": False,
        "sandbox_launch_authorized": False,
        "host_apply_authorized": False,
        "host_delete_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }


def prepare_request(*, work_id, generation, goal, confirmation):
    if confirmation != GENERIC_WORK_CONFIRMATION:
        raise GuardError("generic_work_confirmation_required")

    body = _request_body(
        work_id=work_id,
        generation=generation,
        goal=goal,
    )
    sealed = _seal(body)
    request_id = sealed["request_sha256"][:32]
    if REQUEST_ID.fullmatch(request_id) is None:
        raise GuardError("generic_work_request_id_invalid")

    root_identity = _ensure_request_root()
    files = sorted(REQUEST_ROOT.glob("*.json"))
    if len(files) > MAX_REQUESTS:
        raise GuardError("generic_work_request_limit")

    path = REQUEST_ROOT / (request_id + ".json")
    payload = json.dumps(
        sealed,
        ensure_ascii=False,
        indent=2,
        sort_keys=True,
    ).encode("utf8") + b"\n"

    if path.exists():
        existing = _read_request(path, root_identity["path"])
        if existing != sealed:
            raise GuardError("generic_work_request_conflict")
        return {
            "status": "GENERIC_SANDBOX_WORK_REQUEST_ALREADY_PRESENT_NO_REWRITE",
            "request_id": request_id,
            "request_sha256": sealed["request_sha256"],
            "reused": True,
            "sandbox_job_created": False,
            "sandbox_launch_authorized": False,
            "host_apply_authorized": False,
            "host_delete_authorized": False,
            "automatic_retry": False,
            "automatic_cleanup": False,
        }

    _write_exclusive(path, payload)
    checked = _read_request(path, root_identity["path"])
    if checked != sealed:
        raise GuardError("generic_work_request_postwrite_mismatch")
    return {
        "status": "GENERIC_SANDBOX_WORK_REQUEST_PREPARED",
        "request_id": request_id,
        "request_sha256": sealed["request_sha256"],
        "reused": False,
        "sandbox_job_created": False,
        "sandbox_launch_authorized": False,
        "host_apply_authorized": False,
        "host_delete_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }


def status():
    root_identity = None
    rows = []
    if REQUEST_ROOT.exists():
        root_identity = _ensure_request_root()
        files = sorted(REQUEST_ROOT.glob("*.json"))
        if len(files) > MAX_REQUESTS:
            raise GuardError("generic_work_request_limit")
        for path in files:
            if REQUEST_ID.fullmatch(path.stem) is None:
                raise GuardError("generic_work_request_filename_invalid")
            value = _read_request(path, root_identity["path"])
            if value["request_sha256"][:32] != path.stem:
                raise GuardError("generic_work_request_filename_mismatch")
            rows.append({
                "request_id": path.stem,
                "work_id": value["work_id"],
                "generation": value["generation"],
                "lane": value.get("lane"),
                "role": value.get("role"),
                "operation": value["operation"],
                "source_sha256": value["source_sha256"],
                "source_file_count": value["source_file_count"],
                "source_bytes": value["source_bytes"],
            })

    return {
        "status": "GENERIC_SANDBOX_WORK_REQUEST_VALID",
        "policy": GENERIC_WORK_POLICY,
        "request_count": len(rows),
        "requests": rows,
        "workspace_scope": "WCC workspaces only",
        "production_root_accessed": False,
        "sandbox_job_created": False,
        "sandbox_launch_authorized": False,
        "host_apply_authorized": False,
        "host_delete_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }
