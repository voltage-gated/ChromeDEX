"""Pure durable Sandbox job-state contract for ChromeDEX.

This phase defines identity, exactly-once/no-replay decisions and terminal
receipt reconciliation. It does not persist, launch, stop, retry, or clean up.
"""
from __future__ import annotations

import copy
import hashlib
import json

from .safety import GuardError, clean
from .sandbox_contract import (
    HASH64,
    HEX32,
    OPERATIONS,
    SANDBOX_CONTRACT_VERSION,
    SANDBOX_POLICY,
    validate_host_request,
    validate_job_manifest,
)
from .sandbox_receipt import (
    build_result_expectation,
    validate_result_expectation,
    validate_sandbox_result,
)


JOB_STATES = frozenset(
    {"prepared", "accepted", "running", "unknown", "completed", "failed", "blocked"}
)
NO_REPLAY_STATES = frozenset({"accepted", "running", "unknown"})
TERMINAL_STATES = frozenset({"completed", "failed", "blocked"})
JOB_FIELDS = frozenset(
    {
        "schema_version", "policy", "job_id", "work_id", "generation",
        "operation_id", "operation", "manifest_sha256",
        "host_request_sha256", "source_verification_sha256",
        "expectation_sha256", "state", "launch_count", "sandbox_id",
        "result_sha256", "reason", "launch_authorized",
        "automatic_retry", "automatic_cleanup", "job_record_sha256",
    }
)


def _canonical(value):
    try:
        return json.dumps(
            value,
            ensure_ascii=False,
            sort_keys=True,
            separators=(",", ":"),
            allow_nan=False,
        ).encode("utf8")
    except (TypeError, ValueError, UnicodeError) as exc:
        raise GuardError("invalid_sandbox_job_record") from exc
def _seal(body):
    digest = hashlib.sha256(_canonical(body)).hexdigest()
    return {**body, "job_record_sha256": digest}


def validate_job_record(value):
    if not isinstance(value, dict) or set(value) != JOB_FIELDS:
        raise GuardError("invalid_sandbox_job_record")
    if value.get("schema_version") != SANDBOX_CONTRACT_VERSION:
        raise GuardError("invalid_sandbox_job_record")
    if value.get("policy") != SANDBOX_POLICY:
        raise GuardError("invalid_sandbox_job_record")
    if value.get("state") not in JOB_STATES:
        raise GuardError("invalid_sandbox_job_record")
    if not isinstance(value.get("job_id"), str) or HEX32.fullmatch(value["job_id"]) is None:
        raise GuardError("invalid_sandbox_job_record")
    if not isinstance(value.get("work_id"), str) or HEX32.fullmatch(value["work_id"]) is None:
        raise GuardError("invalid_sandbox_job_record")
    if type(value.get("generation")) is not int or value["generation"] < 1:
        raise GuardError("invalid_sandbox_job_record")
    if (
        not isinstance(value.get("operation_id"), str)
        or not value["operation_id"]
        or len(value["operation_id"]) > 160
        or value.get("operation") not in OPERATIONS
    ):
        raise GuardError("invalid_sandbox_job_record")
    for field in (
        "manifest_sha256", "host_request_sha256",
        "source_verification_sha256", "expectation_sha256",
    ):
        if not isinstance(value.get(field), str) or HASH64.fullmatch(value[field]) is None:
            raise GuardError("invalid_sandbox_job_record")
    if type(value.get("launch_count")) is not int or value["launch_count"] < 0:
        raise GuardError("invalid_sandbox_job_record")
    if not isinstance(value.get("reason"), str) or len(value["reason"]) > 240:
        raise GuardError("invalid_sandbox_job_record")
    if value.get("launch_authorized") is not False:
        raise GuardError("sandbox_launch_authority_forbidden")
    if value.get("automatic_retry") is not False:
        raise GuardError("sandbox_retry_authority_forbidden")
    if value.get("automatic_cleanup") is not False:
        raise GuardError("sandbox_cleanup_authority_forbidden")
    if value["state"] == "prepared":
        if value["launch_count"] != 0 or value.get("sandbox_id") is not None:
            raise GuardError("invalid_sandbox_job_record")
        if value.get("result_sha256") is not None:
            raise GuardError("invalid_sandbox_job_record")
    if value["state"] in NO_REPLAY_STATES:
        if value["launch_count"] < 1:
            raise GuardError("invalid_sandbox_job_record")
        if (
            not isinstance(value.get("sandbox_id"), str)
            or not value["sandbox_id"]
            or len(value["sandbox_id"]) > 160
        ):
            raise GuardError("invalid_sandbox_job_record")
        if value.get("result_sha256") is not None:
            raise GuardError("invalid_sandbox_job_record")
    if value["state"] in {"completed", "failed"}:
        if (
            not isinstance(value.get("result_sha256"), str)
            or HASH64.fullmatch(value["result_sha256"]) is None
        ):
            raise GuardError("invalid_sandbox_job_record")
    if value["state"] == "blocked" and value.get("result_sha256") is not None:
        raise GuardError("invalid_sandbox_job_record")
    digest = value.get("job_record_sha256")
    if not isinstance(digest, str) or HASH64.fullmatch(digest) is None:
        raise GuardError("invalid_sandbox_job_record")
    unsigned = {
        key: child for key, child in value.items()
        if key != "job_record_sha256"
    }
    if hashlib.sha256(_canonical(unsigned)).hexdigest() != digest:
        raise GuardError("sandbox_job_record_digest_mismatch")
    return clean(value)
