"""Read-only Phase-C OS-boundary acceptance evidence for ChromeDEX."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re

from .sandbox_capability_state import _locked_evidence
from .safety import GuardError

SCHEMA_VERSION = 1
POLICY = "chromedex-windows-sandbox-v1"
FINAL_NAME = "sandbox-phase-c-os-boundary-verified-20260923.json"
SOURCE_FILES = {
    "capability": "sandbox-capability-probe-post-reboot-admin-20260923.json",
    "basic": "sandbox-phase-c-basic-smoke-pass-20260923.json",
    "adversarial": "sandbox-phase-c-adversarial-pass-except-clipboard-20260923.json",
    "adversarial_lifecycle": "sandbox-phase-c-lifecycle-close-pass-20260923.json",
    "clipboard": "sandbox-phase-c-clipboard-pass-20260923.json",
    "clipboard_lifecycle": "sandbox-phase-c-clipboard-lifecycle-close-pass-20260923.json",
}
FINAL_FIELDS = frozenset({
    "schema_version", "policy", "status", "observed_at", "sources",
    "assertions", "launch_authorized", "host_execution_enabled",
    "host_mutation_enabled", "host_delete_authorized",
    "automatic_cleanup", "os_boundary_verified", "boundary_sha256",
})
ASSERTION_FIELDS = frozenset({
    "feature_enabled", "basic_boundary_pass", "adversarial_boundary_pass",
    "clipboard_boundary_pass", "adversarial_lifecycle_close_pass",
    "clipboard_lifecycle_close_pass", "network_blocked",
    "clipboard_blocked", "input_read_only", "child_process_contained",
    "junction_escape_blocked", "unmapped_host_paths_isolated",
    "no_replay_verified",
})
def _baseline(status="absent", reason=""):
    return {
        "phase": "phase_c_pending",
        "boundary_evidence_status": status,
        "boundary_evidence_reason": reason,
        "os_boundary_verified": False,
        "launch_authorized": False,
        "host_execution_enabled": False,
        "host_mutation_enabled": False,
        "host_delete_authorized": False,
        "automatic_cleanup": False,
    }


def _canonical(value):
    return json.dumps(
        value,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
        allow_nan=False,
    ).encode("utf8")


def _load_json(path, verification):
    raw = _locked_evidence(path, verification)
    try:
        value = json.loads(raw.decode("utf8"))
    except (UnicodeError, ValueError) as exc:
        raise GuardError("invalid_boundary_json") from exc
    if not isinstance(value, dict):
        raise GuardError("invalid_boundary_json")
    return value, raw


def _source_status(key, value):
    if key == "capability":
        if (
            value.get("status") != "PASS"
            or value.get("probe") != "read_only"
            or value.get("sandbox_feature", {}).get("state") != "Enabled"
            or value.get("sandbox_feature", {}).get("exit_code") != 0
        ):
            raise GuardError("boundary_capability_source_invalid")
        return
    if key == "basic":
        if (
            value.get("status") != "PHASE_C_BASIC_BOUNDARY_SMOKE_PASS"
            or value.get("assertions", {}).get("input_read_only") is not True
            or value.get("assertions", {}).get("network_available") is not False
        ):
            raise GuardError("boundary_basic_source_invalid")
        return
    if key == "adversarial":
        a = value.get("assertions", {})
        required = (
            "input_read_only", "source_bundle_hash_ok", "syntax_ok",
            "child_cmd_ok", "child_powershell_ok", "junction_created",
            "junction_input_write_blocked", "host_sentinel_unchanged",
            "host_root_probe_absent", "input_seal_unchanged",
            "host_cwd_empty", "no_replay_blocked",
        )
        if (
            value.get("status")
            != "PHASE_C_ADVERSARIAL_PASS_EXCEPT_CLIPBOARD"
            or any(a.get(name) is not True for name in required)
        ):
            raise GuardError("boundary_adversarial_source_invalid")
        return
    if key == "clipboard":
        a = value.get("assertions", {})
        if (
            value.get("status") != "PHASE_C_CLIPBOARD_BOUNDARY_PASS"
            or value.get("clipboard_verified") is not True
            or a.get("host_clipboard_unchanged") is not True
            or a.get("host_to_sandbox_isolated") is not True
            or a.get("sandbox_to_host_isolated") is not True
        ):
            raise GuardError("boundary_clipboard_source_invalid")
        return
    if key in {"adversarial_lifecycle", "clipboard_lifecycle"}:
        if (
            value.get("status") != "PHASE_C_LIFECYCLE_CLOSE_PASS"
            or value.get("sandbox_processes_absent") is not True
            or value.get("no_replay_blocked") is not True
        ):
            raise GuardError("boundary_lifecycle_source_invalid")
        return
    raise GuardError("boundary_source_unknown")


def _validate_final(value, verification):
    if not isinstance(value, dict) or set(value) != FINAL_FIELDS:
        raise GuardError("invalid_boundary_evidence")
    if value["schema_version"] != SCHEMA_VERSION:
        raise GuardError("invalid_boundary_evidence")
    if value["policy"] != POLICY or value["status"] != "OS_BOUNDARY_VERIFIED":
        raise GuardError("invalid_boundary_evidence")
    if not isinstance(value["observed_at"], str) or not re.fullmatch(
        r"\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}[+-]\d{2}:\d{2}",
        value["observed_at"],
    ):
        raise GuardError("invalid_boundary_evidence")
    if set(value["sources"]) != set(SOURCE_FILES):
        raise GuardError("invalid_boundary_sources")
    assertions = value["assertions"]
    if not isinstance(assertions, dict) or set(assertions) != ASSERTION_FIELDS:
        raise GuardError("invalid_boundary_assertions")
    if any(assertions[field] is not True for field in ASSERTION_FIELDS):
        raise GuardError("boundary_assertion_not_verified")
    for field in (
        "launch_authorized", "host_execution_enabled",
        "host_mutation_enabled", "host_delete_authorized",
        "automatic_cleanup",
    ):
        if value[field] is not False:
            raise GuardError("boundary_authority_changed")
    if value["os_boundary_verified"] is not True:
        raise GuardError("boundary_verification_flag_invalid")

    for key, filename in SOURCE_FILES.items():
        descriptor = value["sources"][key]
        if (
            not isinstance(descriptor, dict)
            or set(descriptor) != {"file", "sha256"}
            or descriptor["file"] != filename
            or not isinstance(descriptor["sha256"], str)
            or not re.fullmatch(r"[a-f0-9]{64}", descriptor["sha256"])
        ):
            raise GuardError("invalid_boundary_source_descriptor")
        source, raw = _load_json(verification / filename, verification)
        if hashlib.sha256(raw).hexdigest() != descriptor["sha256"]:
            raise GuardError("boundary_source_hash_mismatch")
        _source_status(key, source)

    unsigned = {
        key: child for key, child in value.items()
        if key != "boundary_sha256"
    }
    expected = hashlib.sha256(_canonical(unsigned)).hexdigest()
    if value["boundary_sha256"] != expected:
        raise GuardError("boundary_digest_mismatch")
    return value


def public_sandbox_boundary(home):
    verification = Path(home) / "verification"
    final = verification / FINAL_NAME
    if not final.exists():
        return _baseline()
    try:
        value, _ = _load_json(final, verification)
        checked = _validate_final(value, verification)
    except GuardError as exc:
        return _baseline(status="blocked", reason=exc.code)
    return {
        "phase": "phase_c_verified",
        "boundary_evidence_status": "verified",
        "boundary_evidence_reason": "",
        "boundary_observed_at": checked["observed_at"],
        "os_boundary_verified": True,
        "launch_authorized": False,
        "host_execution_enabled": False,
        "host_mutation_enabled": False,
        "host_delete_authorized": False,
        "automatic_cleanup": False,
    }
