"""Windows handle-verified source snapshot for ChromeDEX Sandbox jobs.

No delete, cleanup, subprocess, shell, network, Sandbox launch or host process
control exists here. The source tree is read-only; output is a unique job input.
"""
from __future__ import annotations

import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path, PureWindowsPath
import re
import zipfile

from .safety import GuardError, atomic_json
from .sandbox_contract import (
    SANDBOX_CONTRACT_VERSION,
    SANDBOX_POLICY,
    derive_job_paths,
    validate_host_request,
    validate_job_manifest,
)


FILE_ATTRIBUTE_DIRECTORY = 0x10
FILE_ATTRIBUTE_REPARSE_POINT = 0x400
INVALID_FILE_ATTRIBUTES = 0xFFFFFFFF
GENERIC_READ = 0x80000000
FILE_SHARE_READ = 0x1
FILE_SHARE_WRITE = 0x2
FILE_SHARE_DELETE = 0x4
OPEN_EXISTING = 3
FILE_FLAG_BACKUP_SEMANTICS = 0x02000000
FILE_FLAG_OPEN_REPARSE_POINT = 0x00200000
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
MAX_FILES = 5000
MAX_BYTES = 128 * 1024 * 1024
EXCLUDED_DIRS = frozenset(
    {
        ".git", ".runtime", ".worktrees", "node_modules",
        "__pycache__", ".pytest_cache", "verification", "toolchains", "workspaces",
    }
)
SENSITIVE_NAMES = frozenset(
    {
        ".env", "auth.json", "credentials.json", "secrets.json",
        "id_rsa", "id_ed25519",
    }
)
SENSITIVE_SUFFIXES = frozenset({".pem", ".pfx", ".p12", ".key"})
class _FileTime(ctypes.Structure):
    _fields_ = [
        ("dwLowDateTime", wintypes.DWORD),
        ("dwHighDateTime", wintypes.DWORD),
    ]


class _ByHandleInfo(ctypes.Structure):
    _fields_ = [
        ("dwFileAttributes", wintypes.DWORD),
        ("ftCreationTime", _FileTime),
        ("ftLastAccessTime", _FileTime),
        ("ftLastWriteTime", _FileTime),
        ("dwVolumeSerialNumber", wintypes.DWORD),
        ("nFileSizeHigh", wintypes.DWORD),
        ("nFileSizeLow", wintypes.DWORD),
        ("nNumberOfLinks", wintypes.DWORD),
        ("nFileIndexHigh", wintypes.DWORD),
        ("nFileIndexLow", wintypes.DWORD),
    ]


def _kernel32():
    if os.name != "nt":
        raise GuardError("windows_required")
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.GetFileAttributesW.argtypes = [wintypes.LPCWSTR]
    kernel32.GetFileAttributesW.restype = wintypes.DWORD
    kernel32.CreateFileW.argtypes = [
        wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
        wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
    ]
    kernel32.CreateFileW.restype = wintypes.HANDLE
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel32.CloseHandle.restype = wintypes.BOOL
    kernel32.GetFinalPathNameByHandleW.argtypes = [
        wintypes.HANDLE, wintypes.LPWSTR, wintypes.DWORD, wintypes.DWORD,
    ]
    kernel32.GetFinalPathNameByHandleW.restype = wintypes.DWORD
    kernel32.GetFileInformationByHandle.argtypes = [
        wintypes.HANDLE, ctypes.POINTER(_ByHandleInfo),
    ]
    kernel32.GetFileInformationByHandle.restype = wintypes.BOOL
    kernel32.ReadFile.argtypes = [
        wintypes.HANDLE,
        wintypes.LPVOID,
        wintypes.DWORD,
        ctypes.POINTER(wintypes.DWORD),
        wintypes.LPVOID,
    ]
    kernel32.ReadFile.restype = wintypes.BOOL
    return kernel32


def _attributes(path):
    value = _kernel32().GetFileAttributesW(str(path))
    if value == INVALID_FILE_ATTRIBUTES:
        raise GuardError("snapshot_path_unavailable", str(path))
    return int(value)
def _open_handle(path, *, open_reparse=False, deny_mutation=False):
    flags = FILE_FLAG_BACKUP_SEMANTICS
    if open_reparse:
        flags |= FILE_FLAG_OPEN_REPARSE_POINT
    share = FILE_SHARE_READ if deny_mutation else (
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE
    )
    handle = _kernel32().CreateFileW(
        str(path),
        GENERIC_READ,
        share,
        None,
        OPEN_EXISTING,
        flags,
        None,
    )
    if handle == INVALID_HANDLE_VALUE:
        raise GuardError("snapshot_open_failed", str(path))
    return handle


