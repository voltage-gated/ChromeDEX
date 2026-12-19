"""Pure Windows Sandbox job and policy contracts for ChromeDEX.

This module performs no filesystem access, process creation, Windows feature
changes, networking, registry access, or Sandbox launch. It only validates
structured data and produces/parses deterministic policy documents.
"""
from __future__ import annotations

import hashlib
import json
from pathlib import PureWindowsPath
import re
import xml.etree.ElementTree as ET

from .safety import GuardError, clean

SANDBOX_CONTRACT_VERSION = 1
SANDBOX_POLICY = "chromedex-windows-sandbox-v1"
OPERATIONS = frozenset(
    {
        "syntax_check",
        "python_tests",
        "node_checks",
        "build_registered",
        "patch_preview",
    }
)
HASH64 = re.compile(r"^[a-f0-9]{64}$")
HEX32 = re.compile(r"^[a-f0-9]{32}$")
MANIFEST_FIELDS = frozenset(
    {
        "schema_version", "policy", "job_id", "work_id", "generation",
        "operation_id", "operation", "payload", "payload_sha256",
        "source_sha256", "toolchain_sha256", "sandbox_input",
        "sandbox_output", "sandbox_toolchain", "launch_authorized",
        "host_mutation_authorized", "host_delete_authorized",
        "network_authorized", "clipboard_authorized",
        "os_boundary_verified", "manifest_sha256",
    }
)
HOST_REQUEST_FIELDS = frozenset(
    {
        "schema_version", "policy", "job_id", "manifest_sha256",
        "jobs_root", "job_root", "input_host", "outbox_host", "toolchain_host",
        "host_paths_final_verified", "input_reparse_verified",
        "outbox_identity_verified", "toolchain_identity_verified",
        "launch_authorized", "host_request_sha256",
    }
)
RESERVED = re.compile(
    r"(?i)^(CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³])(?:\.|$)"
)
SANDBOX_INPUT = r"C:\ChromeDEX\Input"
SANDBOX_OUT = r"C:\ChromeDEX\Out"
SANDBOX_TOOLCHAIN = r"C:\ChromeDEX\Toolchain"
SANDBOX_BOOTSTRAP = r"C:\ChromeDEX\Input\bootstrap.cmd"
from pathlib import Path
INSTALL_ROOT = str(Path(__file__).resolve().parents[1])
SANDBOX_JOBS_ROOT = INSTALL_ROOT + r"\.runtime\sandbox-jobs"
TOOLCHAIN_ROOT = INSTALL_ROOT + r"\toolchains"