def build_prepared_job(
    *,
    job_manifest,
    host_request,
    source_verification,
    expectation,
):
    manifest = validate_job_manifest(job_manifest)
    request = validate_host_request(host_request)
    expected = validate_result_expectation(expectation)
    rebuilt = build_result_expectation(
        job_manifest=manifest,
        host_request=request,
        source_verification=source_verification,
        wsb_sha256=expected["wsb_sha256"],
    )
    if rebuilt != expected:
        raise GuardError("sandbox_job_expectation_mismatch")
    body = {
        "schema_version": SANDBOX_CONTRACT_VERSION,
        "policy": SANDBOX_POLICY,
        "job_id": manifest["job_id"],
        "work_id": manifest["work_id"],
        "generation": manifest["generation"],
        "operation_id": manifest["operation_id"],
        "operation": manifest["operation"],
        "manifest_sha256": manifest["manifest_sha256"],
        "host_request_sha256": request["host_request_sha256"],
        "source_verification_sha256": expected[
            "source_verification_sha256"
        ],
        "expectation_sha256": expected["expectation_sha256"],
        "state": "prepared",
        "launch_count": 0,
        "sandbox_id": None,
        "result_sha256": None,
        "reason": "os_execution_boundary_unverified",
        "launch_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }
    return _seal(body)


def claim_prepared_job(existing, proposed):
    """Exactly-once identity claim without persistence or launch side effects."""
    proposed = validate_job_record(proposed)
    if proposed["state"] != "prepared":
        raise GuardError("sandbox_proposed_job_not_prepared")
    if existing is None:
        return proposed, True
    current = validate_job_record(existing)
    identity = (
        "job_id", "work_id", "generation", "operation_id", "operation",
        "manifest_sha256", "host_request_sha256",
        "source_verification_sha256", "expectation_sha256",
    )
    if any(current[field] != proposed[field] for field in identity):
        raise GuardError("sandbox_job_identity_conflict")
    return current, False
def assess_launch(record, *, current_generation):
    """Current safety phase never returns allow=true."""
    job = validate_job_record(record)
    if type(current_generation) is not int or current_generation < 1:
        raise GuardError("invalid_current_generation")
    if current_generation != job["generation"]:
        reason = "stale_generation"
    elif job["state"] in NO_REPLAY_STATES:
        reason = "existing_active_or_unknown_no_replay"
    elif job["state"] in TERMINAL_STATES:
        reason = "existing_terminal_no_replay"
    elif job["state"] == "prepared":
        reason = "os_execution_boundary_unverified"
    else:
        reason = "invalid_sandbox_job_state"
    return {
        "job_id": job["job_id"],
        "generation": job["generation"],
        "state": job["state"],
        "allow_launch": False,
        "allow_retry": False,
        "reason": reason,
    }


def _reseal(job):
    body = {
        key: child for key, child in job.items()
        if key != "job_record_sha256"
    }
    return _seal(body)


def reconcile_verified_result(record, result, expectation):
    """Terminal reconciliation only; never creates a new launch."""
    job = validate_job_record(record)
    if job["state"] not in NO_REPLAY_STATES:
        raise GuardError("sandbox_job_not_reconcilable")
    checked = validate_sandbox_result(result, expectation)
    if checked["job_id"] != job["job_id"]:
        raise GuardError("sandbox_job_result_identity_mismatch")
    if checked["generation"] != job["generation"]:
        raise GuardError("sandbox_job_result_identity_mismatch")
    if checked["operation_id"] != job["operation_id"]:
        raise GuardError("sandbox_job_result_identity_mismatch")
    updated = copy.deepcopy(job)
    updated["state"] = checked["state"]
    updated["result_sha256"] = checked["result_sha256"]
    updated["reason"] = "verified_result_receipt"
    updated["launch_authorized"] = False
    updated["automatic_retry"] = False
    updated["automatic_cleanup"] = False
    return _reseal(updated)