def _close_handle(handle):
    _kernel32().CloseHandle(handle)


def _handle_info(handle):
    info = _ByHandleInfo()
    if not _kernel32().GetFileInformationByHandle(handle, ctypes.byref(info)):
        raise GuardError("snapshot_identity_failed")
    return {
        "attributes": int(info.dwFileAttributes),
        "volume_serial": int(info.dwVolumeSerialNumber),
        "file_index": (
            (int(info.nFileIndexHigh) << 32) | int(info.nFileIndexLow)
        ),
        "size": (
            (int(info.nFileSizeHigh) << 32) | int(info.nFileSizeLow)
        ),
        "last_write": (
            (int(info.ftLastWriteTime.dwHighDateTime) << 32)
            | int(info.ftLastWriteTime.dwLowDateTime)
        ),
    }


def _final_path(handle):
    kernel32 = _kernel32()
    # Windows extended paths are bounded below 32K UTF-16 code units. Avoid a
    # NULL-buffer probe so validation does not depend on undocumented pointer
    # behavior across Windows builds.
    buffer = ctypes.create_unicode_buffer(32768)
    written = kernel32.GetFinalPathNameByHandleW(
        handle, buffer, len(buffer), 0
    )
    if not written or written >= len(buffer):
        raise GuardError("snapshot_final_path_failed")
    value = buffer.value
    if value.startswith(r"\\?\UNC" + "\\"):
        raise GuardError("snapshot_unc_path_forbidden")
    if value.startswith(r"\\?" + "\\"):
        value = value[4:]
    if not re.match(r"^[A-Za-z]:\\", value):
        raise GuardError("snapshot_final_path_invalid")
    return str(PureWindowsPath(value))
def _identity(path, *, reject_reparse=True):
    handle = _open_handle(path, open_reparse=reject_reparse)
    try:
        info = _handle_info(handle)
        if reject_reparse and info["attributes"] & FILE_ATTRIBUTE_REPARSE_POINT:
            raise GuardError("snapshot_reparse_point", str(path))
        final = _final_path(handle)
        return {"path": final, **info}
    finally:
        _close_handle(handle)


def _parts(value):
    return tuple(part.casefold() for part in PureWindowsPath(value).parts)


def _inside(final_path, root_final, *, allow_equal=True):
    path_parts = _parts(final_path)
    root_parts = _parts(root_final)
    if path_parts[:len(root_parts)] != root_parts:
        return False
    return allow_equal or len(path_parts) > len(root_parts)


def _same_path(left, right):
    return _parts(left) == _parts(right)


def _reject_reparse_chain(path):
    absolute = Path(path).absolute()
    parts = absolute.parts
    if not parts or not re.match(r"^[A-Za-z]:\\$", parts[0]):
        raise GuardError("snapshot_path_invalid", str(path))
    current = Path(parts[0])
    for part in parts[1:]:
        current = current / part
        if _attributes(current) & FILE_ATTRIBUTE_REPARSE_POINT:
            raise GuardError("snapshot_reparse_component", str(current))


def _sensitive(relative):
    path = PureWindowsPath(relative)
    name = path.name.casefold()
    if name in SENSITIVE_NAMES or name.startswith(".env."):
        return True
    return path.suffix.casefold() in SENSITIVE_SUFFIXES


def _read_locked_handle(handle, expected_size):
    kernel32 = _kernel32()
    remaining = expected_size
    chunks = []
    while remaining:
        amount = min(1024 * 1024, remaining)
        buffer = ctypes.create_string_buffer(amount)
        read = wintypes.DWORD(0)
        if not kernel32.ReadFile(
            handle,
            buffer,
            amount,
            ctypes.byref(read),
            None,
        ):
            raise GuardError("snapshot_read_failed")
        if read.value == 0:
            raise GuardError("snapshot_short_read")
        chunks.append(buffer.raw[: read.value])
        remaining -= read.value
    extra = ctypes.create_string_buffer(1)
    extra_read = wintypes.DWORD(0)
    if not kernel32.ReadFile(
        handle,
        extra,
        1,
        ctypes.byref(extra_read),
        None,
    ):
        raise GuardError("snapshot_read_failed")
    if extra_read.value:
        raise GuardError("snapshot_changed_during_read")
    return b"".join(chunks)


