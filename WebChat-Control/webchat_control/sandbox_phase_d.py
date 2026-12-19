"""Phase-D WCC self-source preparation for the verified Windows Sandbox path.

This module never applies Sandbox output to host source and never stops,
retries, cleans up, or deletes Sandbox jobs. It prepares/validates a fixed
WCC self-test job that is launched only by sandbox_boundary_launch.
"""
from __future__ import annotations

import hashlib
import io
import json
import os
from pathlib import Path, PureWindowsPath
import sqlite3
import sys
import zipfile

from .sandbox_boundary_prepare import (
    BOOTSTRAP_CMD,
    BOOTSTRAP_PS1,
    HOME,
    INPUT_NAMES,
    _association,
    _load_json_file,
    _read_template,
    _sandbox_executable_identity,
    _seal_input,
    _write_exclusive,
)
from .sandbox_contract import (
    SANDBOX_CONTRACT_VERSION,
    SANDBOX_JOBS_ROOT,
    SANDBOX_POLICY,
    TOOLCHAIN_ROOT,
    build_host_request,
    build_job_manifest,
    build_wsb_xml,
)
from .sandbox_job_contract import build_prepared_job
from .sandbox_prepared import _canonical_json, load_prepared_job, persist_prepared_job
from .sandbox_receipt import build_result_expectation
from .sandbox_snapshot import (
    MAX_BYTES,
    MAX_FILES,
    _identity,
    _inside,
    _reject_reparse_chain,
    _same_path,
    _stable_file,
    collect_source,
    prepare_source_bundle,
)
from .safety import GuardError, atomic_json


PHASE_D_PURPOSE = "phase_d_wcc_selftest_v1"
PHASE_D_OPERATION_ID = "phase-d-wcc-selftest-v7"
PHASE_D_MAPPED_OPERATION_IDS = frozenset(
    {
        "phase-d-wcc-selftest-v1",
        "phase-d-wcc-selftest-v2",
        "phase-d-wcc-selftest-v3",
    }
)
PHASE_D_EMBEDDED_OPERATION_IDS = frozenset(
    {
        "phase-d-wcc-selftest-v4",
        "phase-d-wcc-selftest-v5",
        "phase-d-wcc-selftest-v6",
        PHASE_D_OPERATION_ID,
    }
)
PHASE_D_EXCLUDED_SOURCE_FILES = frozenset(
    {
        "docs/HANDOFF.md",
        "docs/NEXT_SESSION_HANDOFF_20260923.md",
    }
)
PHASE_D_OPERATION = "python_tests"
PHASE_D_PAYLOAD = {
    "scope": PHASE_D_PURPOSE,
    "suite": "safe_contract",
    "source": "wcc_self",
    "toolchain_delivery": "embedded_input",
}
PHASE_D_TOOLCHAIN_INPUT_NAME = "toolchain.bundle.zip"
PHASE_D_INPUT_NAMES = INPUT_NAMES + (PHASE_D_TOOLCHAIN_INPUT_NAME,)
EXPECTED_PYTHON = (3, 13, 14)
TOOLCHAIN_NAME = "python-3.13.14-stdlib-v1"
TOOLCHAIN_DIR = Path(TOOLCHAIN_ROOT) / TOOLCHAIN_NAME
TOOLCHAIN_BUNDLE = TOOLCHAIN_DIR / "python-runtime.zip"
MAX_TOOLCHAIN_SOURCE_BYTES = 192 * 1024 * 1024
MAX_TOOLCHAIN_BUNDLE_BYTES = 192 * 1024 * 1024
REQUIRED_TOOLCHAIN_FILES = frozenset(
    {
        "python.exe",
        "python313.dll",
        "Lib/unittest/__init__.py",
        "Lib/sqlite3/__init__.py",
        "DLLs/_sqlite3.pyd",
    }
)


def _canonical(value):
    return json.dumps(
        value,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
        allow_nan=False,
    ).encode("utf8")


def _phase_d_payload(toolchain_sha256):
    if (
        not isinstance(toolchain_sha256, str)
        or len(toolchain_sha256) != 64
        or any(ch not in "0123456789abcdef" for ch in toolchain_sha256)
    ):
        raise GuardError("phase_d_toolchain_digest_invalid")
    return {
        **PHASE_D_PAYLOAD,
        "embedded_toolchain_sha256": toolchain_sha256,
    }


def _legacy_phase_d_payload():
    return {
        "scope": PHASE_D_PURPOSE,
        "suite": "safe_contract",
        "source": "wcc_self",
    }


def _deterministic_job_id(work_id, generation, *, operation_id=None):
    if not isinstance(work_id, str) or len(work_id) != 32:
        raise GuardError("phase_d_work_id_invalid")
    if type(generation) is not int or generation < 1:
        raise GuardError("phase_d_generation_invalid")
    selected_operation_id = operation_id or PHASE_D_OPERATION_ID
    if (
        not isinstance(selected_operation_id, str)
        or not selected_operation_id
        or len(selected_operation_id) > 160
    ):
        raise GuardError("phase_d_operation_id_invalid")
    raw = (
        work_id
        + ":"
        + str(generation)
        + ":"
        + selected_operation_id
        + ":"
        + PHASE_D_PURPOSE
    ).encode("utf8")
    return hashlib.sha256(raw).hexdigest()[:32]


def _phase_d_delivery(operation_id):
    if operation_id in PHASE_D_EMBEDDED_OPERATION_IDS:
        return "embedded_input"
    if operation_id in PHASE_D_MAPPED_OPERATION_IDS:
        return "mapped_host_folder"
    raise GuardError("phase_d_operation_mismatch")


def _current_work(work_id):
    db = HOME / ".runtime" / "control.sqlite3"
    if not db.is_file():
        raise GuardError("phase_d_control_db_missing")
    connection = sqlite3.connect(db.resolve().as_uri() + "?mode=ro", uri=True, timeout=5)
    try:
        connection.execute("PRAGMA query_only=ON")
        row = connection.execute(
            "SELECT data FROM works WHERE id=?",
            (work_id,),
        ).fetchone()
    finally:
        connection.close()
    if row is None:
        raise GuardError("phase_d_work_missing")
    try:
        value = json.loads(row[0])
    except (TypeError, ValueError) as exc:
        raise GuardError("phase_d_work_invalid") from exc
    if not isinstance(value, dict) or value.get("id") != work_id:
        raise GuardError("phase_d_work_invalid")
    generation = value.get("generation")
    if type(generation) is not int or generation < 1:
        raise GuardError("phase_d_work_invalid")
    return {
        "id": work_id,
        "generation": generation,
        "role": value.get("role"),
        "lane": value.get("lane"),
        "root": value.get("root"),
        "session_state": value.get("session_state"),
    }


def _current_source():
    snapshot = collect_source(
        HOME,
        max_files=MAX_FILES,
        max_bytes=MAX_BYTES,
        excluded_relative_files=PHASE_D_EXCLUDED_SOURCE_FILES,
    )
    return {
        "source_sha256": snapshot["content_manifest_sha256"],
        "file_count": snapshot["file_count"],
        "bytes": snapshot["bytes"],
    }


def _toolchain_relative_allowed(relative):
    path = PureWindowsPath(relative)
    parts = tuple(part.casefold() for part in path.parts)
    if not parts:
        return False
    if "__pycache__" in parts:
        return False
    if parts[0] in {"scripts", "tcl", "include", "libs"}:
        return False
    if len(parts) >= 2 and parts[0] == "lib" and parts[1] == "site-packages":
        return False
    if path.suffix.casefold() in {".pyc", ".pdb"}:
        return False
    return True


def _python_source_root():
    if os.name != "nt":
        raise GuardError("phase_d_windows_required")
    if tuple(sys.version_info[:3]) != EXPECTED_PYTHON:
        raise GuardError("phase_d_python_version_mismatch")
    root = Path(sys.base_prefix).absolute()
    executable = Path(sys.executable).absolute()
    if executable.parent != root or executable.name.casefold() != "python.exe":
        raise GuardError("phase_d_python_source_unexpected")
    _reject_reparse_chain(root)
    identity = _identity(root)
    expected = str(PureWindowsPath(root))
    if not _same_path(identity["path"], expected):
        raise GuardError("phase_d_python_source_path_mismatch")
    return root, identity


def _collect_python_toolchain_files():
    root, root_identity = _python_source_root()
    rows = []
    total = 0
    for folder, dirnames, filenames in os.walk(root):
        folder_path = Path(folder)
        _reject_reparse_chain(folder_path)
        relative_folder = folder_path.relative_to(root)
        filtered_dirs = []
        for name in sorted(dirnames, key=str.casefold):
            relative = relative_folder / name
            if _toolchain_relative_allowed(relative):
                filtered_dirs.append(name)
        dirnames[:] = filtered_dirs
        for name in sorted(filenames, key=str.casefold):
            relative = relative_folder / name
            if not _toolchain_relative_allowed(relative):
                continue
            if len(rows) >= 6000:
                raise GuardError("phase_d_toolchain_file_limit")
            data, final, info = _stable_file(
                folder_path / name,
                root_identity["path"],
                MAX_TOOLCHAIN_SOURCE_BYTES - total,
            )
            total += len(data)
            if total > MAX_TOOLCHAIN_SOURCE_BYTES:
                raise GuardError("phase_d_toolchain_size_limit")
            rows.append(
                {
                    "path": PureWindowsPath(relative).as_posix(),
                    "data": data,
                    "size": info["size"],
                    "sha256": hashlib.sha256(data).hexdigest(),
                    "final": final,
                }
            )
    names = {row["path"] for row in rows}
    if not REQUIRED_TOOLCHAIN_FILES.issubset(names):
        raise GuardError("phase_d_toolchain_required_file_missing")
    return rows, total


def prepare_python_toolchain():
    """Create the fixed reviewed Python runtime bundle once; never overwrite."""
    if TOOLCHAIN_DIR.exists():
        return validate_python_toolchain()
    # Collect and validate the host Python source before creating any
    # destination artifact. A read/identity failure therefore leaves no
    # partial WCC-owned toolchain directory behind.
    rows, total = _collect_python_toolchain_files()
    root = Path(TOOLCHAIN_ROOT)
    if not root.exists():
        root.mkdir(exist_ok=False)
    _reject_reparse_chain(root)
    root_identity = _identity(root)
    if not _same_path(root_identity["path"], str(PureWindowsPath(root.absolute()))):
        raise GuardError("phase_d_toolchain_root_mismatch")
    TOOLCHAIN_DIR.mkdir(exist_ok=False)
    _reject_reparse_chain(TOOLCHAIN_DIR)
    with TOOLCHAIN_BUNDLE.open("xb") as raw:
        with zipfile.ZipFile(
            raw,
            "w",
            compression=zipfile.ZIP_DEFLATED,
            compresslevel=6,
            allowZip64=True,
            strict_timestamps=False,
        ) as archive:
            for row in rows:
                info = zipfile.ZipInfo(
                    row["path"],
                    date_time=(1980, 1, 1, 0, 0, 0),
                )
                info.compress_type = zipfile.ZIP_DEFLATED
                info.create_system = 3
                info.external_attr = 0o100644 << 16
                archive.writestr(info, row["data"])
        raw.flush()
        os.fsync(raw.fileno())
    result = validate_python_toolchain()
    result["source_file_count"] = len(rows)
    result["source_bytes"] = total
    return result


def validate_python_toolchain():
    root = Path(TOOLCHAIN_ROOT)
    if not root.is_dir() or not TOOLCHAIN_DIR.is_dir():
        raise GuardError("phase_d_toolchain_missing")
    _reject_reparse_chain(root)
    _reject_reparse_chain(TOOLCHAIN_DIR)
    root_identity = _identity(root)
    tool_identity = _identity(TOOLCHAIN_DIR)
    if not _inside(tool_identity["path"], root_identity["path"], allow_equal=False):
        raise GuardError("phase_d_toolchain_path_escape")
    expected = str(PureWindowsPath(TOOLCHAIN_DIR.absolute()))
    if not _same_path(tool_identity["path"], expected):
        raise GuardError("phase_d_toolchain_path_mismatch")
    with os.scandir(TOOLCHAIN_DIR) as entries:
        names = sorted(entry.name for entry in entries)
    if names != [TOOLCHAIN_BUNDLE.name]:
        raise GuardError("phase_d_toolchain_file_set_invalid")
    data, final, info = _stable_file(
        TOOLCHAIN_BUNDLE,
        tool_identity["path"],
        MAX_TOOLCHAIN_BUNDLE_BYTES,
    )
    if not _same_path(final, str(PureWindowsPath(TOOLCHAIN_BUNDLE.absolute()))):
        raise GuardError("phase_d_toolchain_bundle_path_mismatch")
    digest = hashlib.sha256(data).hexdigest()
    try:
        with zipfile.ZipFile(io.BytesIO(data), "r") as archive:
            members = archive.infolist()
            names = [item.filename for item in members if not item.is_dir()]
            if len(names) != len(set(name.casefold() for name in names)):
                raise GuardError("phase_d_toolchain_archive_duplicate")
            if any(
                not name
                or "\\" in name
                or name.startswith("/")
                or ":" in name
                or ".." in PureWindowsPath(name).parts
                for name in names
            ):
                raise GuardError("phase_d_toolchain_archive_path_invalid")
            if not REQUIRED_TOOLCHAIN_FILES.issubset(set(names)):
                raise GuardError("phase_d_toolchain_required_file_missing")
            bad = archive.testzip()
            if bad is not None:
                raise GuardError("phase_d_toolchain_archive_corrupt", bad)
    except zipfile.BadZipFile as exc:
        raise GuardError("phase_d_toolchain_archive_invalid") from exc
    return {
        "name": TOOLCHAIN_NAME,
        "host_path": tool_identity["path"],
        "bundle_name": TOOLCHAIN_BUNDLE.name,
        "bundle_sha256": digest,
        "bundle_size": info["size"],
        "archive_file_count": len(names),
        "python_version": ".".join(str(part) for part in EXPECTED_PYTHON),
        "read_only_mapping_required": True,
    }


def _read_python_toolchain_bundle(toolchain):
    if not isinstance(toolchain, dict):
        raise GuardError("phase_d_toolchain_invalid")
    tool_identity = _identity(TOOLCHAIN_DIR)
    data, final, info = _stable_file(
        TOOLCHAIN_BUNDLE,
        tool_identity["path"],
        MAX_TOOLCHAIN_BUNDLE_BYTES,
    )
    expected = str(PureWindowsPath(TOOLCHAIN_BUNDLE.absolute()))
    if not _same_path(final, expected):
        raise GuardError("phase_d_toolchain_bundle_path_mismatch")
    digest = hashlib.sha256(data).hexdigest()
    if digest != toolchain.get("bundle_sha256"):
        raise GuardError("phase_d_toolchain_changed")
    if info["size"] != toolchain.get("bundle_size"):
        raise GuardError("phase_d_toolchain_changed")
    return data


def _plan_digest(plan):
    unsigned = {
        key: value
        for key, value in plan.items()
        if key != "launch_plan_sha256"
    }
    return hashlib.sha256(_canonical(unsigned)).hexdigest()


def prepare_wcc_selftest(*, work_id, generation):
    current = _current_work(work_id)
    if current["generation"] != generation:
        raise GuardError("phase_d_stale_generation")
    toolchain = validate_python_toolchain()
    toolchain_data = _read_python_toolchain_bundle(toolchain)
    payload = _phase_d_payload(toolchain["bundle_sha256"])
    source_now = _current_source()
    job_id = _deterministic_job_id(work_id, generation)
    manifest = build_job_manifest(
        job_id=job_id,
        work_id=work_id,
        generation=generation,
        operation_id=PHASE_D_OPERATION_ID,
        operation=PHASE_D_OPERATION,
        payload=payload,
        source_sha256=source_now["source_sha256"],
        toolchain_sha256=None,
    )
    job_root = Path(SANDBOX_JOBS_ROOT) / job_id
    if job_root.exists():
        checked = validate_wcc_selftest(job_id)
        if checked["manifest_sha256"] != manifest["manifest_sha256"]:
            raise GuardError("phase_d_existing_job_identity_conflict")
        return {
            **checked,
            "status": "ALREADY_PREPARED_NO_REPLAY",
        }

    request = build_host_request(
        job_manifest=manifest,
        jobs_root=SANDBOX_JOBS_ROOT,
        toolchain_host=None,
    )
    source = prepare_source_bundle(
        source_root=HOME,
        job_manifest=manifest,
        host_request=request,
        max_files=MAX_FILES,
        max_bytes=MAX_BYTES,
        excluded_relative_files=PHASE_D_EXCLUDED_SOURCE_FILES,
    )
    input_dir = Path(request["input_host"])
    _write_exclusive(
        input_dir / PHASE_D_TOOLCHAIN_INPUT_NAME,
        toolchain_data,
    )
    wsb_xml = build_wsb_xml(host_request=request)
    wsb_sha = hashlib.sha256(wsb_xml.encode("utf8")).hexdigest()
    expectation = build_result_expectation(
        job_manifest=manifest,
        host_request=request,
        source_verification=source,
        wsb_sha256=wsb_sha,
    )
    if expectation["toolchain_sha256"] != toolchain["bundle_sha256"]:
        raise GuardError("phase_d_embedded_toolchain_expectation_mismatch")
    record = build_prepared_job(
        job_manifest=manifest,
        host_request=request,
        source_verification=source,
        expectation=expectation,
    )
    persisted = persist_prepared_job(
        job_manifest=manifest,
        host_request=request,
        expectation=expectation,
        job_record=record,
        wsb_xml=wsb_xml,
    )

    job_root = Path(request["job_root"])
    input_dir = Path(request["input_host"])
    job_identity = _identity(job_root)
    host_cwd = job_root / "host-cwd"
    host_cwd.mkdir(exist_ok=False)
    _reject_reparse_chain(host_cwd)
    host_cwd_identity = _identity(host_cwd)
    if not _inside(host_cwd_identity["path"], job_identity["path"], allow_equal=False):
        raise GuardError("phase_d_host_cwd_escape")
    with os.scandir(host_cwd) as entries:
        if next(entries, None) is not None:
            raise GuardError("phase_d_host_cwd_not_empty")

    cmd_data, cmd_template = _read_template(BOOTSTRAP_CMD)
    ps1_data, ps1_template = _read_template(BOOTSTRAP_PS1)
    _write_exclusive(input_dir / "bootstrap.cmd", cmd_data)
    _write_exclusive(input_dir / "bootstrap.ps1", ps1_data)
    _write_exclusive(input_dir / "job-manifest.json", _canonical_json(manifest))
    _write_exclusive(
        input_dir / "result-expectation.json",
        _canonical_json(expectation),
    )
    input_seal = _seal_input(
        input_dir,
        expected_names=PHASE_D_INPUT_NAMES,
    )
    atomic_json(job_root / "input-seal.json", input_seal)

    exe = _sandbox_executable_identity()
    progid, open_command_raw, open_command = _association()
    wsb_data, wsb_final, wsb_info = _stable_file(
        job_root / "job.wsb",
        job_identity["path"],
        2 * 1024 * 1024,
    )
    actual_wsb_sha = hashlib.sha256(wsb_data.rstrip(b"\n")).hexdigest()
    if actual_wsb_sha != expectation["wsb_sha256"]:
        raise GuardError("phase_d_wsb_digest_mismatch")
    plan_body = {
        "schema_version": SANDBOX_CONTRACT_VERSION,
        "policy": SANDBOX_POLICY,
        "purpose": PHASE_D_PURPOSE,
        "phase": "phase_d_prepared_no_launch",
        "job_id": job_id,
        "work_id": work_id,
        "generation": generation,
        "operation_id": manifest["operation_id"],
        "operation": manifest["operation"],
        "manifest_sha256": manifest["manifest_sha256"],
        "source_sha256": manifest["source_sha256"],
        "source_file_count": source_now["file_count"],
        "source_bytes": source_now["bytes"],
        "toolchain": toolchain,
        "toolchain_delivery": "embedded_input",
        "toolchain_input_name": PHASE_D_TOOLCHAIN_INPUT_NAME,
        "toolchain_host_mapping": False,
        "expected_wsb_mapping_count": 2,
        "wsb_path": wsb_final,
        "wsb_size": wsb_info["size"],
        "wsb_sha256": expectation["wsb_sha256"],
        "windows_sandbox": exe,
        "file_association_prog_id": progid,
        "file_association_open_command_raw": open_command_raw,
        "file_association_open_command": open_command,
        "proposed_argv": [exe["path"], wsb_final],
        "host_cwd": host_cwd_identity["path"],
        "host_cwd_volume_serial": host_cwd_identity["volume_serial"],
        "host_cwd_file_index": host_cwd_identity["file_index"],
        "shell": False,
        "input_seal_sha256": input_seal["input_seal_sha256"],
        "bootstrap_cmd_sha256": cmd_template["sha256"],
        "bootstrap_ps1_sha256": ps1_template["sha256"],
        "control_work": current,
        "sandbox_launched": False,
        "launch_authorized": False,
        "host_apply_authorized": False,
        "host_delete_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }
    launch_plan = {
        **plan_body,
        "launch_plan_sha256": hashlib.sha256(_canonical(plan_body)).hexdigest(),
    }
    atomic_json(job_root / "launch-plan.json", launch_plan)
    result = validate_wcc_selftest(job_id)
    result["prepared"] = persisted
    verification = HOME / "verification" / (
        "chromedex-phase-d-wcc-prepared-" + job_id + ".json"
    )
    atomic_json(verification, result)
    return result


def validate_wcc_selftest(job_id):
    if not isinstance(job_id, str) or len(job_id) != 32:
        raise GuardError("phase_d_job_id_invalid")
    job_root = Path(SANDBOX_JOBS_ROOT) / job_id
    _reject_reparse_chain(job_root)
    job_identity = _identity(job_root)
    if not _same_path(
        job_identity["path"],
        str(PureWindowsPath(job_root.absolute())),
    ):
        raise GuardError("phase_d_job_root_mismatch")
    request = _load_json_file(job_root / "host-request.json", job_identity["path"])
    prepared = load_prepared_job(host_request=request)
    manifest = prepared["job_manifest"]
    if manifest["operation"] != PHASE_D_OPERATION:
        raise GuardError("phase_d_operation_mismatch")
    delivery = _phase_d_delivery(manifest["operation_id"])
    toolchain = validate_python_toolchain()
    expected_payload = (
        _phase_d_payload(toolchain["bundle_sha256"])
        if delivery == "embedded_input"
        else _legacy_phase_d_payload()
    )
    if manifest["payload"] != expected_payload:
        raise GuardError("phase_d_payload_mismatch")
    if job_id != _deterministic_job_id(
        manifest["work_id"],
        manifest["generation"],
        operation_id=manifest["operation_id"],
    ):
        raise GuardError("phase_d_job_identity_mismatch")

    current = _current_work(manifest["work_id"])
    if current["generation"] != manifest["generation"]:
        raise GuardError("phase_d_stale_generation")
    source_now = _current_source()
    if source_now["source_sha256"] != manifest["source_sha256"]:
        raise GuardError("phase_d_host_source_changed")

    stored_seal = _load_json_file(job_root / "input-seal.json", job_identity["path"])
    expected_input_names = (
        PHASE_D_INPUT_NAMES
        if delivery == "embedded_input"
        else INPUT_NAMES
    )
    current_seal = _seal_input(
        request["input_host"],
        expected_names=expected_input_names,
    )
    if stored_seal != current_seal:
        raise GuardError("phase_d_input_seal_mismatch")

    plan = _load_json_file(job_root / "launch-plan.json", job_identity["path"])
    if plan.get("launch_plan_sha256") != _plan_digest(plan):
        raise GuardError("phase_d_launch_plan_digest_mismatch")
    if plan.get("purpose") != PHASE_D_PURPOSE:
        raise GuardError("phase_d_launch_plan_purpose_mismatch")
    if plan.get("manifest_sha256") != manifest["manifest_sha256"]:
        raise GuardError("phase_d_launch_plan_identity_mismatch")
    if plan.get("source_sha256") != manifest["source_sha256"]:
        raise GuardError("phase_d_launch_plan_identity_mismatch")

    if toolchain != plan.get("toolchain"):
        raise GuardError("phase_d_toolchain_changed")
    if delivery == "embedded_input":
        if manifest["toolchain_sha256"] is not None:
            raise GuardError("phase_d_toolchain_mapping_mismatch")
        if request["toolchain_host"] is not None:
            raise GuardError("phase_d_toolchain_mapping_mismatch")
        if prepared["expectation"]["toolchain_sha256"] != toolchain["bundle_sha256"]:
            raise GuardError("phase_d_toolchain_digest_mismatch")
        if plan.get("toolchain_delivery") != "embedded_input":
            raise GuardError("phase_d_toolchain_delivery_mismatch")
        if plan.get("toolchain_input_name") != PHASE_D_TOOLCHAIN_INPUT_NAME:
            raise GuardError("phase_d_toolchain_delivery_mismatch")
        if plan.get("toolchain_host_mapping") is not False:
            raise GuardError("phase_d_toolchain_mapping_mismatch")
        if plan.get("expected_wsb_mapping_count") != 2:
            raise GuardError("phase_d_toolchain_mapping_mismatch")
        input_identity = _identity(Path(request["input_host"]))
        embedded_data, embedded_final, embedded_info = _stable_file(
            Path(request["input_host"]) / PHASE_D_TOOLCHAIN_INPUT_NAME,
            input_identity["path"],
            MAX_TOOLCHAIN_BUNDLE_BYTES,
        )
        if hashlib.sha256(embedded_data).hexdigest() != toolchain["bundle_sha256"]:
            raise GuardError("phase_d_embedded_toolchain_hash_mismatch")
        if embedded_info["size"] != toolchain["bundle_size"]:
            raise GuardError("phase_d_embedded_toolchain_size_mismatch")
        expected_embedded = str(
            PureWindowsPath(
                (Path(request["input_host"]) / PHASE_D_TOOLCHAIN_INPUT_NAME).absolute()
            )
        )
        if not _same_path(embedded_final, expected_embedded):
            raise GuardError("phase_d_embedded_toolchain_path_mismatch")
    else:
        if toolchain["bundle_sha256"] != manifest["toolchain_sha256"]:
            raise GuardError("phase_d_toolchain_digest_mismatch")
        if request["toolchain_host"] != toolchain["host_path"]:
            raise GuardError("phase_d_toolchain_mapping_mismatch")

    exe = _sandbox_executable_identity()
    progid, open_raw, open_expanded = _association()
    if plan.get("windows_sandbox") != exe:
        raise GuardError("phase_d_executable_identity_mismatch")
    if plan.get("file_association_prog_id") != progid:
        raise GuardError("phase_d_association_mismatch")
    if plan.get("file_association_open_command_raw") != open_raw:
        raise GuardError("phase_d_association_mismatch")
    if plan.get("file_association_open_command") != open_expanded:
        raise GuardError("phase_d_association_mismatch")

    wsb_data, wsb_final, wsb_info = _stable_file(
        job_root / "job.wsb",
        job_identity["path"],
        2 * 1024 * 1024,
    )
    wsb_sha = hashlib.sha256(wsb_data.rstrip(b"\n")).hexdigest()
    if plan.get("wsb_path") != wsb_final:
        raise GuardError("phase_d_wsb_path_mismatch")
    if plan.get("wsb_size") != wsb_info["size"]:
        raise GuardError("phase_d_wsb_size_mismatch")
    if plan.get("wsb_sha256") != wsb_sha:
        raise GuardError("phase_d_wsb_digest_mismatch")
    if plan.get("proposed_argv") != [exe["path"], wsb_final]:
        raise GuardError("phase_d_argv_mismatch")

    host_cwd = Path(plan.get("host_cwd", ""))
    _reject_reparse_chain(host_cwd)
    host_cwd_identity = _identity(host_cwd)
    if not _inside(host_cwd_identity["path"], job_identity["path"], allow_equal=False):
        raise GuardError("phase_d_host_cwd_escape")
    if not _same_path(
        host_cwd_identity["path"],
        str(PureWindowsPath((job_root / "host-cwd").absolute())),
    ):
        raise GuardError("phase_d_host_cwd_mismatch")
    if plan.get("host_cwd_volume_serial") != host_cwd_identity["volume_serial"]:
        raise GuardError("phase_d_host_cwd_identity_mismatch")
    if plan.get("host_cwd_file_index") != host_cwd_identity["file_index"]:
        raise GuardError("phase_d_host_cwd_identity_mismatch")
    with os.scandir(host_cwd) as entries:
        if next(entries, None) is not None:
            raise GuardError("phase_d_host_cwd_not_empty")

    for field in (
        "shell",
        "sandbox_launched",
        "launch_authorized",
        "host_apply_authorized",
        "host_delete_authorized",
        "automatic_retry",
        "automatic_cleanup",
    ):
        if plan.get(field) is not False:
            raise GuardError("phase_d_authority_changed")

    outbox = Path(request["outbox_host"])
    _reject_reparse_chain(outbox)
    outbox_identity = _identity(outbox)
    with os.scandir(outbox) as entries:
        if next(entries, None) is not None:
            raise GuardError("phase_d_outbox_not_empty")
    source_verification = prepared["source_verification"]
    final_hash = hashlib.sha256(
        outbox_identity["path"].casefold().encode("utf8")
    ).hexdigest()
    if final_hash != source_verification["outbox_final_path_sha256"]:
        raise GuardError("phase_d_outbox_identity_mismatch")
    if outbox_identity["volume_serial"] != source_verification["outbox_volume_serial"]:
        raise GuardError("phase_d_outbox_identity_mismatch")
    if outbox_identity["file_index"] != source_verification["outbox_file_index"]:
        raise GuardError("phase_d_outbox_identity_mismatch")

    return {
        "status": "PHASE_D_PREPARED_NO_LAUNCH",
        "purpose": PHASE_D_PURPOSE,
        "job_id": job_id,
        "work_id": manifest["work_id"],
        "generation": manifest["generation"],
        "manifest_sha256": manifest["manifest_sha256"],
        "source_sha256": manifest["source_sha256"],
        "source_file_count": source_now["file_count"],
        "source_bytes": source_now["bytes"],
        "toolchain_sha256": toolchain["bundle_sha256"],
        "toolchain_size": toolchain["bundle_size"],
        "input_seal_sha256": current_seal["input_seal_sha256"],
        "launch_plan_sha256": plan["launch_plan_sha256"],
        "windows_sandbox_sha256": exe["sha256"],
        "proposed_argv": plan["proposed_argv"],
        "host_cwd": plan["host_cwd"],
        "outbox_empty": True,
        "sandbox_launched": False,
        "launch_authorized": False,
        "host_apply_authorized": False,
        "host_delete_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }


def verify_wcc_host_source_unchanged(job_id):
    job_root = Path(SANDBOX_JOBS_ROOT) / job_id
    _reject_reparse_chain(job_root)
    identity = _identity(job_root)
    request = _load_json_file(job_root / "host-request.json", identity["path"])
    prepared = load_prepared_job(host_request=request)
    manifest = prepared["job_manifest"]
    delivery = _phase_d_delivery(manifest["operation_id"])
    toolchain = validate_python_toolchain()
    expected_payload = (
        _phase_d_payload(toolchain["bundle_sha256"])
        if delivery == "embedded_input"
        else _legacy_phase_d_payload()
    )
    if manifest["payload"] != expected_payload:
        raise GuardError("phase_d_payload_mismatch")
    current = _current_work(manifest["work_id"])
    if current["generation"] != manifest["generation"]:
        raise GuardError("phase_d_stale_generation")
    source_now = _current_source()
    if source_now["source_sha256"] != manifest["source_sha256"]:
        raise GuardError("phase_d_host_source_changed")
    if delivery == "embedded_input":
        if manifest["toolchain_sha256"] is not None:
            raise GuardError("phase_d_toolchain_changed")
        if request["toolchain_host"] is not None:
            raise GuardError("phase_d_toolchain_changed")
        if prepared["expectation"]["toolchain_sha256"] != toolchain["bundle_sha256"]:
            raise GuardError("phase_d_toolchain_changed")
    elif toolchain["bundle_sha256"] != manifest["toolchain_sha256"]:
        raise GuardError("phase_d_toolchain_changed")
    return {
        "host_source_unchanged": True,
        "source_sha256": source_now["source_sha256"],
        "source_file_count": source_now["file_count"],
        "source_bytes": source_now["bytes"],
        "toolchain_sha256": toolchain["bundle_sha256"],
        "host_apply_authorized": False,
        "host_delete_authorized": False,
        "automatic_cleanup": False,
    }


def main(argv=None):
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--mode",
        choices={"prepare-toolchain", "prepare", "validate", "verify-host"},
        required=True,
    )
    parser.add_argument("--work-id", default="")
    parser.add_argument("--generation", type=int, default=0)
    parser.add_argument("--job-id", default="")
    args = parser.parse_args(argv)
    try:
        if args.mode == "prepare-toolchain":
            result = prepare_python_toolchain()
            result = {"status": "TOOLCHAIN_VERIFIED", **result}
        elif args.mode == "prepare":
            result = prepare_wcc_selftest(
                work_id=args.work_id,
                generation=args.generation,
            )
        elif args.mode == "validate":
            result = validate_wcc_selftest(args.job_id)
        else:
            result = verify_wcc_host_source_unchanged(args.job_id)
            result = {"status": "HOST_SOURCE_UNCHANGED", **result}
    except (GuardError, OSError, ValueError, KeyError, sqlite3.Error) as exc:
        print(
            json.dumps(
                {
                    "status": "BLOCKED",
                    "reason": getattr(exc, "code", type(exc).__name__),
                    "detail": str(exc),
                    "sandbox_launched": False,
                    "host_apply_authorized": False,
                    "host_delete_authorized": False,
                    "automatic_retry": False,
                    "automatic_cleanup": False,
                },
                ensure_ascii=False,
                indent=2,
            )
        )
        return 2
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
