"""Pure Sandbox outbox/result receipt contracts for ChromeDEX.

No filesystem, process, Sandbox, network, registry, or deletion operation is
performed here. All result data is untrusted until these validators pass.
"""
from __future__ import annotations

import hashlib
import json
import math
from pathlib import PurePosixPath
import re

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


MAX_LOG_BYTES = 16 * 1024 * 1024
MAX_ARTIFACTS = 256
MAX_ARTIFACT_BYTES = 256 * 1024 * 1024
MAX_DURATION_SECONDS = 24 * 60 * 60
RESULT_STATES = frozenset({"completed", "failed"})
ARTIFACT_KINDS = frozenset({"patch", "build", "report", "other"})
RESULT_FIELDS = frozenset(
    {
        "schema_version", "policy", "job_id", "work_id", "generation",
        "operation_id", "operation", "expectation_sha256", "manifest_sha256",
        "host_request_sha256", "source_verification_sha256",
        "source_sha256", "source_bundle_sha256",
        "toolchain_sha256", "wsb_sha256", "state", "started_at",
        "finished_at", "exit_code", "stdout", "stderr", "artifacts",
        "host_apply_authorized", "host_delete_authorized",
        "automatic_cleanup", "result_sha256",
    }
)
DESCRIPTOR_FIELDS = frozenset({"path", "size", "sha256", "truncated"})
ARTIFACT_FIELDS = frozenset({"path", "size", "sha256", "kind"})
SOURCE_VERIFICATION_FIELDS = frozenset(
    {
        "schema_version", "policy", "job_id", "host_request_sha256",
        "contract_manifest_sha256", "contract_source_sha256",
        "source_bundle_sha256", "source_file_count", "source_bytes",
        "input_final_path_sha256", "input_volume_serial", "input_file_index",
        "outbox_final_path_sha256", "outbox_volume_serial", "outbox_file_index",
        "jobs_root_final_path_sha256", "job_root_final_path_sha256",
        "job_root_volume_serial", "job_root_file_index",
        "source_reparse_verified", "input_reparse_verified",
        "outbox_reparse_verified", "outbox_empty_verified",
        "host_paths_final_verified", "launch_authorized",
        "automatic_cleanup", "verification_sha256",
    }
)
RESERVED = re.compile(
    r"(?i)^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\.|$)"
)
def _canonical(value):
    try:
        raw = json.dumps(
            value,
            ensure_ascii=False,
            sort_keys=True,
            separators=(",", ":"),
            allow_nan=False,
        ).encode("utf8")
    except (TypeError, ValueError, UnicodeError) as exc:
        raise GuardError("invalid_sandbox_receipt") from exc
    if len(raw) > 512 * 1024:
        raise GuardError("sandbox_receipt_too_large")
    return raw


def _sha(value, code="invalid_sandbox_receipt"):
    if not isinstance(value, str) or HASH64.fullmatch(value) is None:
        raise GuardError(code)
    return value


def _relative_outbox_path(value, *, prefix=None):
    if not isinstance(value, str) or not 1 <= len(value) <= 240:
        raise GuardError("invalid_sandbox_outbox_path")
    if "\\" in value or value.startswith("/") or ":" in value:
        raise GuardError("invalid_sandbox_outbox_path")
    path = PurePosixPath(value)
    if path.as_posix() != value:
        raise GuardError("invalid_sandbox_outbox_path")
    parts = path.parts
    if not parts or any(
        part in {"", ".", ".."}
        or part[-1] in {" ", "."}
        or RESERVED.match(part)
        or any(ord(ch) < 32 or ord(ch) == 127 for ch in part)
        for part in parts
    ):
        raise GuardError("invalid_sandbox_outbox_path")
    if prefix is not None and (
        len(parts) < 2 or parts[0].casefold() != prefix.casefold()
    ):
        raise GuardError("invalid_sandbox_outbox_path")
    return path.as_posix()


def _exact_fields(value, expected, code):
    if not isinstance(value, dict) or set(value) != expected:
        raise GuardError(code)
    return value


def _descriptor(value, expected_path):
    value = _exact_fields(
        value, DESCRIPTOR_FIELDS, "invalid_sandbox_log_descriptor"
    )
    path = _relative_outbox_path(value["path"])
    if path != expected_path:
        raise GuardError("sandbox_log_path_mismatch")
    size = value["size"]
    if type(size) is not int or not 0 <= size <= MAX_LOG_BYTES:
        raise GuardError("sandbox_log_size_invalid")
    _sha(value["sha256"], "sandbox_log_hash_invalid")
    if type(value["truncated"]) is not bool:
        raise GuardError("sandbox_log_descriptor_invalid")
    return clean(value)