def _stable_file(path, root_final, remaining):
    _reject_reparse_chain(path)
    handle = _open_handle(
        path,
        open_reparse=True,
        deny_mutation=True,
    )
    try:
        before = _handle_info(handle)
        final = _final_path(handle)
        if before["attributes"] & FILE_ATTRIBUTE_REPARSE_POINT:
            raise GuardError("snapshot_reparse_point", str(path))
        if before["attributes"] & FILE_ATTRIBUTE_DIRECTORY:
            raise GuardError("snapshot_expected_file", str(path))
        expected = str(PureWindowsPath(Path(path).absolute()))
        if not _inside(final, root_final):
            raise GuardError("snapshot_final_path_escape", final)
        if not _same_path(final, expected):
            raise GuardError("snapshot_final_path_mismatch", str(path))
        if before["size"] > remaining:
            raise GuardError("snapshot_limit")
        data = _read_locked_handle(handle, before["size"])
        after = _handle_info(handle)
    finally:
        _close_handle(handle)
    if len(data) != before["size"] or len(data) > remaining:
        raise GuardError("snapshot_limit")
    for field in ("volume_serial", "file_index", "size", "last_write"):
        if before[field] != after[field]:
            raise GuardError("snapshot_changed_during_read", str(path))
    return data, final, before
def collect_source(
    root,
    *,
    max_files=MAX_FILES,
    max_bytes=MAX_BYTES,
    excluded_relative_files=(),
):
    """Read a stable, bounded tree; reject secret/reparse/final-path escapes."""
    if type(max_files) is not int or not 1 <= max_files <= MAX_FILES:
        raise GuardError("snapshot_limit_invalid")
    if type(max_bytes) is not int or not 1 <= max_bytes <= MAX_BYTES:
        raise GuardError("snapshot_limit_invalid")
    if not isinstance(excluded_relative_files, (tuple, list, set, frozenset)):
        raise GuardError("snapshot_excluded_files_invalid")
    excluded_files = set()
    for item in excluded_relative_files:
        if not isinstance(item, str) or not item:
            raise GuardError("snapshot_excluded_files_invalid")
        candidate = PureWindowsPath(item)
        if candidate.is_absolute() or ".." in candidate.parts or "." in candidate.parts:
            raise GuardError("snapshot_excluded_files_invalid")
        excluded_files.add(candidate.as_posix().casefold())
    source = Path(root).absolute()
    _reject_reparse_chain(source)
    root_identity = _identity(source)
    if not root_identity["attributes"] & FILE_ATTRIBUTE_DIRECTORY:
        raise GuardError("snapshot_root_not_directory")
    root_final = root_identity["path"]
    expected_root = str(PureWindowsPath(source))
    if not _same_path(root_final, expected_root):
        raise GuardError("snapshot_root_final_path_mismatch")

    stack = [(source, PureWindowsPath("."))]
    files = []
    total = 0
    while stack:
        folder, relative_folder = stack.pop()
        _reject_reparse_chain(folder)
        folder_identity = _identity(folder)
        expected_folder = str(PureWindowsPath(folder.absolute()))
        if not _inside(folder_identity["path"], root_final):
            raise GuardError(
                "snapshot_final_path_escape", folder_identity["path"]
            )
        if not _same_path(folder_identity["path"], expected_folder):
            raise GuardError("snapshot_final_path_mismatch", str(folder))
        try:
            with os.scandir(folder) as iterator:
                entries = sorted(
                    iterator,
                    key=lambda entry: entry.name.casefold(),
                )
        except OSError as exc:
            raise GuardError("snapshot_scan_failed", str(folder)) from exc

        child_dirs = []
        for entry in entries:
            relative = (
                PureWindowsPath(entry.name)
                if str(relative_folder) == "."
                else relative_folder / entry.name
            )
            attrs = _attributes(entry.path)
            if attrs & FILE_ATTRIBUTE_REPARSE_POINT:
                raise GuardError("snapshot_reparse_point", str(relative))
            if attrs & FILE_ATTRIBUTE_DIRECTORY:
                if entry.name.casefold() in EXCLUDED_DIRS:
                    continue
                child_dirs.append((Path(entry.path), relative))
                continue
            if relative.as_posix().casefold() in excluded_files:
                continue
            if _sensitive(relative):
                raise GuardError("snapshot_sensitive_file", str(relative))
            if len(files) >= max_files:
                raise GuardError("snapshot_limit")
            data, final, info = _stable_file(
                Path(entry.path),
                root_final,
                max_bytes - total,
            )
            total += len(data)
            files.append(
                {
                    "path": relative.as_posix(),
                    "size": len(data),
                    "sha256": hashlib.sha256(data).hexdigest(),
                    "volume_serial": info["volume_serial"],
                    "file_index": info["file_index"],
                    "final_path_sha256": hashlib.sha256(
                        final.casefold().encode("utf8")
                    ).hexdigest(),
                    "_data": data,
                }
            )
        stack.extend(reversed(child_dirs))

    public = [
        {key: value for key, value in row.items() if key != "_data"}
        for row in files
    ]
    content_manifest = [
        {
            "path": row["path"],
            "size": row["size"],
            "sha256": row["sha256"],
        }
        for row in files
    ]
    manifest_raw = json.dumps(
        public,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
    ).encode("utf8")
    content_raw = json.dumps(
        content_manifest,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
    ).encode("utf8")
    return {
        "root_final": root_final,
        "root_volume_serial": root_identity["volume_serial"],
        "root_file_index": root_identity["file_index"],
        "files": files,
        "public_files": public,
        "file_count": len(files),
        "bytes": total,
        "manifest_sha256": hashlib.sha256(manifest_raw).hexdigest(),
        "content_manifest_sha256": hashlib.sha256(content_raw).hexdigest(),
    }
