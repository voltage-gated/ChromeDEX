"""Pure Queue/Planner contracts for ChromeDEX.

This module has no filesystem, subprocess, network, database, browser, or tool
side effects. A planner proposal is advisory data only and cannot authorize or
dispatch execution.
"""
from __future__ import annotations

import hashlib
import json
import re

from .safety import GuardError, clean

PLANNER_SCHEMA_VERSION = 1
LANES = frozenset("ABCDEF")
ROLES = frozenset({"MAIN", "WORKER", "REVIEWER", "E2E"})
CAPABILITIES = frozenset(
    {"read", "write", "shell", "process", "checkpoint", "emulator"}
)
PROPOSAL_STATES = frozenset({"prepared", "superseded", "accepted_for_review"})
FORBIDDEN_EXECUTION_KEYS = frozenset(
    {
        "argv", "command", "cmd", "patch", "stdin", "chars", "pid",
        "process_handle", "backend_session_id", "delete", "remove",
        "unlink", "tool_call", "dispatch", "execute",
    }
)
HEX32 = re.compile(r"^[a-f0-9]{32}$")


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
        raise GuardError("invalid_planner_payload") from exc
    if len(raw) > 256 * 1024:
        raise GuardError("planner_payload_too_large")
    return raw
def _reject_execution_fields(value, path="root"):
    if isinstance(value, dict):
        for key, child in value.items():
            if not isinstance(key, str):
                raise GuardError("invalid_planner_payload")
            if key.casefold() in FORBIDDEN_EXECUTION_KEYS:
                raise GuardError("planner_execution_field_forbidden", path + "." + key)
            _reject_execution_fields(child, path + "." + key)
    elif isinstance(value, list):
        for index, child in enumerate(value):
            _reject_execution_fields(child, f"{path}[{index}]")


def planner_payload_sha256(value):
    _reject_execution_fields(value)
    return hashlib.sha256(_canonical(value)).hexdigest()


def queue_projection(public_state):
    """Project current public Work state into a read-only Queue view."""
    if not isinstance(public_state, dict):
        raise GuardError("invalid_control_room_state")
    works = public_state.get("works")
    if not isinstance(works, list):
        raise GuardError("invalid_control_room_state")

    rows = []
    for work in works:
        if not isinstance(work, dict):
            raise GuardError("invalid_control_room_state")
        work_id = work.get("id")
        generation = work.get("generation")
        lane = work.get("lane")
        role = work.get("role")
        if not isinstance(work_id, str) or HEX32.fullmatch(work_id) is None:
            raise GuardError("invalid_queue_work")
        if type(generation) is not int or generation < 1 or lane not in LANES:
            raise GuardError("invalid_queue_work")
        if role not in ROLES:
            raise GuardError("invalid_queue_work")
        checkpoint = work.get("checkpoint") or {}
        if not isinstance(checkpoint, dict):
            raise GuardError("invalid_queue_work")
        active_states = {
            run.get("status")
            for run in (work.get("runs") or [])
            if isinstance(run, dict)
        }
        if "unknown" in active_states:
            queue_state = "blocked_unknown"
        elif active_states & {"accepted", "running"}:
            queue_state = "active"
        elif work.get("session_state") == "awaiting_attach":
            queue_state = "awaiting_attach"
        else:
            queue_state = "ready"

        rows.append(
            {
                "work_id": work_id,
                "project_id": work.get("project_id"),
                "generation": generation,
                "lane": lane,
                "role": role,
                "title": str(work.get("title") or "")[:160],
                "primary": str(work.get("primary") or "")[:16],
                "goal": str(work.get("goal") or "")[:8000],
                "next_action": str(checkpoint.get("next_action") or "")[:8000],
                "queue_state": queue_state,
                "managed": work.get("managed") is True,
            }
        )

    return sorted(rows, key=lambda row: row["lane"])