FORBIDDEN_JOB_KEYS = frozenset(
    {
        "argv", "command", "cmd", "shell", "powershell", "stdin", "chars",
        "executable", "binary", "process", "pid", "delete", "remove",
        "unlink", "rmtree", "dispatch", "tool_call", "hostfolder",
    }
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
        raise GuardError("invalid_sandbox_payload") from exc
    if len(raw) > 256 * 1024:
        raise GuardError("sandbox_payload_too_large")
    return raw


def _reject_execution_fields(value, path="root"):
    if isinstance(value, dict):
        for key, child in value.items():
            if not isinstance(key, str):
                raise GuardError("invalid_sandbox_payload")
            if key.casefold() in FORBIDDEN_JOB_KEYS:
                raise GuardError(
                    "sandbox_execution_field_forbidden",
                    path + "." + key,
                )
            _reject_execution_fields(child, path + "." + key)
    elif isinstance(value, list):
        for index, child in enumerate(value):
            _reject_execution_fields(child, f"{path}[{index}]")


def _hex32(value, code):
    if not isinstance(value, str) or HEX32.fullmatch(value) is None:
        raise GuardError(code)
    return value


def _sha256(value, code):
    if not isinstance(value, str) or HASH64.fullmatch(value) is None:
        raise GuardError(code)
    return value
def _absolute_host_path(value):
    """Lexical-only validation; never a final-path or reparse verification."""
    if not isinstance(value, str) or not re.match(r"^[A-Za-z]:[\\/]", value):
        raise GuardError("invalid_sandbox_host_path")
    if len(value.encode("utf-16-le")) // 2 > 32760:
        raise GuardError("invalid_sandbox_host_path")
    if any(ord(ch) < 32 or ord(ch) == 127 for ch in value):
        raise GuardError("invalid_sandbox_host_path")
    tail = value[3:].replace("/", "\\")
    if not tail:
        raise GuardError("sandbox_drive_root_forbidden")
    parts = tail.split("\\")
    for part in parts:
        if (
            not part
            or part in {".", ".."}
            or part[-1] in " ."
            or any(ch in part for ch in '\\/:*?"<>|')
            or RESERVED.match(part)
        ):
            raise GuardError("invalid_sandbox_host_path")
    return str(PureWindowsPath(value[0].upper() + ":\\", *parts))


def _mapping_parts(path):
    return tuple(part.casefold() for part in PureWindowsPath(path).parts)


def _inside_lexical(path, root, *, allow_equal=False):
    child = _mapping_parts(path)
    parent = _mapping_parts(root)
    if child[:len(parent)] != parent:
        return False
    return allow_equal or len(child) > len(parent)


def _reject_mapping_overlap(paths):
    normalized = [_mapping_parts(path) for path in paths if path is not None]
    for index, left in enumerate(normalized):
        for right in normalized[index + 1:]:
            if left[:len(right)] == right or right[:len(left)] == left:
                raise GuardError("sandbox_mapping_overlap")


def _validate_payload(payload):
    if not isinstance(payload, dict):
        raise GuardError("invalid_sandbox_payload")
    safe = clean(payload)
    _reject_execution_fields(safe)
    _canonical(safe)
    return safe


def sandbox_public_policy():
    """Public Phase-B status; it never claims Sandbox capability or launch."""
    return {
        "schema_version": SANDBOX_CONTRACT_VERSION,
        "policy": SANDBOX_POLICY,
        "phase": "offline_contract_staged",
        "capability_probe": "not_performed",
        "windows_sandbox_enabled": None,
        "wsb_cli_available": None,
        "launch_authorized": False,
        "host_paths_final_verified": False,
        "source_reparse_verified": False,
        "outbox_identity_verified": False,
        "networking_required": False,
        "clipboard_required": False,
        "writable_host_mapping": "unique_job_outbox_only",
        "automatic_stop": False,
        "automatic_cleanup": False,
    }


def build_job_manifest(
    *,
    job_id,
    work_id,
    generation,
    operation_id,
    operation,
    payload,
    source_sha256,
    toolchain_sha256=None,
):
    """Build a non-authorizing manifest consumed only by reviewed bootstrap."""
    _hex32(job_id, "invalid_sandbox_job_id")
    _hex32(work_id, "invalid_sandbox_work_id")
    if type(generation) is not int or generation < 1:
        raise GuardError("invalid_sandbox_generation")
    if not isinstance(operation_id, str) or not operation_id or len(operation_id) > 160:
        raise GuardError("invalid_sandbox_operation_id")
    if operation not in OPERATIONS:
        raise GuardError("sandbox_operation_not_allowed")
    _sha256(source_sha256, "invalid_source_digest")
    if toolchain_sha256 is not None:
        _sha256(toolchain_sha256, "invalid_toolchain_digest")
    safe_payload = _validate_payload(payload)
    body = {
        "schema_version": SANDBOX_CONTRACT_VERSION,
        "policy": SANDBOX_POLICY,
        "job_id": job_id,
        "work_id": work_id,
        "generation": generation,
        "operation_id": operation_id,
        "operation": operation,
        "payload": safe_payload,
        "payload_sha256": hashlib.sha256(_canonical(safe_payload)).hexdigest(),
        "source_sha256": source_sha256,
        "toolchain_sha256": toolchain_sha256,
        "sandbox_input": SANDBOX_INPUT,
        "sandbox_output": SANDBOX_OUT,
        "sandbox_toolchain": (
            SANDBOX_TOOLCHAIN if toolchain_sha256 is not None else None
        ),
        "launch_authorized": False,
        "host_mutation_authorized": False,
        "host_delete_authorized": False,
        "network_authorized": False,
        "clipboard_authorized": False,
        "os_boundary_verified": False,
    }
    digest = hashlib.sha256(_canonical(body)).hexdigest()
    return {
        **body,
        "manifest_sha256": digest,
    }


def prepare_offline_job_bundle(
    *,
    job_id,
    work_id,
    generation,
    operation_id,
    operation,
    payload,
    source_sha256,
    jobs_root,
    toolchain_sha256=None,
    toolchain_host=None,
    memory_mb=8192,
):
    """Build and self-check Phase-B artifacts without launch authority."""
    manifest = build_job_manifest(
        job_id=job_id,
        work_id=work_id,
        generation=generation,
        operation_id=operation_id,
        operation=operation,
        payload=payload,
        source_sha256=source_sha256,
        toolchain_sha256=toolchain_sha256,
    )
    request = build_host_request(
        job_manifest=manifest,
        jobs_root=jobs_root,
        toolchain_host=toolchain_host,
    )
    wsb_xml = build_wsb_xml(
        host_request=request,
        memory_mb=memory_mb,
    )
    verification = verify_wsb_xml(
        wsb_xml,
        host_request=request,
        memory_mb=memory_mb,
    )
    return {
        "schema_version": SANDBOX_CONTRACT_VERSION,
        "policy": SANDBOX_POLICY,
        "phase": "offline_contract_staged",
        "manifest": manifest,
        "host_request": request,
        "wsb_xml": wsb_xml,
        "wsb_sha256": hashlib.sha256(wsb_xml.encode("utf8")).hexdigest(),
        "wsb_verification": verification,
        "launch_authorized": False,
        "host_paths_final_verified": False,
        "capability_probe": "not_performed",
    }


def validate_job_manifest(value):
    if not isinstance(value, dict) or set(value) != MANIFEST_FIELDS:
        raise GuardError("invalid_sandbox_manifest")
    _reject_execution_fields(value.get("payload", {}))
    if value.get("schema_version") != SANDBOX_CONTRACT_VERSION:
        raise GuardError("invalid_sandbox_manifest")
    if value.get("policy") != SANDBOX_POLICY:
        raise GuardError("invalid_sandbox_manifest")
    _hex32(value.get("job_id"), "invalid_sandbox_manifest")
    _hex32(value.get("work_id"), "invalid_sandbox_manifest")
    if type(value.get("generation")) is not int or value["generation"] < 1:
        raise GuardError("invalid_sandbox_manifest")
    operation_id = value.get("operation_id")
    if not isinstance(operation_id, str) or not operation_id or len(operation_id) > 160:
        raise GuardError("invalid_sandbox_manifest")
    if value.get("operation") not in OPERATIONS:
        raise GuardError("invalid_sandbox_manifest")
    if value.get("sandbox_input") != SANDBOX_INPUT:
        raise GuardError("invalid_sandbox_manifest")
    if value.get("sandbox_output") != SANDBOX_OUT:
        raise GuardError("invalid_sandbox_manifest")
    _sha256(value.get("source_sha256"), "invalid_sandbox_manifest")
    toolchain = value.get("toolchain_sha256")
    if toolchain is not None:
        _sha256(toolchain, "invalid_sandbox_manifest")
    expected_toolchain = SANDBOX_TOOLCHAIN if toolchain is not None else None
    if value.get("sandbox_toolchain") != expected_toolchain:
        raise GuardError("invalid_sandbox_manifest")
    for field in (
        "launch_authorized",
        "host_mutation_authorized",
        "host_delete_authorized",
        "network_authorized",
        "clipboard_authorized",
        "os_boundary_verified",
    ):
        if value.get(field) is not False:
            raise GuardError("sandbox_authority_forbidden")
    payload = value.get("payload")
    safe_payload = _validate_payload(payload)
    expected_payload = hashlib.sha256(_canonical(safe_payload)).hexdigest()
    if value.get("payload_sha256") != expected_payload:
        raise GuardError("sandbox_manifest_digest_mismatch")
    manifest_digest = value.get("manifest_sha256")
    if not isinstance(manifest_digest, str) or HASH64.fullmatch(manifest_digest) is None:
        raise GuardError("invalid_sandbox_manifest")
    unsigned = {
        key: child
        for key, child in value.items()
        if key != "manifest_sha256"
    }
    expected_manifest = hashlib.sha256(_canonical(unsigned)).hexdigest()
    if manifest_digest != expected_manifest:
        raise GuardError("sandbox_manifest_digest_mismatch")
    return clean(value)


def derive_job_paths(jobs_root, job_id):
    """Derive per-job mappings from the one ChromeDEX-owned jobs root."""
    root = _absolute_host_path(jobs_root)
    if root.casefold() != _absolute_host_path(SANDBOX_JOBS_ROOT).casefold():
        raise GuardError("sandbox_jobs_root_mismatch")
    _hex32(job_id, "invalid_sandbox_job_id")
    base = PureWindowsPath(root) / job_id
    return {
        "job_root": str(base),
        "input_host": str(base / "input"),
        "outbox_host": str(base / "outbox"),
    }


def build_host_request(
    *,
    job_manifest,
    jobs_root,
    toolchain_host=None,
):
    """Describe derived host mappings without granting launch authority."""
    manifest = validate_job_manifest(job_manifest)
    paths = derive_job_paths(jobs_root, manifest["job_id"])
    input_path = paths["input_host"]
    outbox_path = paths["outbox_host"]
    toolchain_path = None
    if toolchain_host is not None:
        toolchain_path = _absolute_host_path(toolchain_host)
        if not _inside_lexical(toolchain_path, _absolute_host_path(TOOLCHAIN_ROOT)):
            raise GuardError("sandbox_toolchain_root_mismatch")
    _reject_mapping_overlap([input_path, outbox_path, toolchain_path])
    if (manifest["toolchain_sha256"] is None) != (toolchain_path is None):
        raise GuardError("sandbox_toolchain_mapping_mismatch")
    body = {
        "schema_version": SANDBOX_CONTRACT_VERSION,
        "policy": SANDBOX_POLICY,
        "job_id": manifest["job_id"],
        "manifest_sha256": manifest["manifest_sha256"],
        "jobs_root": _absolute_host_path(jobs_root),
        "job_root": paths["job_root"],
        "input_host": input_path,
        "outbox_host": outbox_path,
        "toolchain_host": toolchain_path,
        "host_paths_final_verified": False,
        "input_reparse_verified": False,
        "outbox_identity_verified": False,
        "toolchain_identity_verified": False,
        "launch_authorized": False,
    }
    digest = hashlib.sha256(_canonical(body)).hexdigest()
    return {
        **body,
        "host_request_sha256": digest,
    }


def validate_host_request(value):
    if not isinstance(value, dict) or set(value) != HOST_REQUEST_FIELDS:
        raise GuardError("invalid_sandbox_host_request")
    if value.get("schema_version") != SANDBOX_CONTRACT_VERSION:
        raise GuardError("invalid_sandbox_host_request")
    if value.get("policy") != SANDBOX_POLICY:
        raise GuardError("invalid_sandbox_host_request")
    _hex32(value.get("job_id"), "invalid_sandbox_host_request")
    _sha256(value.get("manifest_sha256"), "invalid_sandbox_host_request")
    jobs_root = _absolute_host_path(value.get("jobs_root"))
    derived = derive_job_paths(jobs_root, value["job_id"])
    if value.get("job_root") != derived["job_root"]:
        raise GuardError("sandbox_job_path_mismatch")
    if value.get("input_host") != derived["input_host"]:
        raise GuardError("sandbox_job_path_mismatch")
    if value.get("outbox_host") != derived["outbox_host"]:
        raise GuardError("sandbox_job_path_mismatch")
    input_path = derived["input_host"]
    outbox_path = derived["outbox_host"]
    toolchain = value.get("toolchain_host")
    toolchain_path = _absolute_host_path(toolchain) if toolchain is not None else None
    if toolchain_path is not None and not _inside_lexical(
        toolchain_path, _absolute_host_path(TOOLCHAIN_ROOT)
    ):
        raise GuardError("sandbox_toolchain_root_mismatch")
    _reject_mapping_overlap([input_path, outbox_path, toolchain_path])
    for field in (
        "host_paths_final_verified",
        "input_reparse_verified",
        "outbox_identity_verified",
        "toolchain_identity_verified",
        "launch_authorized",
    ):
        if value.get(field) is not False:
            raise GuardError("sandbox_authority_forbidden")
    digest = value.get("host_request_sha256")
    if not isinstance(digest, str) or HASH64.fullmatch(digest) is None:
        raise GuardError("invalid_sandbox_host_request")
    unsigned = {key: child for key, child in value.items() if key != "host_request_sha256"}
    expected = hashlib.sha256(_canonical(unsigned)).hexdigest()
    if digest != expected:
        raise GuardError("sandbox_host_request_digest_mismatch")
    return clean(value)


def _add(parent, tag, text):
    child = ET.SubElement(parent, tag)
    child.text = str(text)
    return child


def build_wsb_xml(
    *,
    host_request,
    memory_mb=8192,
):
    """Produce fixed-policy WSB XML from a validated derived host request."""
    request = validate_host_request(host_request)
    input_path = request["input_host"]
    outbox_path = request["outbox_host"]
    toolchain_path = request["toolchain_host"]
    _reject_mapping_overlap([input_path, outbox_path, toolchain_path])
    if type(memory_mb) is not int or not 4096 <= memory_mb <= 32768:
        raise GuardError("invalid_sandbox_memory")
    root = ET.Element("Configuration")
    for tag, value in (
        ("VGpu", "Disable"),
        ("Networking", "Disable"),
        ("AudioInput", "Disable"),
        ("VideoInput", "Disable"),
        ("PrinterRedirection", "Disable"),
        ("ClipboardRedirection", "Disable"),
        ("ProtectedClient", "Enable"),
        ("MemoryInMB", str(memory_mb)),
    ):
        _add(root, tag, value)

    mapped = ET.SubElement(root, "MappedFolders")

    def mapping(host, sandbox, read_only):
        node = ET.SubElement(mapped, "MappedFolder")
        _add(node, "HostFolder", host)
        _add(node, "SandboxFolder", sandbox)
        _add(node, "ReadOnly", "true" if read_only else "false")

    mapping(input_path, SANDBOX_INPUT, True)
    mapping(outbox_path, SANDBOX_OUT, False)
    if toolchain_path is not None:
        mapping(toolchain_path, SANDBOX_TOOLCHAIN, True)

    logon = ET.SubElement(root, "LogonCommand")
    _add(logon, "Command", SANDBOX_BOOTSTRAP)
    return ET.tostring(root, encoding="unicode", short_empty_elements=False)


def verify_wsb_xml(
    xml_text,
    *,
    host_request,
    memory_mb=8192,
):
    """Re-parse generated policy and reject any extra capability/mapping."""
    if not isinstance(xml_text, str) or len(xml_text.encode("utf8")) > 128 * 1024:
        raise GuardError("invalid_sandbox_wsb")
    try:
        root = ET.fromstring(xml_text)
    except ET.ParseError as exc:
        raise GuardError("invalid_sandbox_wsb") from exc
    if root.tag != "Configuration":
        raise GuardError("invalid_sandbox_wsb")
    expected_scalars = {
        "VGpu": "Disable",
        "Networking": "Disable",
        "AudioInput": "Disable",
        "VideoInput": "Disable",
        "PrinterRedirection": "Disable",
        "ClipboardRedirection": "Disable",
        "ProtectedClient": "Enable",
        "MemoryInMB": str(memory_mb),
    }
    allowed_top = set(expected_scalars) | {"MappedFolders", "LogonCommand"}
    children = list(root)
    if any(child.tag not in allowed_top for child in children):
        raise GuardError("sandbox_wsb_extra_capability")
    for tag, expected in expected_scalars.items():
        nodes = root.findall(tag)
        if len(nodes) != 1 or (nodes[0].text or "") != expected:
            raise GuardError("sandbox_wsb_policy_mismatch")

    request = validate_host_request(host_request)
    expected_mappings = [
        (request["input_host"], SANDBOX_INPUT, "true"),
        (request["outbox_host"], SANDBOX_OUT, "false"),
    ]
    if request["toolchain_host"] is not None:
        expected_mappings.append(
            (
                request["toolchain_host"],
                SANDBOX_TOOLCHAIN,
                "true",
            )
        )
    mapped_nodes = root.findall("./MappedFolders/MappedFolder")
    if len(mapped_nodes) != len(expected_mappings):
        raise GuardError("sandbox_wsb_mapping_mismatch")
    actual = []
    for node in mapped_nodes:
        tags = [child.tag for child in list(node)]
        if sorted(tags) != ["HostFolder", "ReadOnly", "SandboxFolder"]:
            raise GuardError("sandbox_wsb_mapping_mismatch")
        actual.append(
            (
                node.findtext("HostFolder", ""),
                node.findtext("SandboxFolder", ""),
                node.findtext("ReadOnly", ""),
            )
        )
    if actual != expected_mappings:
        raise GuardError("sandbox_wsb_mapping_mismatch")

    commands = root.findall("./LogonCommand/Command")
    if len(commands) != 1 or (commands[0].text or "") != SANDBOX_BOOTSTRAP:
        raise GuardError("sandbox_wsb_logon_mismatch")
    mapped_roots = root.findall("MappedFolders")
    if len(mapped_roots) != 1:
        raise GuardError("sandbox_wsb_mapping_mismatch")
    if any(child.tag != "MappedFolder" for child in list(mapped_roots[0])):
        raise GuardError("sandbox_wsb_mapping_mismatch")
    logon_roots = root.findall("LogonCommand")
    if len(logon_roots) != 1:
        raise GuardError("sandbox_wsb_logon_mismatch")
    if [child.tag for child in list(logon_roots[0])] != ["Command"]:
        raise GuardError("sandbox_wsb_logon_mismatch")
    return {
        "policy": SANDBOX_POLICY,
        "networking": "disabled",
        "clipboard": "disabled",
        "protected_client": True,
        "mapping_count": len(expected_mappings),
        "writable_mapping_count": 1,
        "launch_authorized": False,
        "host_paths_final_verified": False,
    }