def _artifact(value):
    value = _exact_fields(
        value, ARTIFACT_FIELDS, "invalid_sandbox_artifact_descriptor"
    )
    path = _relative_outbox_path(value["path"], prefix="artifacts")
    size = value["size"]
    if type(size) is not int or not 0 <= size <= MAX_ARTIFACT_BYTES:
        raise GuardError("sandbox_artifact_size_invalid")
    _sha(value["sha256"], "sandbox_artifact_hash_invalid")
    if value["kind"] not in ARTIFACT_KINDS:
        raise GuardError("sandbox_artifact_kind_invalid")
    return clean({**value, "path": path})


def _finite_time(value, code):
    if type(value) not in {int, float} or not math.isfinite(value) or value < 0:
        raise GuardError(code)
    return float(value)


def validate_source_verification(value):
    """Validate a host-verification receipt without authorizing launch."""
    if (
        not isinstance(value, dict)
        or set(value) != SOURCE_VERIFICATION_FIELDS
    ):
        raise GuardError("invalid_source_verification")
    if value.get("schema_version") != SANDBOX_CONTRACT_VERSION:
        raise GuardError("invalid_source_verification")
    if value.get("policy") != SANDBOX_POLICY:
        raise GuardError("invalid_source_verification")
    if not isinstance(value.get("job_id"), str) or HEX32.fullmatch(value["job_id"]) is None:
        raise GuardError("invalid_source_verification")
    for field in (
        "host_request_sha256", "contract_manifest_sha256",
        "contract_source_sha256", "source_bundle_sha256",
        "input_final_path_sha256", "outbox_final_path_sha256",
        "jobs_root_final_path_sha256", "job_root_final_path_sha256",
        "verification_sha256",
    ):
        _sha(value[field], "invalid_source_verification")
    for field in (
        "source_file_count", "source_bytes", "input_volume_serial",
        "input_file_index", "outbox_volume_serial", "outbox_file_index",
        "job_root_volume_serial", "job_root_file_index",
    ):
        if type(value[field]) is not int or value[field] < 0:
            raise GuardError("invalid_source_verification")
    for field in (
        "host_paths_final_verified",
        "source_reparse_verified",
        "input_reparse_verified",
        "outbox_reparse_verified",
        "outbox_empty_verified",
    ):
        if value.get(field) is not True:
            raise GuardError("source_verification_incomplete")
    if value.get("launch_authorized") is not False:
        raise GuardError("source_verification_authority_invalid")
    if value.get("automatic_cleanup") is not False:
        raise GuardError("source_verification_authority_invalid")
    unsigned = {
        key: child for key, child in value.items()
        if key != "verification_sha256"
    }
    expected = hashlib.sha256(_canonical(unsigned)).hexdigest()
    if value["verification_sha256"] != expected:
        raise GuardError("source_verification_digest_mismatch")
    return clean(value)


def _effective_toolchain_sha256(manifest):
    direct = manifest["toolchain_sha256"]
    if direct is not None:
        return direct
    payload = manifest.get("payload")
    if not isinstance(payload, dict):
        return None
    if (
        manifest.get("operation") == "python_tests"
        and payload.get("scope") == "phase_d_wcc_selftest_v1"
        and payload.get("toolchain_delivery") == "embedded_input"
    ):
        return _sha(
            payload.get("embedded_toolchain_sha256"),
            "invalid_toolchain_digest",
        )
    if (
        manifest.get("operation") == "build_registered"
        and payload.get("workflow_contract")
        == "registered_production_build_v1"
        and payload.get("runner") == "python_pillow_cli_v1"
        and payload.get("toolchain_delivery") == "embedded_input"
        and payload.get("dependency_delivery") == "embedded_input"
        and payload.get("review_only") is True
    ):
        _sha(
            payload.get("embedded_dependency_sha256"),
            "invalid_toolchain_digest",
        )
        return _sha(
            payload.get("embedded_toolchain_sha256"),
            "invalid_toolchain_digest",
        )
    if (
        manifest.get("operation") == "build_registered"
        and payload.get("scope") == "production_gba_test2p_repro_v1"
        and payload.get("toolchain_delivery") == "embedded_input"
        and payload.get("pillow_delivery") == "embedded_input"
        and payload.get("review_only") is True
    ):
        _sha(
            payload.get("embedded_pillow_sha256"),
            "invalid_toolchain_digest",
        )
        return _sha(
            payload.get("embedded_toolchain_sha256"),
            "invalid_toolchain_digest",
        )
    return None


