"""Deny-only WCC safety candidate, not an OS sandbox or a recycle implementation.

No shell, filesystem mutation, environment toggle, executor or fallback exists
in this module. Canonical-looking strings are NOT verified filesystem paths.
Install only with the reviewed integration changes and fresh source snapshots.
"""
from __future__ import annotations
import hashlib
import json
from pathlib import PureWindowsPath
import re

POLICY = "chromedex-host-lockdown-20260922-v1"
MUTATIONS = frozenset({"exec", "apply_patch", "process_input"})
PROTECTED = frozenset({".git", ".runtime", ".worktrees", "verification"})
RESERVED = re.compile(r"(?i)^(CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³])(?:\.|$)")

class LockdownError(RuntimeError):
    pass

def public_lockdown_policy():
    """Public non-secret policy projection for Control Room status."""
    return {
        "policy": POLICY,
        "runtime_loaded": True,
        "host_execution_enabled": False,
        "host_mutation_enabled": False,
        "automatic_cleanup_enabled": False,
        "delete_executor_available": False,
        "permanent_delete_available": False,
        "os_boundary_verified": False,
        "boundary": "UNVERIFIED_HOST",
    }


def require_host_boundary(error_type=LockdownError):
    """No caller assertion or configuration value can enable host execution."""
    raise error_type("host_execution_boundary_unverified")

def require_passive_transport(method, params, error_type=LockdownError):
    """Defense in depth for the private Python-to-Node transport only.

    Existing read/poll methods retain their previous validation. Unknown
    shutdown cleanup is denied rather than treated as a passive operation.
    No new backend or workspace may be created through this transport.
    """
    fields = {"hello": set(),
              "read": {"workspace_id", "path", "offset", "limit"},
              "process": {"workspace_id", "session_id", "chars",
                          "yield_time_ms", "max_output_tokens"}}
    if (not isinstance(method, str) or method not in fields
            or not isinstance(params, dict) or set(params) - fields[method]):
        raise error_type("host_mutation_disabled")
    if method == "process" and params.get("chars") != "":
        raise error_type("host_mutation_disabled")

def quarantine_claim(state, operation, created, *, scope_root=""):
    """Persist new accepted operations as BLOCKED; never return submit=True.

    Called AFTER the existing GatewayState claim has checked generation,
    operation identity and payload hash. Existing operations remain untouched,
    including uncertain receipts. Persistence errors propagate, not execute.
    """
    if type(created) is not bool or not isinstance(operation, dict):
        raise LockdownError("invalid_lockdown_claim")
    if not created:
        return operation, False
    if (operation.get("state") != "accepted"
            or operation.get("tool") not in MUTATIONS
            or not isinstance(operation.get("payload_sha256"), str)
            or not re.fullmatch("[a-f0-9]{64}", operation["payload_sha256"])
            or not isinstance(scope_root, str)):
        raise LockdownError("invalid_lockdown_claim")
    audit = {"policy": POLICY, "boundary": "UNVERIFIED_HOST",
             "requested_tool": operation["tool"],
             "request_payload_sha256": operation["payload_sha256"],
             "scope_root_sha256": hashlib.sha256(scope_root.encode("utf8")).hexdigest(),
             "requested_scope": "registered_work_root_not_reverified",
             "final_argv": [], "final_cwd": None, "final_target": None,
             "final_target_verified": False, "dispatched": False,
             "execution_account": None, "execution_elevation": None,
             "identity_status": "no_execution_started",
             "outcome": "blocked_before_backend_contact",
             "cancelled": False, "partial_side_effect": False,
             "restore_receipt": None}
    public = {"state": "blocked", "operation_id": operation["operation_id"],
              "reason": "host_execution_boundary_unverified"}
    # GatewayState persists extra fields and a transition event in its SQLite tx.
    # It also rechecks the current generation inside that transaction.
    updated = state.transition_operation(
        operation["id"], {"accepted"}, "blocked", public_result=public,
        reason=public["reason"], execution_audit=audit)
    return updated, False

def _lexical_windows_path(value):
    if not isinstance(value, str) or not re.match(r"^[A-Za-z]:[\\/]", value):
        raise LockdownError("ambiguous_or_nonlocal_path")
    try:
        too_long = len(value.encode("utf-16-le")) // 2 > 32760
    except UnicodeError:
        raise LockdownError("invalid_path_encoding") from None
    if too_long or any(ord(ch) < 32 or ord(ch) == 127 for ch in value):
        raise LockdownError("invalid_path_length_or_control")
    tail = value[3:].replace("/", "\\")
    if not tail:
        raise LockdownError("drive_root_protected")
    parts = tail.split("\\")
    for part in parts:
        if (not part or part in {".", ".."} or part[-1] in " ."
                or any(ch in part for ch in '\\/:*?"<>|~') or RESERVED.match(part)):
            raise LockdownError("ambiguous_path_component")
    return PureWindowsPath(value[0].upper() + ":\\", *parts)

def review_recycle_request(request, project_root):
    """Structured deletion API, deliberately BLOCKED even for valid strings.

    The function does NOT stat paths or trust caller-provided link/identity
    claims. Count, size, final handle path and restoration are unknown, not 0.
    Real reparse/TOCTOU/Recycle Bin tests are pending, not simulated successes.
    """
    result = {"state": "blocked", "reason": "invalid_recycle_request",
              "policy": POLICY, "executor_available": False,
              "permanent_fallback": False, "lexical_targets": [],
              "final_target_verified": False, "item_count": None,
              "total_bytes": None, "restore_receipt": None}
    if (not isinstance(request, dict) or set(request) != {"paths"}
            or not isinstance(request["paths"], list)
            or not 1 <= len(request["paths"]) <= 256):
        return result
    try:
        root = _lexical_windows_path(project_root)
        root_parts = tuple(part.casefold() for part in root.parts)
        selected = []
        for value in request["paths"]:
            path = _lexical_windows_path(value)
            parts = tuple(part.casefold() for part in path.parts)
            if len(parts) <= len(root_parts) or parts[:len(root_parts)] != root_parts:
                raise LockdownError("outside_or_protected_root")
            if parts[len(root_parts)] in PROTECTED:
                raise LockdownError("protected_evidence_or_runtime")
            if any(parts[:len(old)] == old or old[:len(parts)] == parts for old in selected):
                raise LockdownError("ambiguous_target_set")
            selected.append(parts)
            result["lexical_targets"].append(str(path))
    except LockdownError as exc:
        result["reason"] = str(exc)
        result["lexical_targets"] = []
        return result
    result["reason"] = "recycle_backend_unverified"
    return result

def deny_backend_start(state, work_id, generation, error_type=LockdownError):
    """Durable rejection before backend factories, directories or subprocesses.

    The existing GatewayState event transaction validates current generation.
    An unavailable audit store also blocks startup; there is no fallback.
    """
    detail = {"policy": POLICY, "dispatched": False, "final_argv": [],
              "final_cwd": None, "final_target": None,
              "execution_account": None, "execution_elevation": None,
              "identity_status": "no_execution_started",
              "outcome": "blocked_before_backend_factory"}
    state.record_tool_event(
        work_id, generation, operation_id="workspace-open:host-lockdown",
        capability="workspace_open", phase="blocked", outcome="error",
        backend_instance_id=None, backend_workspace_id=None,
        backend_session_id=None,
        detail=json.dumps(detail, separators=(",", ":")))
    require_host_boundary(error_type)
