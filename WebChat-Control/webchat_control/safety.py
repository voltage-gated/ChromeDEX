"""Validation and bounded, content-based workspace snapshots."""
from __future__ import annotations
import hashlib
import json
import os
import re
from pathlib import Path
from typing import Any

class GuardError(RuntimeError):
    """An action must not proceed; code is safe to display in the control UI."""
    def __init__(self, code: str, detail: str = ''):
        self.code, self.detail = code, detail
        super().__init__(code + (': ' + detail if detail else ''))

def digest(value: Any) -> str:
    return hashlib.sha256(json.dumps(value, sort_keys=True, ensure_ascii=False,
                                      separators=(',', ':')).encode('utf-8')).hexdigest()

def secret_digest(value: str) -> str:
    return hashlib.sha256(value.encode('utf-8')).hexdigest()

def redact(text: str) -> str:
    text = re.sub(r'(?i)(bearer\s+)[\w.\-/+=]+', r'\1[REDACTED]', str(text))
    text = re.sub(r'(?i)((?:token|api[_-]?key|password|secret|cookie)\s*[=:]\s*)[^\s,;]+',
                  r'\1[REDACTED]', text)
    return text[:8000]

def clean(value: Any) -> Any:
    if isinstance(value, str):
        return redact(value)
    if isinstance(value, list):
        return [clean(v) for v in value]
    if isinstance(value, dict):
        return {k: ('[REDACTED]' if re.search(r'(?i)(token|password|secret|cookie)', k)
                    else clean(v)) for k, v in value.items()}
    return value

def checked_root(root: str | Path, allowed: list[Path]) -> Path:
    try:
        p = Path(root).resolve(strict=True)
    except (OSError, ValueError) as exc:
        raise GuardError('invalid_root', str(exc)) from exc
    if not p.is_dir():
        raise GuardError('root_not_directory')
    if not any(p.is_relative_to(base.resolve()) for base in allowed):
        raise GuardError('outside_allowed_roots')
    return p

def snapshot(root: str | Path, max_files: int = 2000, max_bytes: int = 64 * 1024 * 1024) -> dict:
    """Fail closed on symlinks, mutation, unreadable or oversized trees."""
    p = Path(root).resolve(strict=True)
    rows, total = [], 0
    for folder, dirs, files in os.walk(p, followlinks=False):
        dirs[:] = sorted(d for d in dirs if d not in {'.git', '.runtime', '__pycache__', '.pytest_cache'})
        for name in dirs + sorted(files):
            f = Path(folder) / name
            if f.is_symlink():
                raise GuardError('snapshot_symlink', str(f.relative_to(p)))
        for name in sorted(files):
            f = Path(folder) / name
            if len(rows) >= max_files:
                raise GuardError('snapshot_limit')
            a = f.stat()
            total += a.st_size
            if total > max_bytes:
                raise GuardError('snapshot_limit')
            data = f.read_bytes()
            b = f.stat()
            if (a.st_mtime_ns, a.st_size) != (b.st_mtime_ns, b.st_size) or len(data) != a.st_size:
                raise GuardError('snapshot_changed_during_read')
            rows.append({'path': f.relative_to(p).as_posix(), 'size': len(data),
                         'sha256': hashlib.sha256(data).hexdigest()})
    return {'digest': digest(rows), 'files': rows, 'bytes': total, 'complete': True}

def atomic_json(path: Path, value: Any, private: bool = False) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    import uuid
    tmp = path.with_name(path.name + '.' + uuid.uuid4().hex + '.tmp')
    with open(tmp, 'x', encoding='utf-8', newline='\n') as out:
        if private:
            os.chmod(tmp, 0o600)
        json.dump(value, out, ensure_ascii=False, indent=2)
        out.flush()
        os.fsync(out.fileno())
    # Lockdown phase: do not auto-delete a failed temporary write. If replace
    # fails, the uniquely named temp file is preserved as evidence for review.
    os.replace(tmp, path)