def build_result_expectation(
    *,
    job_manifest,
    host_request,
    source_verification,
    wsb_sha256,
):
    """Bind one future result to the exact reviewed host-side inputs."""
    manifest = validate_job_manifest(job_manifest)
    request = validate_host_request(host_request)
    if request["job_id"] != manifest["job_id"]:
        raise GuardError("sandbox_expectation_identity_mismatch")
    if request["manifest_sha256"] != manifest["manifest_sha256"]:
        raise GuardError("sandbox_expectation_identity_mismatch")
    if (
        not isinstance(source_verification, dict)
        or set(source_verification) != SOURCE_VERIFICATION_FIELDS
    ):
        raise GuardError("invalid_source_verification")
    if source_verification.get("schema_version") != SANDBOX_CONTRACT_VERSION:
        raise GuardError("invalid_source_verification")
    if source_verification.get("policy") != SANDBOX_POLICY:
        raise GuardError("invalid_source_verification")
    if source_verification["job_id"] != manifest["job_id"]:
        raise GuardError("sandbox_expectation_identity_mismatch")
    if source_verification["host_request_sha256"] != request["host_request_sha256"]:
        raise GuardError("sandbox_expectation_identity_mismatch")
    if source_verification["contract_manifest_sha256"] != manifest["manifest_sha256"]:
        raise GuardError("sandbox_expectation_identity_mismatch")
    if source_verification["contract_source_sha256"] != manifest["source_sha256"]:
        raise GuardError("sandbox_expectation_identity_mismatch")
    for field in (
        "host_paths_final_verified",
        "source_reparse_verified",
        "input_reparse_verified",
        "outbox_reparse_verified",
        "outbox_empty_verified",
    ):
        if source_verification.get(field) is not True:
            raise GuardError("source_verification_incomplete")
    if source_verification.get("launch_authorized") is not False:
        raise GuardError("source_verification_authority_invalid")
    if source_verification.get("automatic_cleanup") is not False:
        raise GuardError("source_verification_authority_invalid")
    source_bundle_sha256 = _sha(
        source_verification["source_bundle_sha256"],
        "invalid_source_verification",
    )
    for field in (
        "input_final_path_sha256", "outbox_final_path_sha256",
        "jobs_root_final_path_sha256", "job_root_final_path_sha256",
    ):
        _sha(source_verification[field], "invalid_source_verification")
    for field in (
        "source_file_count", "source_bytes", "input_volume_serial",
        "input_file_index", "outbox_volume_serial", "outbox_file_index",
        "job_root_volume_serial", "job_root_file_index",
    ):
        if type(source_verification[field]) is not int or source_verification[field] < 0:
            raise GuardError("invalid_source_verification")
    verification_sha256 = _sha(
        source_verification["verification_sha256"],
        "invalid_source_verification",
    )
    verification_unsigned = {
        key: child for key, child in source_verification.items()
        if key != "verification_sha256"
    }
    if hashlib.sha256(_canonical(verification_unsigned)).hexdigest() != verification_sha256:
        raise GuardError("source_verification_digest_mismatch")
    _sha(wsb_sha256, "invalid_wsb_digest")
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
        "source_verification_sha256": verification_sha256,
        "source_sha256": manifest["source_sha256"],
        "source_bundle_sha256": source_bundle_sha256,
        "toolchain_sha256": _effective_toolchain_sha256(manifest),
        "wsb_sha256": wsb_sha256,
        "stdout_path": "stdout.log",
        "stderr_path": "stderr.log",
        "result_path": "result.json",
        "artifact_prefix": "artifacts/",
        "host_apply_authorized": False,
        "host_delete_authorized": False,
        "automatic_cleanup": False,
    }
    digest = hashlib.sha256(_canonical(body)).hexdigest()
    return {**body, "expectation_sha256": digest}


