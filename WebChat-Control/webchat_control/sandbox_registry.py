"""Read-only registry view for ChromeDEX Sandbox job evidence.

No launch, state transition, retry, cleanup, delete, file creation, or control-DB
mutation exists here.
"""
from __future__ import annotations

from pathlib import Path, PureWindowsPath

from .safety import GuardError, redact
from .sandbox_contract import HEX32, SANDBOX_JOBS_ROOT
from .sandbox_prepared import (
    CONTROL_FILES,
    _load_json_locked,
    load_prepared_job,
)
from .sandbox_receipt import validate_source_verification
from .sandbox_snapshot import (
    FILE_ATTRIBUTE_DIRECTORY,
    FILE_ATTRIBUTE_REPARSE_POINT,
    _attributes,
    _identity,
    _inside,
    _reject_reparse_chain,
    _same_path,
)


MAX_REGISTRY_JOBS = 200


def _job_root(home=None):
    if home is None:
        return Path(SANDBOX_JOBS_ROOT)
    return Path(home) / ".runtime" / "sandbox-jobs"


def _direct_child(path, root_final):
    identity = _identity(path)
    expected = str(PureWindowsPath(Path(path).absolute()))
    if not _same_path(identity["path"], expected):
        raise GuardError("sandbox_registry_final_path_mismatch")
    if not _inside(identity["path"], root_final, allow_equal=False):
        raise GuardError("sandbox_registry_path_escape")
    if len(PureWindowsPath(identity["path"]).parts) != (
        len(PureWindowsPath(root_final).parts) + 1
    ):
        raise GuardError("sandbox_registry_not_direct_child")
    return identity
def _read_source(job_root, job_identity):
    value = _load_json_locked(
        job_root / "host-verification.json",
        job_identity["path"],
    )
    checked = validate_source_verification(value)
    if checked["job_id"] != job_root.name:
        raise GuardError("sandbox_registry_identity_mismatch")
    return checked


def _outbox_summary(loaded):
    """Cheap UI projection; cryptographic outbox verification is on-demand."""
    outbox = Path(loaded["host_request"]["outbox_host"])
    return {
        "result_present": (outbox / "result.json").exists(),
        "result_verified": False,
        "result_state": None,
        "result_error": "",
    }


def _lifecycle_overlay(job_root, stored_phase):
    """Conservatively project no-replay state from durable launch evidence.

    The immutable prepared record is historical. Any persisted launch intent
    or launch result is enough to forbid treating the job as merely prepared
    unless a verified collection receipt already exists.
    """
    intent_present = (job_root / "launch-intent.json").exists()
    launch_result_present = (job_root / "launch-result.json").exists()
    collection_present = (job_root / "collection-receipt.json").exists()
    launch_evidence_present = intent_present or launch_result_present
    if launch_evidence_present and not collection_present:
        phase = "unknown"
        reason = "launch_evidence_without_verified_collection_no_replay"
        no_replay = True
    else:
        phase = stored_phase
        reason = ""
        no_replay = launch_evidence_present
    return {
        "phase": phase,
        "stored_phase": stored_phase,
        "reason": reason,
        "launch_intent_present": intent_present,
        "launch_result_present": launch_result_present,
        "collection_receipt_present": collection_present,
        "launch_evidence_present": launch_evidence_present,
        "no_replay": no_replay,
    }