def prepare_planner_proposal(
    queue_item,
    *,
    suggested_lane,
    rationale,
    required_capabilities=None,
):
    """Create deterministic advisory data. It never changes a Work or Lane."""
    if not isinstance(queue_item, dict):
        raise GuardError("invalid_planner_queue_item")
    required = set(
        queue_item.keys()
    ) >= {"work_id", "generation", "lane", "queue_state", "goal"}
    if not required:
        raise GuardError("invalid_planner_queue_item")
    if (
        not isinstance(queue_item["work_id"], str)
        or HEX32.fullmatch(queue_item["work_id"]) is None
        or type(queue_item["generation"]) is not int
        or queue_item["generation"] < 1
        or queue_item["lane"] not in LANES
    ):
        raise GuardError("invalid_planner_queue_item")
    if suggested_lane is not None and suggested_lane not in LANES:
        raise GuardError("invalid_planner_lane")
    if not isinstance(rationale, str) or not rationale.strip():
        raise GuardError("invalid_planner_rationale")
    if len(rationale.encode("utf8")) > 8000:
        raise GuardError("invalid_planner_rationale")

    capabilities = sorted(set(required_capabilities or []))
    if any(capability not in CAPABILITIES for capability in capabilities):
        raise GuardError("invalid_planner_capability")

    body = {
        "schema_version": PLANNER_SCHEMA_VERSION,
        "kind": "lane_plan",
        "state": "prepared",
        "work_id": queue_item["work_id"],
        "generation": queue_item["generation"],
        "current_lane": queue_item["lane"],
        "suggested_lane": suggested_lane,
        "queue_state": queue_item["queue_state"],
        "goal": str(queue_item.get("goal") or "")[:8000],
        "required_capabilities": capabilities,
        "rationale": rationale.strip(),
        "execution_authorized": False,
        "mutation_authorized": False,
        "deletion_authorized": False,
    }
    safe_body = clean(body)
    _reject_execution_fields(safe_body)
    digest = hashlib.sha256(_canonical(safe_body)).hexdigest()
    return {
        **safe_body,
        "proposal_id": digest[:32],
        "proposal_sha256": digest,
    }


def planner_public_policy():
    """Public, non-authorizing planner capability description."""
    return {
        "schema_version": PLANNER_SCHEMA_VERSION,
        "mode": "proposal_only",
        "queue_persistence": "projection_only",
        "execution_authorized": False,
        "mutation_authorized": False,
        "deletion_authorized": False,
        "automatic_dispatch": False,
        "host_boundary": "unverified",
    }


def validate_planner_proposal(value):
    if not isinstance(value, dict):
        raise GuardError("invalid_planner_proposal")
    _reject_execution_fields(value)
    if value.get("schema_version") != PLANNER_SCHEMA_VERSION:
        raise GuardError("invalid_planner_proposal")
    if value.get("kind") != "lane_plan" or value.get("state") not in PROPOSAL_STATES:
        raise GuardError("invalid_planner_proposal")
    if value.get("execution_authorized") is not False:
        raise GuardError("planner_execution_authority_forbidden")
    if value.get("mutation_authorized") is not False:
        raise GuardError("planner_execution_authority_forbidden")
    if value.get("deletion_authorized") is not False:
        raise GuardError("planner_execution_authority_forbidden")
    proposal_id = value.get("proposal_id")
    proposal_sha256 = value.get("proposal_sha256")
    if not isinstance(proposal_id, str) or HEX32.fullmatch(proposal_id) is None:
        raise GuardError("invalid_planner_proposal")
    if (
        not isinstance(proposal_sha256, str)
        or not re.fullmatch(r"[a-f0-9]{64}", proposal_sha256)
    ):
        raise GuardError("invalid_planner_proposal")

    unsigned = {
        key: child
        for key, child in value.items()
        if key not in {"proposal_id", "proposal_sha256"}
    }
    expected = hashlib.sha256(_canonical(unsigned)).hexdigest()
    if proposal_id != expected[:32] or proposal_sha256 != expected:
        raise GuardError("planner_proposal_digest_mismatch")
    return clean(value)