def validate_result_expectation(value):
    if not isinstance(value, dict):
        raise GuardError("invalid_sandbox_expectation")
    required = {
        "schema_version", "policy", "job_id", "work_id", "generation",
        "operation_id", "operation", "manifest_sha256",
        "host_request_sha256", "source_verification_sha256",
        "source_sha256", "source_bundle_sha256",
        "toolchain_sha256", "wsb_sha256", "stdout_path", "stderr_path",
        "result_path", "artifact_prefix", "host_apply_authorized",
        "host_delete_authorized", "automatic_cleanup", "expectation_sha256",
    }
    if set(value) != required:
        raise GuardError("invalid_sandbox_expectation")
    if value["schema_version"] != SANDBOX_CONTRACT_VERSION:
        raise GuardError("invalid_sandbox_expectation")
    if value["policy"] != SANDBOX_POLICY:
        raise GuardError("invalid_sandbox_expectation")
    if not isinstance(value["job_id"], str) or HEX32.fullmatch(value["job_id"]) is None:
        raise GuardError("invalid_sandbox_expectation")
    if not isinstance(value["work_id"], str) or HEX32.fullmatch(value["work_id"]) is None:
        raise GuardError("invalid_sandbox_expectation")
    if type(value["generation"]) is not int or value["generation"] < 1:
        raise GuardError("invalid_sandbox_expectation")
    if (
        not isinstance(value["operation_id"], str)
        or not value["operation_id"]
        or len(value["operation_id"]) > 160
    ):
        raise GuardError("invalid_sandbox_expectation")
    if value["operation"] not in OPERATIONS:
        raise GuardError("invalid_sandbox_expectation")
    for key in (
        "manifest_sha256", "host_request_sha256",
        "source_verification_sha256", "source_sha256",
        "source_bundle_sha256", "wsb_sha256", "expectation_sha256",
    ):
        _sha(value[key], "invalid_sandbox_expectation")
    toolchain = value["toolchain_sha256"]
    if toolchain is not None:
        _sha(toolchain, "invalid_sandbox_expectation")
    if value["stdout_path"] != "stdout.log":
        raise GuardError("invalid_sandbox_expectation")
    if value["stderr_path"] != "stderr.log":
        raise GuardError("invalid_sandbox_expectation")
    if value["result_path"] != "result.json":
        raise GuardError("invalid_sandbox_expectation")
    if value["artifact_prefix"] != "artifacts/":
        raise GuardError("invalid_sandbox_expectation")
    for field in (
        "host_apply_authorized",
        "host_delete_authorized",
        "automatic_cleanup",
    ):
        if value[field] is not False:
            raise GuardError("sandbox_result_authority_forbidden")
    unsigned = {
        key: child for key, child in value.items()
        if key != "expectation_sha256"
    }
    expected = hashlib.sha256(_canonical(unsigned)).hexdigest()
    if value["expectation_sha256"] != expected:
        raise GuardError("sandbox_expectation_digest_mismatch")
    return clean(value)
def validate_sandbox_result(value, expectation):
    """Validate untrusted result metadata; does not read any outbox file."""
    expected = validate_result_expectation(expectation)
    value = _exact_fields(
        value, RESULT_FIELDS, "invalid_sandbox_result"
    )
    identity_fields = (
        "job_id", "work_id", "generation", "operation_id", "operation",
        "manifest_sha256", "host_request_sha256",
        "source_verification_sha256", "source_sha256",
        "source_bundle_sha256", "toolchain_sha256", "wsb_sha256",
    )
    for field in identity_fields:
        if value.get(field) != expected.get(field):
            raise GuardError("sandbox_result_identity_mismatch")
    if value.get("schema_version") != SANDBOX_CONTRACT_VERSION:
        raise GuardError("invalid_sandbox_result")
    if value.get("policy") != SANDBOX_POLICY:
        raise GuardError("invalid_sandbox_result")
    if value.get("expectation_sha256") != expected["expectation_sha256"]:
        raise GuardError("sandbox_result_identity_mismatch")
    for field in (
        "host_apply_authorized",
        "host_delete_authorized",
        "automatic_cleanup",
    ):
        if value.get(field) is not False:
            raise GuardError("sandbox_result_authority_forbidden")

    state = value.get("state")
    if state not in RESULT_STATES:
        raise GuardError("sandbox_result_state_invalid")
    exit_code = value.get("exit_code")
    if type(exit_code) is not int or not -(2**31) <= exit_code < 2**31:
        raise GuardError("sandbox_result_exit_code_invalid")
    if (state == "completed") != (exit_code == 0):
        raise GuardError("sandbox_result_state_exit_mismatch")

    started = _finite_time(value.get("started_at"), "sandbox_result_time_invalid")
    finished = _finite_time(
        value.get("finished_at"), "sandbox_result_time_invalid"
    )
    if finished < started or finished - started > MAX_DURATION_SECONDS:
        raise GuardError("sandbox_result_time_invalid")

    stdout = _descriptor(value.get("stdout"), expected["stdout_path"])
    stderr = _descriptor(value.get("stderr"), expected["stderr_path"])
    artifacts_raw = value.get("artifacts")
    if not isinstance(artifacts_raw, list) or len(artifacts_raw) > MAX_ARTIFACTS:
        raise GuardError("sandbox_artifact_count_invalid")
    artifacts = [_artifact(item) for item in artifacts_raw]
    paths = [item["path"].casefold() for item in artifacts]
    if len(paths) != len(set(paths)):
        raise GuardError("sandbox_artifact_path_duplicate")
    total = sum(item["size"] for item in artifacts)
    if total > MAX_ARTIFACT_BYTES:
        raise GuardError("sandbox_artifact_total_size_invalid")

    result_sha256 = _sha(
        value.get("result_sha256"), "sandbox_result_hash_invalid"
    )
    unsigned = {
        key: child for key, child in value.items()
        if key != "result_sha256"
    }
    expected_hash = hashlib.sha256(_canonical(unsigned)).hexdigest()
    if result_sha256 != expected_hash:
        raise GuardError("sandbox_result_digest_mismatch")
    return clean(
        {
            **value,
            "stdout": stdout,
            "stderr": stderr,
            "artifacts": artifacts,
        }
    )
