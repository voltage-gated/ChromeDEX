"""Durable state. Every authoritative mutation uses one SQLite transaction."""
from __future__ import annotations
from contextlib import contextmanager, closing
from pathlib import Path
import hmac
import hashlib
import json
import secrets
import sqlite3
import time
import uuid
from typing import Callable
from . import __version__
from .execution_lockdown import public_lockdown_policy
from .planner_contract import planner_public_policy, queue_projection
from .sandbox_contract import sandbox_public_policy
from .sandbox_capability_state import public_sandbox_capability
from .sandbox_boundary_state import public_sandbox_boundary
from .sandbox_registry import public_sandbox_registry
from .safety import GuardError, checked_root, clean, digest, secret_digest

TOOLS = ('AD', 'DS', 'CCCC', 'CoS', 'DC')
ACTIVE = ('accepted', 'running', 'unknown')
OBS_TTL = 300
SCHEMA_VERSION = 4

class Store:
    def __init__(self, home: str | Path, clock: Callable[[], float] = time.time):
        self.home = Path(home).resolve()
        self.runtime = self.home / '.runtime'
        self.runtime.mkdir(parents=True, exist_ok=True)
        self.db = self.runtime / 'control.sqlite3'
        self.clock = clock
        (self.home / 'workspaces').mkdir(exist_ok=True)
        self.allowed = [self.home / 'workspaces']
        # Explicitly configured roots only. Never infer production project consent.
        config = self.home / 'config.json'
        if config.exists():
            values = json.loads(config.read_text('utf-8')).get('allowed_roots', [])
            self.allowed += [Path(v).resolve() for v in values]
        with closing(self.connect()) as c:
            c.executescript('''
                PRAGMA journal_mode=WAL;
                CREATE TABLE IF NOT EXISTS projects(id TEXT PRIMARY KEY,data TEXT NOT NULL);
                CREATE TABLE IF NOT EXISTS works(id TEXT PRIMARY KEY,lane TEXT UNIQUE NOT NULL,data TEXT NOT NULL);
                CREATE TABLE IF NOT EXISTS runs(id TEXT PRIMARY KEY,work_id TEXT NOT NULL,operation_key TEXT NOT NULL,
                    data TEXT NOT NULL, UNIQUE(work_id,operation_key));
                CREATE TABLE IF NOT EXISTS observations(work_id TEXT NOT NULL,generation INTEGER NOT NULL,
                    tool TEXT NOT NULL,data TEXT NOT NULL,PRIMARY KEY(work_id,generation,tool));
                CREATE TABLE IF NOT EXISTS proposals(id TEXT PRIMARY KEY,work_id TEXT NOT NULL,data TEXT NOT NULL);
                CREATE TABLE IF NOT EXISTS events(seq INTEGER PRIMARY KEY AUTOINCREMENT,at REAL,work_id TEXT,kind TEXT,data TEXT);
                CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY,data TEXT NOT NULL);
            ''')
        self._ensure_schema()

    def connect(self):
        c = sqlite3.connect(self.db, timeout=10, isolation_level=None)
        c.row_factory = sqlite3.Row
        c.execute('PRAGMA busy_timeout=10000')
        c.execute('PRAGMA synchronous=FULL')
        return c

    @contextmanager
    def tx(self):
        c = self.connect()
        try:
            c.execute('BEGIN IMMEDIATE')
            yield c
            c.commit()
        except Exception:
            c.rollback()
            raise
        finally:
            c.close()

    def _ensure_schema(self):
        with self.tx() as c:
            row = c.execute('SELECT data FROM meta WHERE key=?', ('schema_version',)).fetchone()
            version = json.loads(row['data']) if row else 1
            if version == 1:
                self._migrate_v1_to_v2(c)
                version = 2
            if version == 2:
                self._migrate_v2_to_v3(c)
                version = 3
            if version == 3:
                self._migrate_v3_to_v4(c)
                version = 4
            if version != SCHEMA_VERSION:
                raise GuardError('unsupported_schema_version', str(version))

    def _migrate_v1_to_v2(self, c):
        for row in c.execute('SELECT data FROM works ORDER BY rowid').fetchall():
            w = json.loads(row['data'])
            project_id = uuid.uuid4().hex
            project = {
                'id': project_id,
                'name': w['title'],
                'project_root': w['root'],
                'created_at': w['created_at'],
                'updated_at': self.clock(),
            }
            w.update(project_id=project_id, role='MAIN', parent_work_id=None)
            c.execute('INSERT INTO projects VALUES(?,?)',
                      (project_id, json.dumps(project, ensure_ascii=False)))
            c.execute('UPDATE works SET data=? WHERE id=?',
                      (json.dumps(w, ensure_ascii=False), w['id']))
        c.execute('INSERT OR REPLACE INTO meta VALUES(?,?)',
                  ('schema_version', json.dumps(2)))

    def _migrate_v2_to_v3(self, c):
        c.executescript('''
            CREATE TABLE IF NOT EXISTS provider_instances(id TEXT PRIMARY KEY,data TEXT NOT NULL);
            CREATE TABLE IF NOT EXISTS browser_tabs(
                work_id TEXT NOT NULL,generation INTEGER NOT NULL,data TEXT NOT NULL,
                PRIMARY KEY(work_id,generation));
            CREATE TABLE IF NOT EXISTS dispatches(
                id TEXT PRIMARY KEY,work_id TEXT NOT NULL,generation INTEGER NOT NULL,
                request_key TEXT NOT NULL,prompt_sha256 TEXT NOT NULL,data TEXT NOT NULL,
                UNIQUE(work_id,generation,request_key));
            CREATE TABLE IF NOT EXISTS tool_events(
                event_id TEXT PRIMARY KEY,work_id TEXT NOT NULL,generation INTEGER NOT NULL,
                operation_id TEXT NOT NULL,tool TEXT NOT NULL,data TEXT NOT NULL);
        ''')
        c.execute('INSERT OR REPLACE INTO meta VALUES(?,?)',
                  ('schema_version', json.dumps(3)))

    def _migrate_v3_to_v4(self, c):
        c.executescript('''
            CREATE TABLE IF NOT EXISTS gateway_backends(
                id TEXT PRIMARY KEY,
                work_id TEXT NOT NULL,
                generation INTEGER NOT NULL,
                data TEXT NOT NULL,
                UNIQUE(work_id,generation));
            CREATE TABLE IF NOT EXISTS gateway_operations(
                id TEXT PRIMARY KEY,
                work_id TEXT NOT NULL,
                generation INTEGER NOT NULL,
                operation_id TEXT NOT NULL,
                tool TEXT NOT NULL,
                payload_sha256 TEXT NOT NULL,
                data TEXT NOT NULL,
                UNIQUE(work_id,generation,operation_id));
            CREATE TABLE IF NOT EXISTS gateway_processes(
                handle TEXT PRIMARY KEY,
                work_id TEXT NOT NULL,
                generation INTEGER NOT NULL,
                data TEXT NOT NULL);
        ''')
        c.execute('INSERT OR REPLACE INTO meta VALUES(?,?)',
                  ('schema_version', json.dumps(4)))

    def projects(self):
        with closing(self.connect()) as c:
            return [json.loads(row['data']) for row in c.execute('SELECT data FROM projects ORDER BY rowid')]

    def get_project(self, project_id):
        with closing(self.connect()) as c:
            row = c.execute('SELECT data FROM projects WHERE id=?', (project_id,)).fetchone()
            if not row:
                raise GuardError('project_not_found')
            return json.loads(row['data'])

    def project_main(self, project_id, *, conn=None):
        c = conn or self.connect()
        try:
            row = c.execute(
                'SELECT data FROM projects WHERE id=?',
                (project_id,),
            ).fetchone()
            if not row:
                raise GuardError('project_not_found')
            members = [
                json.loads(item['data'])
                for item in c.execute('SELECT data FROM works ORDER BY lane')
                if json.loads(item['data']).get('project_id') == project_id
            ]
            mains = [
                work for work in members
                if work.get('role') == 'MAIN'
            ]
            if len(mains) != 1:
                raise GuardError('project_main_missing')
            return self._public_work(mains[0])
        finally:
            if conn is None:
                c.close()

    def bind_main_chat(self, project_id, generation, chat_url):
        if (
            not isinstance(chat_url, str)
            or not chat_url.startswith('https://chatgpt.com/c/')
        ):
            raise GuardError('invalid_chat_url')
        with self.tx() as c:
            main = self.project_main(project_id, conn=c)
            if main['generation'] != generation:
                raise GuardError('stale_generation')
            current = self._work(c, main['id'])
            if current['session_state'] != 'active':
                raise GuardError('new_session_not_attached')
            existing = current.get('chat_url') or ''
            if existing and existing != chat_url:
                raise GuardError('main_chat_binding_conflict')
            if existing == chat_url:
                return self._public_work(current)
            current['chat_url'] = chat_url
            current['web_state'] = 'responding'
            self._save(c, current)
            self._event(
                c,
                current['id'],
                'main_chat_bound',
                {
                    'project_id': project_id,
                    'generation': generation,
                },
            )
        return self.get_work(main['id'])

    def rename_project_main(self, project_id, name, main_title):
        if (
            not isinstance(name, str)
            or not name.strip()
            or len(name.strip()) > 160
        ):
            raise GuardError('invalid_project_name')
        if (
            not isinstance(main_title, str)
            or not main_title.strip()
            or len(main_title.strip()) > 160
        ):
            raise GuardError('invalid_title')
        name = name.strip()
        main_title = main_title.strip()
        with self.tx() as c:
            row = c.execute(
                'SELECT data FROM projects WHERE id=?',
                (project_id,),
            ).fetchone()
            if not row:
                raise GuardError('project_not_found')
            project = json.loads(row['data'])
            main = self.project_main(project_id, conn=c)
            current = self._work(c, main['id'])
            old_name = project['name']
            old_title = current['title']
            if old_name == name and old_title == main_title:
                return project.copy(), self._public_work(current)
            project['name'] = name
            project['updated_at'] = self.clock()
            c.execute(
                'UPDATE projects SET data=? WHERE id=?',
                (
                    json.dumps(project, ensure_ascii=False),
                    project_id,
                ),
            )
            if old_title != main_title:
                current['title'] = main_title
            self._save(c, current)
            self._event(
                c,
                current['id'],
                'project_main_renamed',
                {
                    'project_id': project_id,
                    'old_project_name': old_name,
                    'new_project_name': name,
                    'old_main_title': old_title,
                    'new_main_title': main_title,
                },
            )
        return project.copy(), self.get_work(main['id'])

    def _work(self, c, work_id):
        row = c.execute('SELECT data FROM works WHERE id=?', (work_id,)).fetchone()
        if not row:
            raise GuardError('work_not_found')
        return json.loads(row['data'])

    def _save(self, c, w, bump=True):
        if bump:
            w['revision'] += 1
        w['updated_at'] = self.clock()
        c.execute('UPDATE works SET data=? WHERE id=?', (json.dumps(w, ensure_ascii=False), w['id']))

    def _event(self, c, work_id, kind, data=None):
        c.execute('INSERT INTO events(at,work_id,kind,data) VALUES(?,?,?,?)',
                  (self.clock(), work_id, kind, json.dumps(clean(data or {}), ensure_ascii=False)))

    def _auth(self, c, work_id, generation, lease, active=True):
        w = self._work(c, work_id)
        if type(generation) is not int or w['generation'] != generation:
            raise GuardError('stale_generation')
        if not isinstance(lease, str) or not hmac.compare_digest(w['lease_digest'], secret_digest(lease)):
            raise GuardError('invalid_lease')
        if active and w['session_state'] != 'active':
            raise GuardError('new_session_not_attached')
        return w

    @staticmethod
    def _public_work(w):
        return {k: v for k, v in w.items() if k not in {'lease_digest', 'attach_digest'}}

    def _validate_work_fields(self, root, lane, title, primary, chat_url):
        root = checked_root(root, self.allowed)
        if lane not in 'ABCDEF' or len(lane) != 1 or primary not in TOOLS:
            raise GuardError('invalid_lane_or_tool')
        if not isinstance(title, str) or not title.strip() or len(title) > 160:
            raise GuardError('invalid_title')
        if chat_url and not chat_url.startswith('https://chatgpt.com/c/'):
            raise GuardError('invalid_chat_url')
        return root

    def _assert_slot_free(self, c, root, lane):
        if c.execute('SELECT 1 FROM works WHERE lane=?', (lane,)).fetchone():
            raise GuardError('lane_busy')
        for row in c.execute('SELECT data FROM works'):
            other = Path(json.loads(row['data'])['root'])
            if root.is_relative_to(other) or other.is_relative_to(root):
                raise GuardError('workspace_already_registered')

    def _new_work(self, project_id, role, parent_work_id, root, lane, title, primary, *,
                  managed=False, goal='', constraints=None, chat_url='', required=None):
        lease = secrets.token_urlsafe(32)
        work = dict(id=uuid.uuid4().hex, project_id=project_id, role=role,
                    parent_work_id=parent_work_id, lane=lane, title=title.strip(),
                    root=str(root), primary=primary, goal=str(goal)[:8000],
                    constraints=constraints or [], required=required or ['shell'],
                    managed=bool(managed), chat_url=chat_url, generation=1, revision=0,
                    lease_digest=secret_digest(lease), session_state='active', web_state='unknown',
                    checkpoint={'completed': [], 'remaining': [],
                                'next_action': '기존 실행과 파일 상태부터 확인합니다.'},
                    created_at=self.clock(), updated_at=self.clock())
        return work, lease

    def create_project_with_main(self, name, project_root, lane, title, primary, *,
                                 managed=False, goal='', constraints=None, chat_url='', required=None):
        root = self._validate_work_fields(project_root, lane, title, primary, chat_url)
        if not isinstance(name, str) or not name.strip() or len(name) > 160:
            raise GuardError('invalid_project_name')
        project = dict(id=uuid.uuid4().hex, name=name.strip(), project_root=str(root),
                       created_at=self.clock(), updated_at=self.clock())
        work, lease = self._new_work(project['id'], 'MAIN', None, root, lane, title, primary,
                                     managed=managed, goal=goal, constraints=constraints,
                                     chat_url=chat_url, required=required)
        with self.tx() as c:
            self._assert_slot_free(c, root, lane)
            c.execute('INSERT INTO projects VALUES(?,?)',
                      (project['id'], json.dumps(project, ensure_ascii=False)))
            c.execute('INSERT INTO works VALUES(?,?,?)',
                      (work['id'], lane, json.dumps(work, ensure_ascii=False)))
            self._event(c, work['id'], 'work_created',
                        {'lane': lane, 'role': 'MAIN', 'project_id': project['id'], 'managed': bool(managed)})
        return project.copy(), self._public_work(work), lease

    def create_chat_work(self, project_id, workspace_root, lane, role, title, primary, *,
                         managed=False, goal='', constraints=None, chat_url='', required=None):
        if role not in {'WORKER', 'REVIEWER', 'E2E'}:
            raise GuardError('invalid_role')
        root = self._validate_work_fields(workspace_root, lane, title, primary, chat_url)
        with self.tx() as c:
            project_row = c.execute('SELECT data FROM projects WHERE id=?', (project_id,)).fetchone()
            if not project_row:
                raise GuardError('project_not_found')
            main_rows = [json.loads(row['data']) for row in c.execute('SELECT data FROM works')]
            mains = [w for w in main_rows if w.get('project_id') == project_id and w.get('role') == 'MAIN']
            if len(mains) != 1:
                raise GuardError('project_main_missing')
            self._assert_slot_free(c, root, lane)
            work, lease = self._new_work(project_id, role, mains[0]['id'], root, lane, title, primary,
                                         managed=managed, goal=goal, constraints=constraints,
                                         chat_url=chat_url, required=required)
            c.execute('INSERT INTO works VALUES(?,?,?)',
                      (work['id'], lane, json.dumps(work, ensure_ascii=False)))
            self._event(c, work['id'], 'work_created',
                        {'lane': lane, 'role': role, 'project_id': project_id, 'managed': bool(managed)})
        return self._public_work(work), lease

    def create_work(self, root, lane, title, primary, *, managed=False, goal='', constraints=None,
                    chat_url='', required=None):
        _, work, lease = self.create_project_with_main(
            title, root, lane, title, primary, managed=managed, goal=goal,
            constraints=constraints, chat_url=chat_url, required=required)
        return work, lease

    def get_work(self, work_id):
        with closing(self.connect()) as c:
            return self._public_work(self._work(c, work_id))

    def checkpoint(self, work_id, generation, lease, checkpoint):
        if not isinstance(checkpoint, dict):
            raise GuardError('invalid_checkpoint')
        safe = clean(checkpoint)
        if len(json.dumps(safe)) > 64000:
            raise GuardError('checkpoint_too_large')
        with self.tx() as c:
            w = self._auth(c, work_id, generation, lease)
            w['checkpoint'] = safe
            self._save(c, w)
            self._event(c, work_id, 'checkpoint_saved')
        return self.get_work(work_id)

    def observe(self, work_id, generation, lease, tool, status, capabilities, reason, *, root, gate='none'):
        if tool not in TOOLS or status not in {'ok', 'error', 'blocked', 'unknown'}:
            raise GuardError('invalid_observation')
        if gate not in {'none', 'permission', 'login', 'quota'}:
            raise GuardError('invalid_gate')
        if status == 'ok' and gate != 'none':
            raise GuardError('contradictory_observation')
        if not isinstance(capabilities, list) or any(x not in {'read', 'write', 'shell', 'process', 'checkpoint', 'emulator'} for x in capabilities):
            raise GuardError('invalid_capabilities')
        with self.tx() as c:
            w = self._auth(c, work_id, generation, lease)
            if str(Path(root).resolve()) != w['root']:
                raise GuardError('observation_root_mismatch')
            o = dict(tool=tool, status=status, capabilities=sorted(set(capabilities)), reason=clean(reason),
                     root=w['root'], observed_at=self.clock(), source='agent_reported', gate=gate)
            c.execute('INSERT OR REPLACE INTO observations VALUES(?,?,?,?)',
                      (work_id, generation, tool, json.dumps(o, ensure_ascii=False)))
            self._event(c, work_id, 'session_observation', {'tool': tool, 'status': status, 'gate': gate})
        return o

    def web_observe(self, work_id, generation, lease, state):
        if state not in {'unknown', 'responding', 'generating', 'stalled', 'disconnected', 'login_required'}:
            raise GuardError('invalid_web_state')
        with self.tx() as c:
            w = self._auth(c, work_id, generation, lease)
            if w['web_state'] != state:
                w['web_state'] = state
                w['web_observed_at'] = self.clock()
                self._save(c, w)
            self._event(c, work_id, 'web_observation', {'state': state, 'source': 'agent_reported'})

    def session_tools(self, work_id, *, conn=None, work=None):
        c = conn or self.connect()
        try:
            w = work or self._work(c, work_id)
            rows = c.execute('SELECT data FROM observations WHERE work_id=? AND generation=?',
                             (work_id, w['generation'])).fetchall()
            tools = {name: {'tool': name, 'status': 'unknown', 'capabilities': [], 'source': 'unobserved',
                            'reason': '이 채팅에서의 호출 증거가 없습니다.', 'observed_at': None, 'gate': 'none'} for name in TOOLS}
            for row in rows:
                o = json.loads(row['data'])
                age = max(0, self.clock() - o['observed_at'])
                o['age_seconds'] = age
                if age > OBS_TTL:
                    o['last_status'], o['status'] = o['status'], 'stale'
                tools[o['tool']] = o
            return tools
        finally:
            if conn is None:
                c.close()

    def record_local(self, observations):
        value = {'checked_at': self.clock(), 'tools': observations}
        with self.tx() as c:
            c.execute('INSERT OR REPLACE INTO meta VALUES(?,?)', ('local', json.dumps(value, ensure_ascii=False)))

    def runs(self, work_id, conn=None):
        c = conn or self.connect()
        try:
            return [json.loads(x['data']) for x in c.execute('SELECT data FROM runs WHERE work_id=? ORDER BY rowid DESC', (work_id,))]
        finally:
            if conn is None:
                c.close()

    def claim_run(self, work_id, generation, lease, key, argv, tool):
        if not isinstance(key, str) or not key or len(key) > 160:
            raise GuardError('invalid_operation_key')
        if not isinstance(argv, list) or not argv or not all(isinstance(a, str) and '\x00' not in a for a in argv):
            raise GuardError('invalid_argv')
        with self.tx() as c:
            w = self._auth(c, work_id, generation, lease)
            if not w['managed']:
                raise GuardError('unmanaged_writer')
            gate = self.session_tools(work_id, conn=c, work=w)[w['primary']]['gate']
            if gate != 'none':
                raise GuardError(gate + '_requires_user_action')
            if w['primary'] != tool:
                raise GuardError('not_current_primary')
            signature = digest({'argv': argv, 'cwd': w['root']})
            found = c.execute('SELECT data FROM runs WHERE work_id=? AND operation_key=?', (work_id, key)).fetchone()
            if found:
                run = json.loads(found['data'])
                if run['signature'] != signature:
                    raise GuardError('operation_key_conflict')
                return run, False
            if any(r['status'] in ACTIVE for r in self.runs(work_id, conn=c)):
                raise GuardError('active_or_unknown_run')
            run = dict(id=uuid.uuid4().hex, work_id=work_id, generation=generation, operation_key=key,
                       signature=signature, argv=argv, cwd=w['root'], tool=tool, status='accepted',
                       created_at=self.clock(), updated_at=self.clock(), pid=None, exit_code=None)
            c.execute('INSERT INTO runs VALUES(?,?,?,?)', (run['id'], work_id, key, json.dumps(run, ensure_ascii=False)))
            self._save(c, w)
            self._event(c, work_id, 'run_accepted', {'run_id': run['id'], 'operation_key': key, 'tool': tool})
        return run, True

    def _run(self, c, run_id):
        found = c.execute('SELECT data FROM runs WHERE id=?', (run_id,)).fetchone()
        if not found:
            raise GuardError('run_not_found')
        return json.loads(found['data'])

    def get_run(self, run_id):
        with closing(self.connect()) as c:
            return self._run(c, run_id)

    def update_run(self, run_id, generation, lease, status, **fields):
        allowed_fields = {'pid', 'worker_pid', 'exit_code', 'finished_at', 'error', 'result_path', 'result_sha256'}
        if status not in {'accepted', 'running', 'completed', 'failed', 'unknown'} or set(fields) - allowed_fields:
            raise GuardError('invalid_run_update')
        with self.tx() as c:
            r = self._run(c, run_id)
            w = self._auth(c, r['work_id'], generation, lease)
            if r['generation'] != generation:
                raise GuardError('stale_generation')
            if r['status'] in {'completed', 'failed'}:
                if r['status'] == status:
                    return r
                raise GuardError('terminal_run_immutable')
            transitions = {'accepted': {'accepted', 'running', 'failed', 'unknown'},
                           'running': {'running', 'completed', 'failed', 'unknown'},
                           'unknown': {'unknown', 'completed', 'failed'}}
            if status not in transitions[r['status']]:
                raise GuardError('invalid_run_transition')
            if status == 'completed' and (type(fields.get('exit_code')) is not int or fields['exit_code'] != 0):
                raise GuardError('success_requires_zero_exit')
            r.update(fields)
            r.update(status=status, updated_at=self.clock())
            c.execute('UPDATE runs SET data=? WHERE id=?', (json.dumps(r, ensure_ascii=False), run_id))
            self._save(c, w)
            self._event(c, w['id'], 'run_' + status, {'run_id': run_id, 'exit_code': r.get('exit_code')})
        return r

    def run_evidence(self, r):
        public = {k: v for k, v in r.items() if k != 'argv'}
        public['registered_status'] = r['status']
        folder = self.runtime / 'runs' / r['id']
        if r['status'] == 'completed':
            receipt = folder / 'result.json'
            try:
                raw = receipt.read_bytes()
                result = json.loads(raw)
                valid = (isinstance(result, dict) and hashlib.sha256(raw).hexdigest() == r.get('result_sha256')
                         and result.get('run_id') == r['id']
                         and result.get('generation') == r['generation']
                         and result.get('signature') == r['signature']
                         and type(result.get('exit_code')) is int and result['exit_code'] == 0)
            except (OSError, ValueError):
                valid = False
            public['receipt_verified'] = valid
            if not valid:
                public['status'] = 'unknown'
                public['evidence_reason'] = '완료 기록의 결과 영수증을 검증할 수 없습니다.'
        elif r['status'] == 'running':
            try:
                heartbeat = json.loads((folder / 'heartbeat.json').read_text('utf8'))
                if not isinstance(heartbeat, dict):
                    raise ValueError('invalid heartbeat')
                public['observed_at'] = heartbeat['checked_at']
                valid = (heartbeat['run_id'] == r['id'] and heartbeat['pid'] == r.get('pid')
                         and 0 <= self.clock() - heartbeat['checked_at'] <= 15)
            except (OSError, ValueError, KeyError, TypeError):
                valid = False
            if not valid:
                public['status'] = 'unknown'
                public['evidence_reason'] = '직접 실행 프로세스의 최근 관측이 없습니다. 재실행하지 마십시오.'
        elif r['status'] == 'accepted' and self.clock() - r['created_at'] > 15:
            public['status'] = 'unknown'
            public['evidence_reason'] = '접수 이후 실행 시작을 확인하지 못했습니다.'
        return public

    def events(self, work_id=None, limit=100):
        with closing(self.connect()) as c:
            if work_id:
                rows = c.execute('SELECT * FROM events WHERE work_id=? ORDER BY seq DESC LIMIT ?', (work_id, limit))
            else:
                rows = c.execute('SELECT * FROM events ORDER BY seq DESC LIMIT ?', (limit,))
            return [{**dict(r), 'data': json.loads(r['data'])} for r in rows]

    def public_state(self):
        with closing(self.connect()) as c:
            projects = [json.loads(r['data']) for r in c.execute('SELECT data FROM projects ORDER BY rowid')]
            works = [json.loads(r['data']) for r in c.execute('SELECT data FROM works ORDER BY lane')]
            local_row = c.execute('SELECT data FROM meta WHERE key=?', ('local',)).fetchone()
            local = json.loads(local_row['data']) if local_row else {'checked_at': None, 'tools': {}}
            output = []
            for w in works:
                item = self._public_work(w)
                item['tools'] = self.session_tools(w['id'], conn=c, work=w)
                item['runs'] = [self.run_evidence(r) for r in self.runs(w['id'], conn=c)[:20]]
                item['proposals'] = [json.loads(p['data']) for p in c.execute('SELECT data FROM proposals WHERE work_id=? ORDER BY rowid DESC LIMIT 5', (w['id'],))]
                # Packages are retrieved separately; do not flood every poll.
                for p in item['proposals']:
                    p.pop('snapshot', None)
                    p.pop('packet', None)
                output.append(item)
            project_output = []
            for project in projects:
                members = [
                    work for work in output
                    if work.get('project_id') == project['id']
                ]
                mains = [
                    work for work in members
                    if work.get('role') == 'MAIN'
                ]
                public_project = dict(project)
                if len(mains) == 1:
                    main = mains[0]
                    public_project['main_chat'] = {
                        'work_id': main['id'],
                        'generation': main['generation'],
                        'lane': main['lane'],
                        'title': main['title'],
                        'session_state': main['session_state'],
                        'web_state': main['web_state'],
                        'chat_url': main.get('chat_url', ''),
                        'has_bound_chat': bool(main.get('chat_url')),
                    }
                else:
                    public_project['main_chat'] = {
                        'status': 'ERROR',
                        'reason': 'project_main_missing',
                    }
                public_project['subsession_count'] = sum(
                    1 for work in members
                    if work.get('role') != 'MAIN'
                )
                project_output.append(public_project)
            public = {'version': __version__, 'server_time': self.clock(), 'projects': project_output,
                      'works': output, 'local': local, 'lanes': list('ABCDEF'),
                      'events': self.events(limit=30), 'approval_mode': 'manual',
                      'browser_delivery': 'manual', 'allowed_roots': [str(p.resolve()) for p in self.allowed]}
            public['queue'] = queue_projection(public)
            public['planner'] = planner_public_policy()
            boundary = public_sandbox_boundary(self.home)
            public['safety'] = public_lockdown_policy()
            public['safety']['os_boundary_verified'] = boundary[
                'os_boundary_verified'
            ]
            if boundary['os_boundary_verified']:
                public['safety']['boundary'] = 'WINDOWS_SANDBOX_VERIFIED'
                public['planner']['host_boundary'] = 'windows_sandbox_verified'
            public['sandbox'] = {
                **sandbox_public_policy(),
                **public_sandbox_capability(self.home),
                **boundary,
            }
            try:
                public['sandbox_registry'] = public_sandbox_registry(
                    home=self.home,
                    limit=50,
                )
            except GuardError as exc:
                public['sandbox_registry'] = {
                    'status': 'blocked',
                    'jobs': [],
                    'total_seen': 0,
                    'truncated': False,
                    'read_only': True,
                    'reason': exc.code,
                }
            return public