def _write_bundle(path, files):
    path = Path(path)
    with path.open("xb") as raw:
        with zipfile.ZipFile(
            raw,
            "w",
            compression=zipfile.ZIP_STORED,
            allowZip64=True,
            strict_timestamps=False,
        ) as archive:
            for row in files:
                info = zipfile.ZipInfo(
                    row["path"],
                    date_time=(1980, 1, 1, 0, 0, 0),
                )
                info.compress_type = zipfile.ZIP_STORED
                info.create_system = 3
                info.external_attr = 0o100644 << 16
                archive.writestr(info, row["_data"])
    hasher = hashlib.sha256()
    with path.open("rb") as stream:
        while True:
            block = stream.read(1024 * 1024)
            if not block:
                break
            hasher.update(block)
    return hasher.hexdigest()


def _directory_empty(path):
    try:
        with os.scandir(path) as entries:
            return next(entries, None) is None
    except OSError as exc:
        raise GuardError("snapshot_directory_check_failed", str(path)) from exc


def prepare_source_bundle(
    *,
    source_root,
    job_manifest,
    host_request,
    max_files=MAX_FILES,
    max_bytes=MAX_BYTES,
    excluded_relative_files=(),
):
    """Create a unique job input/outbox and deterministic source bundle.

    host_request remains non-authorizing. This function returns a separate
    verification receipt; it never flips launch_authorized to true.
    """
    manifest_contract = validate_job_manifest(job_manifest)
    request = validate_host_request(host_request)
    if request["manifest_sha256"] != manifest_contract["manifest_sha256"]:
        raise GuardError("snapshot_manifest_request_mismatch")
    if request["job_id"] != manifest_contract["job_id"]:
        raise GuardError("snapshot_manifest_request_mismatch")
    paths = derive_job_paths(request["jobs_root"], request["job_id"])
    if request["input_host"] != paths["input_host"]:
        raise GuardError("snapshot_host_request_mismatch")
    if request["outbox_host"] != paths["outbox_host"]:
        raise GuardError("snapshot_host_request_mismatch")

    job_root = Path(paths["job_root"])
    if job_root.exists():
        raise GuardError("snapshot_job_already_exists")
    jobs_root = Path(request["jobs_root"])
    jobs_parent = jobs_root.parent
    if not jobs_parent.is_dir():
        raise GuardError("snapshot_jobs_parent_missing")
    _reject_reparse_chain(jobs_parent)
    parent_identity = _identity(jobs_parent)
    if not _same_path(parent_identity["path"], str(jobs_parent)):
        raise GuardError("snapshot_jobs_parent_final_path_mismatch")
    if not jobs_root.exists():
        jobs_root.mkdir(exist_ok=False)
    _reject_reparse_chain(jobs_root)
    jobs_identity = _identity(jobs_root)
    if not _same_path(jobs_identity["path"], str(jobs_root)):
        raise GuardError("snapshot_jobs_root_final_path_mismatch")
    job_root.mkdir(exist_ok=False)
    input_dir = Path(paths["input_host"])
    outbox_dir = Path(paths["outbox_host"])
    input_dir.mkdir(exist_ok=False)
    outbox_dir.mkdir(exist_ok=False)

    for folder in (job_root, input_dir, outbox_dir):
        _reject_reparse_chain(folder)
    if not _directory_empty(input_dir) or not _directory_empty(outbox_dir):
        raise GuardError("snapshot_job_directory_not_empty")

    snapshot = collect_source(
        source_root,
        max_files=max_files,
        max_bytes=max_bytes,
        excluded_relative_files=excluded_relative_files,
    )
    if snapshot["content_manifest_sha256"] != manifest_contract["source_sha256"]:
        raise GuardError("snapshot_source_digest_mismatch")
    bundle_path = input_dir / "source.bundle.zip"
    bundle_sha256 = _write_bundle(bundle_path, snapshot["files"])
    manifest = {
        "schema_version": SANDBOX_CONTRACT_VERSION,
        "policy": SANDBOX_POLICY,
        "job_id": request["job_id"],
        "host_request_sha256": request["host_request_sha256"],
        "source_root_final_sha256": hashlib.sha256(
            snapshot["root_final"].casefold().encode("utf8")
        ).hexdigest(),
        "source_root_volume_serial": snapshot["root_volume_serial"],
        "source_root_file_index": snapshot["root_file_index"],
        "file_count": snapshot["file_count"],
        "bytes": snapshot["bytes"],
        "files_manifest_sha256": snapshot["manifest_sha256"],
        "content_manifest_sha256": snapshot["content_manifest_sha256"],
        "contract_source_sha256": manifest_contract["source_sha256"],
        "contract_manifest_sha256": manifest_contract["manifest_sha256"],
        "bundle": bundle_path.name,
        "bundle_sha256": bundle_sha256,
        "complete": True,
    }
    atomic_json(input_dir / "source-manifest.json", manifest)
    job_identity = _identity(job_root)
    input_identity = _identity(input_dir)
    outbox_identity = _identity(outbox_dir)
    if not _inside(job_identity["path"], jobs_identity["path"], allow_equal=False):
        raise GuardError("snapshot_job_final_path_escape")
    if not _inside(input_identity["path"], job_identity["path"], allow_equal=False):
        raise GuardError("snapshot_input_final_path_escape")
    if not _inside(outbox_identity["path"], job_identity["path"], allow_equal=False):
        raise GuardError("snapshot_outbox_final_path_escape")
    if len({
        jobs_identity["volume_serial"],
        job_identity["volume_serial"],
        input_identity["volume_serial"],
        outbox_identity["volume_serial"],
    }) != 1:
        raise GuardError("snapshot_job_volume_mismatch")
    if not _directory_empty(outbox_dir):
        raise GuardError("snapshot_outbox_not_empty")

    receipt = {
        "schema_version": SANDBOX_CONTRACT_VERSION,
        "policy": SANDBOX_POLICY,
        "job_id": request["job_id"],
        "host_request_sha256": request["host_request_sha256"],
        "contract_manifest_sha256": manifest_contract["manifest_sha256"],
        "contract_source_sha256": manifest_contract["source_sha256"],
        "source_bundle_sha256": bundle_sha256,
        "source_file_count": snapshot["file_count"],
        "source_bytes": snapshot["bytes"],
        "input_final_path_sha256": hashlib.sha256(
            input_identity["path"].casefold().encode("utf8")
        ).hexdigest(),
        "input_volume_serial": input_identity["volume_serial"],
        "input_file_index": input_identity["file_index"],
        "outbox_final_path_sha256": hashlib.sha256(
            outbox_identity["path"].casefold().encode("utf8")
        ).hexdigest(),
        "outbox_volume_serial": outbox_identity["volume_serial"],
        "outbox_file_index": outbox_identity["file_index"],
        "jobs_root_final_path_sha256": hashlib.sha256(
            jobs_identity["path"].casefold().encode("utf8")
        ).hexdigest(),
        "job_root_final_path_sha256": hashlib.sha256(
            job_identity["path"].casefold().encode("utf8")
        ).hexdigest(),
        "job_root_volume_serial": job_identity["volume_serial"],
        "job_root_file_index": job_identity["file_index"],
        "source_reparse_verified": True,
        "input_reparse_verified": True,
        "outbox_reparse_verified": True,
        "outbox_empty_verified": True,
        "host_paths_final_verified": True,
        "launch_authorized": False,
        "automatic_cleanup": False,
    }
    receipt_raw = json.dumps(
        receipt,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
    ).encode("utf8")
    receipt["verification_sha256"] = hashlib.sha256(receipt_raw).hexdigest()
    atomic_json(job_root / "host-verification.json", receipt)
    return receipt