def _summarize(job_root, root_final):
    if HEX32.fullmatch(job_root.name) is None:
        return {
            "job_id": job_root.name[:80],
            "phase": "invalid_name",
            "integrity": "invalid",
            "reason": "invalid_job_id",
        }
    attrs = _attributes(job_root)
    if attrs & FILE_ATTRIBUTE_REPARSE_POINT:
        return {
            "job_id": job_root.name,
            "phase": "invalid_reparse",
            "integrity": "invalid",
            "reason": "reparse_job_root",
        }
    if not attrs & FILE_ATTRIBUTE_DIRECTORY:
        return {
            "job_id": job_root.name,
            "phase": "invalid_type",
            "integrity": "invalid",
            "reason": "job_root_not_directory",
        }

    identity = _direct_child(job_root, root_final)
    present = {
        name for name in CONTROL_FILES
        if (job_root / name).exists()
    }
    source_exists = (job_root / "host-verification.json").exists()
    if present == set(CONTROL_FILES):
        try:
            stored_request = _load_json_locked(
                job_root / "host-request.json",
                identity["path"],
            )
            loaded = load_prepared_job(host_request=stored_request)
            record = loaded["job_record"]
            outbox = _outbox_summary(loaded)
            lifecycle = _lifecycle_overlay(job_root, record["state"])
            return {
                "job_id": job_root.name,
                "phase": lifecycle["phase"],
                "stored_phase": lifecycle["stored_phase"],
                "integrity": "verified",
                "reason": lifecycle["reason"],
                "operation": record["operation"],
                "work_id": record["work_id"],
                "generation": record["generation"],
                "launch_count": record["launch_count"],
                "launch_intent_present": lifecycle["launch_intent_present"],
                "launch_result_present": lifecycle["launch_result_present"],
                "collection_receipt_present": lifecycle["collection_receipt_present"],
                "launch_evidence_present": lifecycle["launch_evidence_present"],
                "no_replay": lifecycle["no_replay"],
                "launch_authorized": False,
                "automatic_retry": False,
                "automatic_cleanup": False,
                "source_file_count": loaded[
                    "source_verification"
                ]["source_file_count"],
                "source_bytes": loaded[
                    "source_verification"
                ]["source_bytes"],
                **outbox,
            }
        except Exception as exc:
            return {
                "job_id": job_root.name,
                "phase": "prepared_invalid",
                "integrity": "invalid",
                "reason": redact(
                    getattr(exc, "code", type(exc).__name__)
                ),
            }

    if present:
        return {
            "job_id": job_root.name,
            "phase": "prepared_partial",
            "integrity": "invalid",
            "reason": "partial_control_set",
            "control_files": sorted(present),
        }

    if source_exists:
        try:
            source = _read_source(job_root, identity)
            return {
                "job_id": job_root.name,
                "phase": "snapshot_verified",
                "integrity": "verified",
                "reason": "",
                "launch_authorized": False,
                "automatic_cleanup": False,
                "source_file_count": source["source_file_count"],
                "source_bytes": source["source_bytes"],
                "result_present": (
                    job_root / "outbox" / "result.json"
                ).exists(),
            }
        except Exception as exc:
            return {
                "job_id": job_root.name,
                "phase": "snapshot_invalid",
                "integrity": "invalid",
                "reason": redact(
                    getattr(exc, "code", type(exc).__name__)
                ),
            }

    return {
        "job_id": job_root.name,
        "phase": "incomplete",
        "integrity": "unverified",
        "reason": "no_host_verification",
    }
def public_sandbox_registry(home=None, limit=MAX_REGISTRY_JOBS):
    if type(limit) is not int or not 1 <= limit <= MAX_REGISTRY_JOBS:
        raise GuardError("sandbox_registry_limit_invalid")
    root = _job_root(home)
    if not root.exists():
        return {
            "status": "ok",
            "jobs": [],
            "total_seen": 0,
            "truncated": False,
            "read_only": True,
        }
    _reject_reparse_chain(root)
    root_identity = _identity(root)
    expected = str(PureWindowsPath(root.absolute()))
    if not _same_path(root_identity["path"], expected):
        raise GuardError("sandbox_registry_root_mismatch")

    entries = sorted(
        root.iterdir(),
        key=lambda item: item.name.casefold(),
        reverse=True,
    )

    rows = []
    for item in entries[:limit]:
        try:
            rows.append(
                _summarize(item, root_identity["path"])
            )
        except Exception as exc:
            rows.append(
                {
                    "job_id": item.name[:80],
                    "phase": "registry_error",
                    "integrity": "invalid",
                    "reason": redact(
                        getattr(exc, "code", type(exc).__name__)
                    ),
                }
            )
    return {
        "status": "ok",
        "jobs": rows,
        "total_seen": len(entries),
        "truncated": len(entries) > limit,
        "read_only": True,
    }
