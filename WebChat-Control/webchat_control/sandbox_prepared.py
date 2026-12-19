"""Durable Phase-B prepared-job persistence for ChromeDEX Sandbox jobs.

No Sandbox launch, process control, retry, cleanup, delete, host project
mutation, or WCC control-DB migration exists here.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path, PureWindowsPath
import time

from .safety import GuardError
from .sandbox_contract import (
    SANDBOX_POLICY,
    derive_job_paths,
    validate_host_request,
    validate_job_manifest,
    verify_wsb_xml,
)
from .sandbox_job_contract import validate_job_record
from .sandbox_receipt import (
    build_result_expectation,
    validate_result_expectation,
)
from .sandbox_snapshot import (
    _handle_info,
    _identity,
    _inside,
    _open_handle,
    _close_handle,
    _final_path,
    _read_locked_handle,
    _reject_reparse_chain,
    _same_path,
)


MAX_CONTROL_FILE_BYTES = 2 * 1024 * 1024
CONTROL_FILES = (
    "job-manifest.json",
    "host-request.json",
    "result-expectation.json",
    "job-record.json",
    "job.wsb",
)
def _canonical_json(value):
    try:
        return (
            json.dumps(
                value,
                ensure_ascii=False,
                sort_keys=True,
                separators=(",", ":"),
                allow_nan=False,
            )
            + "\n"
        ).encode("utf8")
    except (TypeError, ValueError, UnicodeError) as exc:
        raise GuardError("sandbox_prepared_json_invalid") from exc


def _locked_read(path, root_final, *, max_bytes=MAX_CONTROL_FILE_BYTES):
    path = Path(path)
    _reject_reparse_chain(path)
    handle = _open_handle(
        path,
        open_reparse=True,
        deny_mutation=True,
    )
    try:
        before = _handle_info(handle)
        final = _final_path(handle)
        expected = str(PureWindowsPath(path.absolute()))
        if not _same_path(final, expected):
            raise GuardError("sandbox_prepared_final_path_mismatch")
        if not _inside(final, root_final):
            raise GuardError("sandbox_prepared_path_escape")
        if before["size"] > max_bytes:
            raise GuardError("sandbox_prepared_file_too_large")
        data = _read_locked_handle(handle, before["size"])
        after = _handle_info(handle)
    finally:
        _close_handle(handle)
    for field in ("volume_serial", "file_index", "size", "last_write"):
        if before[field] != after[field]:
            raise GuardError("sandbox_prepared_changed_during_read")
    return data


def _preflight_new_or_same(path, data, root_final):
    path = Path(path)
    if not isinstance(data, bytes) or len(data) > MAX_CONTROL_FILE_BYTES:
        raise GuardError("sandbox_prepared_file_invalid")
    if not path.exists():
        return False
    existing = _locked_read(path, root_final)
    if existing != data:
        raise GuardError("sandbox_prepared_conflict", path.name)
    return True


def _write_new_or_same(path, data, root_final):
    path = Path(path)
    if _preflight_new_or_same(path, data, root_final):
        return False

    _reject_reparse_chain(path.parent)
    fd = None
    try:
        fd = os.open(
            path,
            os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_BINARY", 0),
            0o600,
        )
        view = memoryview(data)
        total = 0
        while total < len(view):
            written = os.write(fd, view[total:])
            if written <= 0:
                raise GuardError("sandbox_prepared_write_failed")
            total += written
        os.fsync(fd)
    except FileExistsError:
        existing = _locked_read(path, root_final)
        if existing != data:
            raise GuardError("sandbox_prepared_conflict", path.name)
        return False
    finally:
        if fd is not None:
            os.close(fd)

    written = _locked_read(path, root_final)
    if written != data:
        raise GuardError("sandbox_prepared_write_verify_failed")
    return True
def _load_json_locked(path, root_final):
    raw = _locked_read(path, root_final)
    try:
        value = json.loads(raw.decode("utf8"))
    except (UnicodeError, ValueError) as exc:
        raise GuardError("sandbox_prepared_json_invalid") from exc
    if not isinstance(value, dict):
        raise GuardError("sandbox_prepared_json_invalid")
    return value


def _validate_job_root(request):
    paths = derive_job_paths(request["jobs_root"], request["job_id"])
    root = Path(paths["job_root"])
    if not root.is_dir():
        raise GuardError("sandbox_prepared_job_root_missing")
    _reject_reparse_chain(root)
    jobs = _identity(Path(request["jobs_root"]))
    job = _identity(root)
    if not _inside(job["path"], jobs["path"], allow_equal=False):
        raise GuardError("sandbox_prepared_job_root_escape")
    expected = str(PureWindowsPath(root.absolute()))
    if not _same_path(job["path"], expected):
        raise GuardError("sandbox_prepared_job_root_mismatch")
    if job["volume_serial"] != jobs["volume_serial"]:
        raise GuardError("sandbox_prepared_job_volume_mismatch")
    return root, job


def _read_source_verification(job_root, job_identity):
    path = job_root / "host-verification.json"
    value = _load_json_locked(path, job_identity["path"])
    return value, hashlib.sha256(_canonical_json({
        key: child for key, child in value.items()
        if key != "verification_sha256"
    }).rstrip(b"\n")).hexdigest()


def persist_prepared_job(
    *,
    job_manifest,
    host_request,
    expectation,
    job_record,
    wsb_xml,
):
    """Persist one immutable prepared job; repeat of identical data is idempotent."""
    manifest = validate_job_manifest(job_manifest)
    request = validate_host_request(host_request)
    expected = validate_result_expectation(expectation)
    record = validate_job_record(job_record)

    if record["state"] != "prepared":
        raise GuardError("sandbox_prepared_state_required")
    if request["job_id"] != manifest["job_id"] or record["job_id"] != manifest["job_id"]:
        raise GuardError("sandbox_prepared_identity_mismatch")
    if record["manifest_sha256"] != manifest["manifest_sha256"]:
        raise GuardError("sandbox_prepared_identity_mismatch")
    if record["host_request_sha256"] != request["host_request_sha256"]:
        raise GuardError("sandbox_prepared_identity_mismatch")
    if record["expectation_sha256"] != expected["expectation_sha256"]:
        raise GuardError("sandbox_prepared_identity_mismatch")
    if record["launch_authorized"] is not False:
        raise GuardError("sandbox_launch_authority_forbidden")
    if record["automatic_retry"] is not False:
        raise GuardError("sandbox_retry_authority_forbidden")
    if record["automatic_cleanup"] is not False:
        raise GuardError("sandbox_cleanup_authority_forbidden")

    xml_check = verify_wsb_xml(
        wsb_xml,
        host_request=request,
    )
    xml_sha256 = hashlib.sha256(wsb_xml.encode("utf8")).hexdigest()
    if expected["wsb_sha256"] != xml_sha256:
        raise GuardError("sandbox_prepared_wsb_digest_mismatch")
    if xml_check["launch_authorized"] is not False:
        raise GuardError("sandbox_launch_authority_forbidden")

    job_root, job_identity = _validate_job_root(request)
    source_verification, unsigned_digest = _read_source_verification(
        job_root,
        job_identity,
    )
    if source_verification.get("verification_sha256") != unsigned_digest:
        raise GuardError("source_verification_digest_mismatch")
    rebuilt = build_result_expectation(
        job_manifest=manifest,
        host_request=request,
        source_verification=source_verification,
        wsb_sha256=xml_sha256,
    )
    if rebuilt != expected:
        raise GuardError("sandbox_prepared_expectation_mismatch")
    payloads = {
        "job-manifest.json": _canonical_json(manifest),
        "host-request.json": _canonical_json(request),
        "result-expectation.json": _canonical_json(expected),
        "job-record.json": _canonical_json(record),
        "job.wsb": (wsb_xml + ("\n" if not wsb_xml.endswith("\n") else "")).encode("utf8"),
    }
    # Validate every pre-existing immutable control file before writing
    # any missing one. A known conflict therefore leaves the prepared set
    # untouched rather than creating a partial prefix.
    existed = {
        name: _preflight_new_or_same(
            job_root / name,
            payloads[name],
            job_identity["path"],
        )
        for name in CONTROL_FILES
    }

    audit_dir = job_root / "audit"
    if audit_dir.exists():
        _reject_reparse_chain(audit_dir)
        audit_identity = _identity(audit_dir)
        if not _inside(
            audit_identity["path"],
            job_identity["path"],
            allow_equal=False,
        ):
            raise GuardError("sandbox_prepared_audit_escape")
    else:
        audit_dir.mkdir(exist_ok=False)
        _reject_reparse_chain(audit_dir)
        audit_identity = _identity(audit_dir)
        if not _inside(
            audit_identity["path"],
            job_identity["path"],
            allow_equal=False,
        ):
            raise GuardError("sandbox_prepared_audit_escape")

    audit_path = audit_dir / "prepared.json"
    if audit_path.exists():
        event = _load_json_locked(audit_path, job_identity["path"])
        required_event = {
            "schema_version": record["schema_version"],
            "policy": SANDBOX_POLICY,
            "event": "prepared_persisted",
            "job_id": record["job_id"],
            "work_id": record["work_id"],
            "generation": record["generation"],
            "operation_id": record["operation_id"],
            "job_record_sha256": record["job_record_sha256"],
            "manifest_sha256": record["manifest_sha256"],
            "host_request_sha256": record["host_request_sha256"],
            "expectation_sha256": record["expectation_sha256"],
            "wsb_sha256": xml_sha256,
            "dispatched": False,
            "final_argv": [],
            "final_cwd": None,
            "execution_account": None,
            "execution_elevation": None,
            "outcome": "prepared_only",
            "launch_authorized": False,
            "automatic_retry": False,
            "automatic_cleanup": False,
        }
        for key, value in required_event.items():
            if event.get(key) != value:
                raise GuardError("sandbox_prepared_audit_conflict")
        created_at = event.get("created_at")
        if type(created_at) not in {int, float} or created_at < 0:
            raise GuardError("sandbox_prepared_audit_invalid")
    else:
        event = {
            "schema_version": record["schema_version"],
            "policy": SANDBOX_POLICY,
            "event": "prepared_persisted",
            "created_at": time.time(),
            "job_id": record["job_id"],
            "work_id": record["work_id"],
            "generation": record["generation"],
            "operation_id": record["operation_id"],
            "job_record_sha256": record["job_record_sha256"],
            "manifest_sha256": record["manifest_sha256"],
            "host_request_sha256": record["host_request_sha256"],
            "expectation_sha256": record["expectation_sha256"],
            "wsb_sha256": xml_sha256,
            "dispatched": False,
            "final_argv": [],
            "final_cwd": None,
            "execution_account": None,
            "execution_elevation": None,
            "outcome": "prepared_only",
            "launch_authorized": False,
            "automatic_retry": False,
            "automatic_cleanup": False,
        }
        # Do not create the audit marker until all pre-existing control
        # files have passed conflict validation.
        pass

    created = []
    reused = []
    for name in CONTROL_FILES:
        if _write_new_or_same(
            job_root / name,
            payloads[name],
            job_identity["path"],
        ):
            created.append(name)
        else:
            reused.append(name)

    audit_created = _write_new_or_same(
        audit_path,
        _canonical_json(event),
        job_identity["path"],
    )
    event_id = hashlib.sha256(_canonical_json(event)).hexdigest()

    return {
        "status": "prepared",
        "job_id": record["job_id"],
        "job_record_sha256": record["job_record_sha256"],
        "expectation_sha256": expected["expectation_sha256"],
        "wsb_sha256": xml_sha256,
        "created": created,
        "reused": reused,
        "audit_event_id": event_id,
        "audit_created": audit_created,
        "launch_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }


def load_prepared_job(*, host_request):
    """Read and cross-validate durable prepared artifacts; no mutation."""
    request = validate_host_request(host_request)
    job_root, job_identity = _validate_job_root(request)
    manifest = validate_job_manifest(
        _load_json_locked(
            job_root / "job-manifest.json",
            job_identity["path"],
        )
    )
    stored_request = validate_host_request(
        _load_json_locked(
            job_root / "host-request.json",
            job_identity["path"],
        )
    )
    expectation = validate_result_expectation(
        _load_json_locked(
            job_root / "result-expectation.json",
            job_identity["path"],
        )
    )
    record = validate_job_record(
        _load_json_locked(
            job_root / "job-record.json",
            job_identity["path"],
        )
    )
    xml_raw = _locked_read(
        job_root / "job.wsb",
        job_identity["path"],
    )
    try:
        stored_xml = xml_raw.decode("utf8")
    except UnicodeError as exc:
        raise GuardError("sandbox_prepared_wsb_invalid") from exc
    if not stored_xml.endswith("\n") or stored_xml.endswith("\n\n"):
        raise GuardError("sandbox_prepared_wsb_encoding_mismatch")
    wsb_xml = stored_xml[:-1]
    if "\r" in wsb_xml:
        raise GuardError("sandbox_prepared_wsb_encoding_mismatch")
    if stored_request != request:
        raise GuardError("sandbox_prepared_request_mismatch")
    if manifest["job_id"] != request["job_id"]:
        raise GuardError("sandbox_prepared_identity_mismatch")
    if record["job_id"] != request["job_id"]:
        raise GuardError("sandbox_prepared_identity_mismatch")
    if record["manifest_sha256"] != manifest["manifest_sha256"]:
        raise GuardError("sandbox_prepared_identity_mismatch")
    if record["host_request_sha256"] != request["host_request_sha256"]:
        raise GuardError("sandbox_prepared_identity_mismatch")
    if record["expectation_sha256"] != expectation["expectation_sha256"]:
        raise GuardError("sandbox_prepared_identity_mismatch")
    xml_sha256 = hashlib.sha256(wsb_xml.encode("utf8")).hexdigest()
    if xml_sha256 != expectation["wsb_sha256"]:
        raise GuardError("sandbox_prepared_wsb_digest_mismatch")
    verify_wsb_xml(wsb_xml, host_request=request)

    source_verification, unsigned_digest = _read_source_verification(
        job_root,
        job_identity,
    )
    if source_verification.get("verification_sha256") != unsigned_digest:
        raise GuardError("source_verification_digest_mismatch")
    rebuilt = build_result_expectation(
        job_manifest=manifest,
        host_request=request,
        source_verification=source_verification,
        wsb_sha256=xml_sha256,
    )
    if rebuilt != expectation:
        raise GuardError("sandbox_prepared_expectation_mismatch")

    return {
        "job_manifest": manifest,
        "host_request": request,
        "source_verification": source_verification,
        "expectation": expectation,
        "job_record": record,
        "wsb_xml": wsb_xml,
        "launch_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }
