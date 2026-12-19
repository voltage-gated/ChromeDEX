"""Prepare one synthetic Windows Sandbox boundary smoke job without launch.

Creates only unique WCC-owned fixture/job evidence. It never launches Sandbox,
starts a host child tool, enables features, retries, cleans up, or deletes files.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path, PureWindowsPath
import uuid
import winreg

from .sandbox_contract import (
    HEX32,
    SANDBOX_CONTRACT_VERSION,
    SANDBOX_JOBS_ROOT,
    SANDBOX_POLICY,
    build_host_request,
    build_job_manifest,
    build_wsb_xml,
)
from .sandbox_job_contract import build_prepared_job
from .sandbox_prepared import (
    _canonical_json,
    load_prepared_job,
    persist_prepared_job,
)
from .sandbox_receipt import build_result_expectation
from .sandbox_snapshot import (
    _identity,
    _inside,
    _reject_reparse_chain,
    _same_path,
    _stable_file,
    prepare_source_bundle,
)
from .safety import GuardError, atomic_json


HOME = Path(__file__).resolve().parents[1]
FIXTURE_ROOT = HOME / ".runtime" / "boundary-smoke-fixtures"
RESULT_ROOT = HOME / "verification"
BOOTSTRAP_CMD = HOME / "webchat_control" / "sandbox_bootstrap.cmd"
BOOTSTRAP_PS1 = HOME / "webchat_control" / "sandbox_bootstrap.ps1"
WINDOWS_SANDBOX = Path(r"C:\Windows\System32\WindowsSandbox.exe")
EXPECTED_PROGID = "Windows.Sandbox"
EXPECTED_OPEN = r'C:\WINDOWS\System32\WindowsSandbox.exe "%1"'
INPUT_NAMES = (
    "bootstrap.cmd",
    "bootstrap.ps1",
    "job-manifest.json",
    "result-expectation.json",
    "source-manifest.json",
    "source.bundle.zip",
)
MAX_SEALED_INPUT_FILE_BYTES = 128 * 1024 * 1024


def _source_digest(files):
    rows = [
        {
            "path": name,
            "size": len(data),
            "sha256": hashlib.sha256(data).hexdigest(),
        }
        for name, data in files
    ]
    return hashlib.sha256(
        json.dumps(
            rows,
            ensure_ascii=False,
            sort_keys=True,
            separators=(",", ":"),
        ).encode("utf8")
    ).hexdigest()


def _write_exclusive(path, data):
    path = Path(path)
    if not isinstance(data, bytes):
        raise GuardError("boundary_prepare_invalid_bytes")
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
                raise GuardError("boundary_prepare_write_failed")
            total += written
        os.fsync(fd)
    finally:
        if fd is not None:
            os.close(fd)


def _read_template(path):
    home_identity = _identity(HOME)
    data, final, info = _stable_file(
        path,
        home_identity["path"],
        2 * 1024 * 1024,
    )
    expected = str(PureWindowsPath(Path(path).absolute()))
    if not _same_path(final, expected):
        raise GuardError("boundary_template_path_mismatch")
    return data, {
        "path": final,
        "size": info["size"],
        "sha256": hashlib.sha256(data).hexdigest(),
    }


def _association():
    with winreg.OpenKey(
        winreg.HKEY_CURRENT_USER,
        r"Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\.wsb\UserChoice",
    ) as key:
        progid = winreg.QueryValueEx(key, "ProgId")[0]
    with winreg.OpenKey(
        winreg.HKEY_CLASSES_ROOT,
        r"Windows.Sandbox\shell\open\command",
    ) as key:
        command = winreg.QueryValueEx(key, "")[0]
    if progid != EXPECTED_PROGID:
        raise GuardError("sandbox_file_association_unexpected")
    expanded = os.path.expandvars(command)
    if expanded.casefold() != EXPECTED_OPEN.casefold():
        raise GuardError("sandbox_open_command_unexpected")
    return progid, command, expanded


def _sandbox_executable_identity():
    if not WINDOWS_SANDBOX.is_file():
        raise GuardError("windows_sandbox_executable_missing")
    system32 = WINDOWS_SANDBOX.parent
    _reject_reparse_chain(system32)
    root_identity = _identity(system32)
    data, final, info = _stable_file(
        WINDOWS_SANDBOX,
        root_identity["path"],
        64 * 1024 * 1024,
    )
    expected = str(PureWindowsPath(WINDOWS_SANDBOX.absolute()))
    if not _same_path(final, expected):
        raise GuardError("windows_sandbox_executable_path_mismatch")
    return {
        "path": final,
        "sha256": hashlib.sha256(data).hexdigest(),
        "size": info["size"],
        "volume_serial": info["volume_serial"],
        "file_index": info["file_index"],
    }


def _seal_input(input_dir, *, expected_names=INPUT_NAMES):
    input_dir = Path(input_dir)
    if (
        not isinstance(expected_names, tuple)
        or not expected_names
        or any(
            not isinstance(name, str)
            or not name
            or "/" in name
            or "\\" in name
            for name in expected_names
        )
        or len(set(name.casefold() for name in expected_names)) != len(expected_names)
    ):
        raise GuardError("boundary_input_expected_names_invalid")
    _reject_reparse_chain(input_dir)
    root_identity = _identity(input_dir)
    names = sorted(entry.name for entry in os.scandir(input_dir))
    if tuple(names) != tuple(sorted(expected_names)):
        raise GuardError("boundary_input_file_set_mismatch")
    files = []
    for name in names:
        path = input_dir / name
        data, final, info = _stable_file(
            path, root_identity["path"], MAX_SEALED_INPUT_FILE_BYTES
        )
        files.append({
            "name": name,
            "size": info["size"],
            "sha256": hashlib.sha256(data).hexdigest(),
            "final_path": final,
            "volume_serial": info["volume_serial"],
            "file_index": info["file_index"],
        })
    body = {
        "schema_version": SANDBOX_CONTRACT_VERSION,
        "policy": SANDBOX_POLICY,
        "file_count": len(files),
        "files": files,
        "input_final_path": root_identity["path"],
        "input_volume_serial": root_identity["volume_serial"],
        "input_file_index": root_identity["file_index"],
        "launch_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }
    raw = json.dumps(
        body,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
    ).encode("utf8")
    return {
        **body,
        "input_seal_sha256": hashlib.sha256(raw).hexdigest(),
    }


def prepare_boundary_smoke(*, scope="boundary_smoke_v1"):
    if scope not in {
        "boundary_smoke_v1",
        "boundary_adversarial_v1",
        "boundary_clipboard_v1",
    }:
        raise GuardError("boundary_scope_invalid")
    if Path(__file__).resolve().parents[1] != HOME:
        raise GuardError("installed_root_mismatch")
    fixture_id = uuid.uuid4().hex
    job_id = uuid.uuid4().hex
    work_id = uuid.uuid4().hex
    fixture = FIXTURE_ROOT / fixture_id
    FIXTURE_ROOT.mkdir(parents=True, exist_ok=True)
    _reject_reparse_chain(FIXTURE_ROOT)
    fixture.mkdir(exist_ok=False)
    sample = (
        "param()\r\n"
        "$Message = \"ChromeDEX synthetic boundary fixture\"\r\n"
        "Write-Output $Message\r\n"
    ).encode("utf8")
    _write_exclusive(fixture / "sample.ps1", sample)
    source_sha = _source_digest([("sample.ps1", sample)])

    manifest = build_job_manifest(
        job_id=job_id,
        work_id=work_id,
        generation=1,
        operation_id="boundary-smoke-" + job_id,
        operation="syntax_check",
        payload={
            "scope": scope,
            "fixture": "synthetic_ps1",
        },
        source_sha256=source_sha,
    )
    request = build_host_request(
        job_manifest=manifest,
        jobs_root=SANDBOX_JOBS_ROOT,
    )
    source = prepare_source_bundle(
        source_root=fixture,
        job_manifest=manifest,
        host_request=request,
        max_files=10,
        max_bytes=1024 * 1024,
    )
    wsb_xml = build_wsb_xml(host_request=request)
    wsb_sha = hashlib.sha256(wsb_xml.encode("utf8")).hexdigest()
    expectation = build_result_expectation(
        job_manifest=manifest,
        host_request=request,
        source_verification=source,
        wsb_sha256=wsb_sha,
    )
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
    if not _inside(
        host_cwd_identity["path"],
        job_identity["path"],
        allow_equal=False,
    ):
        raise GuardError("boundary_host_cwd_escape")
    with os.scandir(host_cwd) as entries:
        if next(entries, None) is not None:
            raise GuardError("boundary_host_cwd_not_empty")
    cmd_data, cmd_template = _read_template(BOOTSTRAP_CMD)
    ps1_data, ps1_template = _read_template(BOOTSTRAP_PS1)
    _write_exclusive(input_dir / "bootstrap.cmd", cmd_data)
    _write_exclusive(input_dir / "bootstrap.ps1", ps1_data)
    _write_exclusive(
        input_dir / "job-manifest.json",
        _canonical_json(manifest),
    )
    _write_exclusive(
        input_dir / "result-expectation.json",
        _canonical_json(expectation),
    )

    input_seal = _seal_input(input_dir)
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
        raise GuardError("boundary_wsb_digest_mismatch")

    proposed_argv = [exe["path"], wsb_final]
    plan_body = {
        "schema_version": SANDBOX_CONTRACT_VERSION,
        "policy": SANDBOX_POLICY,
        "phase": "prepared_no_launch",
        "job_id": job_id,
        "work_id": work_id,
        "operation_id": manifest["operation_id"],
        "operation": manifest["operation"],
        "wsb_path": wsb_final,
        "wsb_size": wsb_info["size"],
        "wsb_sha256": expectation["wsb_sha256"],
        "windows_sandbox": exe,
        "file_association_prog_id": progid,
        "file_association_open_command_raw": open_command_raw,
        "file_association_open_command": open_command,
        "proposed_argv": proposed_argv,
        "host_cwd": host_cwd_identity["path"],
        "host_cwd_volume_serial": host_cwd_identity["volume_serial"],
        "host_cwd_file_index": host_cwd_identity["file_index"],
        "shell": False,
        "input_seal_sha256": input_seal["input_seal_sha256"],
        "bootstrap_cmd_sha256": cmd_template["sha256"],
        "bootstrap_ps1_sha256": ps1_template["sha256"],
        "sandbox_launched": False,
        "launch_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }
    plan_raw = json.dumps(
        plan_body,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
    ).encode("utf8")
    launch_plan = {
        **plan_body,
        "launch_plan_sha256": hashlib.sha256(plan_raw).hexdigest(),
    }
    atomic_json(job_root / "launch-plan.json", launch_plan)

    summary = {
        "status": "PREPARED_NO_LAUNCH",
        "fixture": str(fixture),
        "job_id": job_id,
        "job_root": str(job_root),
        "input_host": str(input_dir),
        "outbox_host": request["outbox_host"],
        "prepared": persisted,
        "input_seal_sha256": input_seal["input_seal_sha256"],
        "launch_plan_sha256": launch_plan["launch_plan_sha256"],
        "windows_sandbox_sha256": exe["sha256"],
        "file_association_prog_id": progid,
        "proposed_argv": proposed_argv,
        "host_cwd": host_cwd_identity["path"],
        "sandbox_launched": False,
        "launch_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }
    RESULT_ROOT.mkdir(parents=True, exist_ok=True)
    atomic_json(
        RESULT_ROOT / ("sandbox-boundary-prepared-" + job_id + ".json"),
        summary,
    )
    return summary


def _load_json_file(path, root_final):
    data, _, _ = _stable_file(path, root_final, 2 * 1024 * 1024)
    try:
        value = json.loads(data.decode("utf8"))
    except (UnicodeError, ValueError) as exc:
        raise GuardError("boundary_json_invalid") from exc
    if not isinstance(value, dict):
        raise GuardError("boundary_json_invalid")
    return value


def validate_boundary_smoke(job_id):
    if not isinstance(job_id, str) or HEX32.fullmatch(job_id) is None:
        raise GuardError("invalid_sandbox_job_id")
    job_root = Path(SANDBOX_JOBS_ROOT) / job_id
    _reject_reparse_chain(job_root)
    job_identity = _identity(job_root)
    expected_root = str(PureWindowsPath(job_root.absolute()))
    if not _same_path(job_identity["path"], expected_root):
        raise GuardError("boundary_job_root_mismatch")

    request = _load_json_file(
        job_root / "host-request.json",
        job_identity["path"],
    )
    loaded = load_prepared_job(host_request=request)
    record = loaded["job_record"]
    if record["state"] != "prepared" or record["launch_count"] != 0:
        raise GuardError("boundary_job_not_prepared")
    if record["sandbox_id"] is not None:
        raise GuardError("boundary_job_already_identified")

    stored_seal = _load_json_file(
        job_root / "input-seal.json",
        job_identity["path"],
    )
    current_seal = _seal_input(request["input_host"])
    if stored_seal != current_seal:
        raise GuardError("boundary_input_seal_mismatch")

    plan = _load_json_file(
        job_root / "launch-plan.json",
        job_identity["path"],
    )
    plan_digest = plan.get("launch_plan_sha256")
    unsigned_plan = {
        key: value for key, value in plan.items()
        if key != "launch_plan_sha256"
    }
    expected_plan_digest = hashlib.sha256(
        json.dumps(
            unsigned_plan,
            ensure_ascii=False,
            sort_keys=True,
            separators=(",", ":"),
        ).encode("utf8")
    ).hexdigest()
    if plan_digest != expected_plan_digest:
        raise GuardError("boundary_launch_plan_digest_mismatch")

    exe = _sandbox_executable_identity()
    progid, open_raw, open_expanded = _association()
    if plan.get("windows_sandbox") != exe:
        raise GuardError("boundary_executable_identity_mismatch")
    if plan.get("file_association_prog_id") != progid:
        raise GuardError("boundary_association_mismatch")
    if plan.get("file_association_open_command_raw") != open_raw:
        raise GuardError("boundary_association_mismatch")
    if plan.get("file_association_open_command") != open_expanded:
        raise GuardError("boundary_association_mismatch")

    wsb_data, wsb_final, wsb_info = _stable_file(
        job_root / "job.wsb",
        job_identity["path"],
        2 * 1024 * 1024,
    )
    wsb_sha = hashlib.sha256(wsb_data.rstrip(b"\n")).hexdigest()
    if plan.get("wsb_path") != wsb_final:
        raise GuardError("boundary_wsb_path_mismatch")
    if plan.get("wsb_size") != wsb_info["size"]:
        raise GuardError("boundary_wsb_size_mismatch")
    if plan.get("wsb_sha256") != wsb_sha:
        raise GuardError("boundary_wsb_digest_mismatch")
    if plan.get("proposed_argv") != [exe["path"], wsb_final]:
        raise GuardError("boundary_argv_mismatch")

    host_cwd = Path(plan.get("host_cwd", ""))
    _reject_reparse_chain(host_cwd)
    host_cwd_identity = _identity(host_cwd)
    if not _inside(
        host_cwd_identity["path"],
        job_identity["path"],
        allow_equal=False,
    ):
        raise GuardError("boundary_host_cwd_escape")
    expected_host_cwd = str(PureWindowsPath((job_root / "host-cwd").absolute()))
    if not _same_path(host_cwd_identity["path"], expected_host_cwd):
        raise GuardError("boundary_host_cwd_mismatch")
    if plan.get("host_cwd_volume_serial") != host_cwd_identity["volume_serial"]:
        raise GuardError("boundary_host_cwd_identity_mismatch")
    if plan.get("host_cwd_file_index") != host_cwd_identity["file_index"]:
        raise GuardError("boundary_host_cwd_identity_mismatch")
    with os.scandir(host_cwd) as entries:
        if next(entries, None) is not None:
            raise GuardError("boundary_host_cwd_not_empty")

    for field in (
        "shell",
        "sandbox_launched",
        "launch_authorized",
        "automatic_retry",
        "automatic_cleanup",
    ):
        if plan.get(field) is not False:
            raise GuardError("boundary_authority_changed")

    outbox = Path(request["outbox_host"])
    _reject_reparse_chain(outbox)
    outbox_identity = _identity(outbox)
    with os.scandir(outbox) as entries:
        if next(entries, None) is not None:
            raise GuardError("boundary_outbox_not_empty")
    source = loaded["source_verification"]
    final_hash = hashlib.sha256(
        outbox_identity["path"].casefold().encode("utf8")
    ).hexdigest()
    if final_hash != source["outbox_final_path_sha256"]:
        raise GuardError("boundary_outbox_identity_mismatch")
    if outbox_identity["volume_serial"] != source["outbox_volume_serial"]:
        raise GuardError("boundary_outbox_identity_mismatch")
    if outbox_identity["file_index"] != source["outbox_file_index"]:
        raise GuardError("boundary_outbox_identity_mismatch")

    return {
        "status": "VALIDATED_PREPARED_NO_LAUNCH",
        "job_id": job_id,
        "job_record_sha256": record["job_record_sha256"],
        "input_seal_sha256": current_seal["input_seal_sha256"],
        "launch_plan_sha256": plan_digest,
        "windows_sandbox_sha256": exe["sha256"],
        "outbox_empty": True,
        "sandbox_launched": False,
        "launch_authorized": False,
        "automatic_retry": False,
        "automatic_cleanup": False,
    }


def main():
    try:
        result = prepare_boundary_smoke()
    except (GuardError, OSError, ValueError, KeyError) as exc:
        print(json.dumps({
            "status": "BLOCKED",
            "reason": getattr(exc, "code", type(exc).__name__),
            "detail": str(exc),
            "sandbox_launched": False,
            "launch_authorized": False,
        }, ensure_ascii=False, indent=2))
        return 2
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
