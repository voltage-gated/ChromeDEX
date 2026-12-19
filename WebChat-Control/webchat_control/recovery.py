"""Preparation is automatic-safe; approval is a separate, user-only operation."""
from __future__ import annotations
import json
from contextlib import closing
import secrets
import uuid
from pathlib import Path
import re
from .safety import GuardError, atomic_json, checked_root, clean, secret_digest, snapshot
from .state import ACTIVE, TOOLS, Store

PROPOSAL_TTL = 600
PROVIDER_DELIVERY_STATES = {
    'provider_pending', 'login_required', 'ui_changed',
    'ambiguous_submission', 'accepted', 'provider_attached',
}
BROWSER_CONTEXT_KEYS = {
    'old_conversation_id', 'old_dispatch_id',
    'browser_state', 'last_observed_at',
}

class Recovery:
    def __init__(self, store: Store):
        self.s = store

    def _blockers(self, c, w, kind, target):
        blockers = []
        if not w['managed']:
            blockers.append('unmanaged_writer')
        if w['session_state'] != 'active':
            blockers.append('new_session_not_attached')
        runs = self.s.runs(w['id'], conn=c)
        if any(r['status'] in ACTIVE for r in runs):
            blockers.append('active_or_unknown_run')
        if any(r['status'] == 'completed' and not self.s.run_evidence(r).get('receipt_verified') for r in runs):
            blockers.append('run_result_unverified')
        tools = self.s.session_tools(w['id'], conn=c, work=w)
        current = tools[w['primary']]
        if current['gate'] != 'none':
            blockers.append(current['gate'] + '_requires_user_action')
        if w['web_state'] == 'login_required':
            blockers.append('login_requires_user_action')
        if kind == 'failover':
            candidate = tools[target]
            if candidate['status'] != 'ok' or candidate.get('root') != w['root']:
                blockers.append('candidate_not_verified')
            elif not set(w['required']).issubset(candidate['capabilities']):
                blockers.append('candidate_capability_mismatch')
        return list(dict.fromkeys(blockers))

    def _chat_summary(self, c, work):
        raw_runs = self.s.runs(work['id'], conn=c)
        run_summary = []
        no_replay = []
        for run in raw_runs[:20]:
            evidence = self.s.run_evidence(run)
            item = {
                'run_id': run['id'],
                'operation_key': run['operation_key'],
                'status': evidence.get('status', run['status']),
                'exit_code': run.get('exit_code'),
                'receipt_verified': evidence.get('receipt_verified'),
                'result_sha256': evidence.get('result_sha256'),
                'evidence_reason': evidence.get('evidence_reason'),
            }
            run_summary.append({
                key: value for key, value in clean(item).items()
                if value is not None
            })
            if item['status'] in {'accepted', 'running', 'unknown'} or (
                run['status'] == 'completed'
                and evidence.get('receipt_verified') is not True
            ):
                no_replay.append({
                    'kind': 'run',
                    'id': run['id'],
                    'status': item['status'],
                    'reason': (
                        item.get('evidence_reason')
                        or 'existing_run_must_be_reconciled_not_replayed'
                    ),
                })
        try:
            folder = snapshot(work['root'])
            folder_snapshot = {
                'complete': True,
                'digest': folder['digest'],
                'file_count': len(folder['files']),
                'bytes': folder['bytes'],
                'files': folder['files'][:64],
                'files_truncated': len(folder['files']) > 64,
            }
        except (OSError, GuardError) as exc:
            folder_snapshot = {
                'complete': False,
                'digest': '',
                'file_count': None,
                'bytes': None,
                'files': [],
                'files_truncated': False,
                'reason': (
                    exc.code if isinstance(exc, GuardError)
                    else 'snapshot_unreadable'
                ),
            }
        return {
            'work_id': work['id'],
            'lane': work['lane'],
            'role': work['role'],
            'title': work['title'],
            'root': work['root'],
            'goal': work.get('goal', ''),
            'primary': work['primary'],
            'generation': work['generation'],
            'session_state': work['session_state'],
            'web_state': work['web_state'],
            'chat_url': work.get('chat_url', ''),
            'checkpoint': clean(work.get('checkpoint') or {}),
            'run_statuses': [run['status'] for run in raw_runs],
            'runs': run_summary,
            'folder_snapshot': folder_snapshot,
            'no_replay': no_replay,
        }

    def _project_external_context(self, work_ids):
        work_ids = set(work_ids)
        sandbox_jobs = []
        try:
            from .sandbox_registry import public_sandbox_registry
            registry = public_sandbox_registry(home=self.s.home, limit=200)
            for job in registry.get('jobs', []):
                if job.get('work_id') not in work_ids:
                    continue
                sandbox_jobs.append({
                    key: job.get(key)
                    for key in (
                        'job_id', 'phase', 'integrity', 'reason',
                        'operation', 'work_id', 'generation',
                        'launch_intent_present', 'launch_result_present',
                        'collection_receipt_present',
                        'launch_evidence_present', 'no_replay',
                        'result_present', 'result_verified', 'result_state',
                    )
                    if job.get(key) is not None
                })
        except (OSError, GuardError):
            sandbox_jobs = []

        generic_requests = []
        try:
            from .sandbox_generic_work import status as generic_work_status
            registry = generic_work_status()
            for request in registry.get('requests', []):
                if request.get('work_id') in work_ids:
                    generic_requests.append(clean(request))
        except (OSError, GuardError):
            generic_requests = []

        no_replay = [
            {
                'kind': 'sandbox_job',
                'id': job['job_id'],
                'phase': job.get('phase'),
                'reason': (
                    job.get('reason')
                    or 'launch_evidence_present_do_not_replay'
                ),
            }
            for job in sandbox_jobs
            if job.get('no_replay') is True
        ]
        return {
            'sandbox_jobs': sandbox_jobs,
            'generic_requests': generic_requests,
            'no_replay': no_replay,
        }

    def _project_context(self, c, work):
        row = c.execute('SELECT data FROM projects WHERE id=?', (work['project_id'],)).fetchone()
        if not row:
            raise GuardError('project_not_found')
        project = json.loads(row['data'])
        members = [json.loads(r['data']) for r in c.execute('SELECT data FROM works ORDER BY lane')
                   if json.loads(r['data']).get('project_id') == work['project_id']]
        if work['role'] == 'MAIN':
            summaries = [
                self._chat_summary(c, member)
                for member in members
            ]
            mains = [
                item for item in summaries
                if item.get('role') == 'MAIN'
            ]
            if len(mains) != 1:
                raise GuardError('project_main_missing')
            external = self._project_external_context(
                member['id'] for member in members
            )
            no_replay = list(external['no_replay'])
            for item in summaries:
                no_replay.extend(item.get('no_replay') or [])
            return {
                'project': project,
                'main_chat': mains[0],
                'project_chats': summaries,
                'subsessions': [
                    item for item in summaries
                    if item.get('role') != 'MAIN'
                ],
                'sandbox_jobs': external['sandbox_jobs'],
                'generic_requests': external['generic_requests'],
                'no_replay_items': no_replay,
            }
        mains = [member for member in members if member.get('role') == 'MAIN']
        if len(mains) != 1:
            raise GuardError('project_main_missing')
        return {'project': project, 'main_chat': self._chat_summary(c, mains[0])}

    def _browser_context(self, value):
        if value is None:
            return None
        if not isinstance(value, dict) or set(value) - BROWSER_CONTEXT_KEYS:
            raise GuardError('invalid_browser_context')
        out = clean(value)
        for key in ('old_conversation_id', 'old_dispatch_id', 'browser_state'):
            item = out.get(key)
            if item is not None and (not isinstance(item, str) or not item or len(item) > 160):
                raise GuardError('invalid_browser_context')
        observed = out.get('last_observed_at')
        if observed is not None and (type(observed) not in {int, float} or observed < 0):
            raise GuardError('invalid_browser_context')
        return out

    def prepare(self, work_id: str, kind='handoff', target='', browser_context=None) -> dict:
        if kind not in {'handoff', 'failover'} or (kind == 'failover' and target not in TOOLS):
            raise GuardError('invalid_proposal')
        if kind == 'handoff':
            target = ''
        elif browser_context is not None:
            raise GuardError('invalid_browser_context')
        browser_context = self._browser_context(browser_context)
        with self.s.tx() as c:
            w = self.s._work(c, work_id)
            if kind == 'failover' and target == w['primary']:
                raise GuardError('already_primary')
            checked_root(w['root'], self.s.allowed)
            blockers = self._blockers(c, w, kind, target)
            try:
                snap = snapshot(w['root'])
            except (OSError, GuardError) as exc:
                snap = {'complete': False, 'digest': '', 'files': []}
                blockers.append(exc.code if isinstance(exc, GuardError) else 'snapshot_unreadable')
            rows = c.execute('SELECT data FROM proposals WHERE work_id=? ORDER BY rowid DESC LIMIT 10', (work_id,))
            for row in rows:
                old = json.loads(row['data'])
                old_browser = old.get('packet', {}).get('browser_context') or None
                if (old['kind'], old['target'], old['base_revision'], old['snapshot'].get('digest'),
                    old['blocked_reasons'], old_browser) == \
                   (kind, target, w['revision'], snap.get('digest'), blockers, browser_context) \
                   and old['status'] == 'prepared' and old['expires_at'] > self.s.clock():
                    return old
            raw_runs = self.s.runs(work_id, conn=c)
            runs = [{k: v for k, v in r.items() if k != 'argv'} for r in raw_runs]
            local_run_summary = [
                {'id': r['id'], 'operation_key': r['operation_key'],
                 'status': r['status'], 'exit_code': r.get('exit_code')}
                for r in raw_runs
            ]
            artifact_summary = []
            for r in raw_runs:
                evidence = self.s.run_evidence(r)
                item = {
                    'run_id': r['id'],
                    'status': evidence.get('status', r['status']),
                    'receipt_verified': evidence.get('receipt_verified'),
                    'result_path': evidence.get('result_path'),
                    'result_sha256': evidence.get('result_sha256'),
                    'evidence_reason': evidence.get('evidence_reason'),
                }
                artifact_summary.append({k: v for k, v in clean(item).items() if v is not None})
            context = self._project_context(c, w)
            checkpoint = w['checkpoint'] if isinstance(w.get('checkpoint'), dict) else {}
            packet = clean({'work_id': work_id, 'lane': w['lane'], 'title': w['title'], 'root': w['root'],
                            'project_id': w['project_id'], 'role': w['role'], 'parent_work_id': w['parent_work_id'],
                            'goal': w['goal'], 'constraints': w['constraints'], 'generation': w['generation'],
                            'primary': w['primary'], 'checkpoint': checkpoint, 'runs': runs,
                            'browser_context': browser_context or {},
                            'local_run_summary': local_run_summary,
                            'artifact_summary': artifact_summary,
                            'completed': list(checkpoint.get('completed') or []),
                            'remaining': list(checkpoint.get('remaining') or []),
                            'uncertain': list(checkpoint.get('uncertain') or []),
                            'tool_evidence': self.s.session_tools(work_id, conn=c, work=w),
                            'file_snapshot': snap, 'next_safe_action': checkpoint.get('next_action', '상태를 먼저 조회합니다.'),
                            'safety': '준비는 실행/승인이 아닙니다. 기존 실행을 재조회하고 이전 세대의 쓰기는 중단합니다.',
                            **context})
            p = dict(id=uuid.uuid4().hex, work_id=work_id, kind=kind, target=target,
                     generation=w['generation'], base_revision=w['revision'], created_at=self.s.clock(),
                     expires_at=self.s.clock() + PROPOSAL_TTL, status='prepared', snapshot=snap,
                     blocked_reasons=blockers, packet=packet)
            c.execute('INSERT INTO proposals VALUES(?,?,?)', (p['id'], work_id, json.dumps(p, ensure_ascii=False)))
            self.s._event(c, work_id, 'recovery_prepared', {'proposal_id': p['id'], 'kind': kind, 'blocked_reasons': blockers})
        # A non-authoritative export, never an executable job or credential grant.
        atomic_json(self.s.runtime / 'handoffs' / (p['id'] + '.prepared.json'), p)
        return p

    def get(self, proposal_id):
        with closing(self.s.connect()) as c:
            row = c.execute('SELECT data FROM proposals WHERE id=?', (proposal_id,)).fetchone()
            if not row:
                raise GuardError('proposal_not_found')
            return json.loads(row['data'])

    def latest_approved_handoff(self, work_id, generation):
        with closing(self.s.connect()) as c:
            rows = c.execute(
                'SELECT data FROM proposals WHERE work_id=? '
                'ORDER BY rowid DESC LIMIT 20',
                (work_id,),
            ).fetchall()
            for row in rows:
                proposal = json.loads(row['data'])
                if (
                    proposal.get('kind') == 'handoff'
                    and proposal.get('status') == 'approved'
                    and (proposal.get('outcome') or {}).get('generation')
                    == generation
                ):
                    return proposal
        return None

    def main_bootstrap_prompt(self, project_id):
        with closing(self.s.connect()) as c:
            main = self.s.project_main(project_id, conn=c)
            raw = self.s._work(c, main['id'])
            context = self._project_context(c, raw)
            packet = clean({
                'kind': 'main_bootstrap',
                'project_id': project_id,
                'work_id': raw['id'],
                'generation': raw['generation'],
                'lane': raw['lane'],
                'title': raw['title'],
                'root': raw['root'],
                'goal': raw.get('goal', ''),
                'constraints': raw.get('constraints') or [],
                'checkpoint': raw.get('checkpoint') or {},
                'primary': raw['primary'],
                'next_safe_action': (
                    (raw.get('checkpoint') or {}).get(
                        'next_action',
                        '기존 파일과 실행 상태부터 확인합니다.',
                    )
                ),
                'safety': (
                    '이 Chat은 Project의 MAIN입니다. 완료된 작업을 '
                    '반복하지 말고 실행 중/상태불명 항목은 먼저 '
                    '재조회합니다. production 적용은 별도 승인 전 '
                    '수행하지 않습니다.'
                ),
                **context,
            })
        packet = self._browser_packet(packet)
        text = '# ChromeDEX MAIN Chat 배정\n\n'
        text += (
            '이 대화는 아래 Project의 현재 MAIN Chat입니다. 사용자 명령은 '
            '이 MAIN에서 받고, WORKER/REVIEWER/E2E는 필요할 때만 분업합니다. '
            '완료된 서브세션을 자동 재생성하지 마십시오.\n\n'
        )
        text += (
            '폴더 snapshot, 기존 실행, Sandbox job과 no_replay_items를 '
            '먼저 확인하고 중복 실행하지 마십시오.\n\n'
        )
        text += 'PROJECT_CONTEXT_JSON:\n'
        text += json.dumps(packet, ensure_ascii=False, indent=2)
        text += '\n'
        return text

    @staticmethod
    def _browser_packet(packet):
        """Return persisted handoff data without private local attach material."""
        forbidden_keys = {
            'lease_digest', 'attach_digest', 'lease_path', 'target_id',
            'provider_instance_id', 'debug_port', 'profile_dir',
            'websocket_url', 'webSocketDebuggerUrl',
        }

        def scrub(value):
            if isinstance(value, dict):
                out = {}
                for key, item in value.items():
                    if key in forbidden_keys:
                        continue
                    if (
                        key == 'result_path'
                        and isinstance(item, str)
                        and '.runtime' in item.replace('\\\\', '/')
                    ):
                        continue
                    out[key] = scrub(item)
                return out
            if isinstance(value, list):
                return [scrub(item) for item in value]
            return value

        def bound(value, key=''):
            if isinstance(value, dict):
                return {
                    child_key: bound(child, child_key)
                    for child_key, child in value.items()
                }
            if isinstance(value, list):
                limit = {
                    'files': 16,
                    'runs': 10,
                    'sandbox_jobs': 20,
                    'generic_requests': 20,
                    'no_replay': 30,
                    'no_replay_items': 50,
                    'project_chats': 12,
                    'subsessions': 12,
                }.get(key, 100)
                return [
                    bound(item)
                    for item in value[:limit]
                ]
            return value

        return bound(scrub(packet))

    def browser_prompt(self, proposal_id):
        p = self.get(proposal_id)
        if p.get('status') != 'approved':
            raise GuardError('proposal_not_approved')
        if p.get('kind') != 'handoff':
            raise GuardError('invalid_proposal')
        outcome = p.get('outcome') or {}
        packet = self._browser_packet(p['packet'])
        text = '# WebChat Control 인계\n\n'
        text += (
            '사용자가 승인한 새 세션 인계입니다. 완료된 작업과 검증을 '
            '반복하지 마십시오. 실행 중이거나 상태가 불명인 작업은 '
            '먼저 기존 실행/결과를 재조회하십시오.\n\n'
        )
        text += (
            '이 인계는 같은 MAIN Work의 새 generation입니다. Project와 '
            'MAIN Work ID를 유지하고, 완료된 WORKER/REVIEWER/E2E 세션을 '
            '자동 재생성하지 마십시오. 폴더 snapshot과 no_replay_items를 '
            '먼저 확인하십시오.\n\n'
        )
        text += 'proposal_id: ' + p['id'] + '\n'
        text += '새 generation: ' + str(outcome.get('generation')) + '\n\n'
        text += '```json\n' + json.dumps(packet, ensure_ascii=False, indent=2) + '\n```\n'
        return text

    def set_provider_delivery(self, proposal_id, state, **fields):
        if state not in PROVIDER_DELIVERY_STATES:
            raise GuardError('invalid_provider_delivery_state')
        allowed = {'dispatch_id', 'conversation_id', 'reason'}
        if set(fields) - allowed:
            raise GuardError('invalid_provider_delivery_update')
        safe = clean(fields)
        for key in ('dispatch_id', 'conversation_id', 'reason'):
            value = safe.get(key)
            if value is not None and (
                not isinstance(value, str) or len(value) > 512
            ):
                raise GuardError('invalid_provider_delivery_update')
        transitions = {
            None: {
                'provider_pending', 'login_required', 'ui_changed',
                'ambiguous_submission', 'accepted',
            },
            'provider_pending': {
                'provider_pending', 'login_required', 'ui_changed',
                'ambiguous_submission', 'accepted',
            },
            'login_required': {
                'login_required', 'provider_pending', 'ui_changed',
                'ambiguous_submission', 'accepted',
            },
            'ui_changed': {'ui_changed'},
            'ambiguous_submission': {'ambiguous_submission'},
            'accepted': {'accepted', 'provider_attached'},
            'provider_attached': {'provider_attached'},
        }
        with self.s.tx() as c:
            row = c.execute(
                'SELECT data FROM proposals WHERE id=?', (proposal_id,)
            ).fetchone()
            if not row:
                raise GuardError('proposal_not_found')
            p = json.loads(row['data'])
            if p.get('status') != 'approved':
                raise GuardError('proposal_not_approved')
            if p.get('kind') != 'handoff':
                raise GuardError('invalid_proposal')
            outcome = p.get('outcome')
            if not isinstance(outcome, dict):
                raise GuardError('invalid_proposal')
            current = outcome.get('provider_delivery')
            current_state = current.get('state') if isinstance(current, dict) else None
            if state not in transitions.get(current_state, set()):
                raise GuardError('invalid_provider_delivery_transition')
            delivery = dict(current or {})
            delivery.update(safe)
            delivery['state'] = state
            delivery['updated_at'] = self.s.clock()
            outcome['provider_delivery'] = delivery
            p['outcome'] = outcome
            c.execute(
                'UPDATE proposals SET data=? WHERE id=?',
                (json.dumps(p, ensure_ascii=False), proposal_id),
            )
            self.s._event(
                c, p['work_id'], 'provider_delivery_' + state,
                {
                    'proposal_id': proposal_id,
                    'dispatch_id': delivery.get('dispatch_id'),
                    'conversation_id': delivery.get('conversation_id'),
                },
            )
        atomic_json(
            self.s.runtime / 'handoffs' / (p['id'] + '.approved.json'), p
        )
        return delivery

    def attach_provider_handoff(self, proposal_id, chat_url):
        p = self.get(proposal_id)
        if p.get('status') != 'approved' or p.get('kind') != 'handoff':
            raise GuardError('proposal_not_approved')
        outcome = p.get('outcome') or {}
        delivery = outcome.get('provider_delivery') or {}
        if delivery.get('state') != 'accepted':
            raise GuardError('provider_delivery_not_accepted')
        work_id = outcome.get('work_id')
        generation = outcome.get('generation')
        current = self.s.get_work(work_id)
        if current.get('generation') != generation:
            raise GuardError('stale_generation')
        if current.get('session_state') != 'awaiting_attach':
            raise GuardError('not_awaiting_attach')
        conversation_id = delivery.get('conversation_id')
        if (
            not isinstance(conversation_id, str)
            or not re.fullmatch(r'[A-Za-z0-9_-]{1,128}', conversation_id)
        ):
            raise GuardError('invalid_chat_url')
        expected_url = 'https://chatgpt.com/c/' + conversation_id
        if chat_url != expected_url:
            raise GuardError('invalid_chat_url')
        expected_lease = (
            self.s.runtime / 'leases' /
            f"{work_id}-g{generation}.json"
        ).resolve()
        lease_path = Path(outcome.get('lease_path', '')).resolve()
        if lease_path != expected_lease or not lease_path.is_file():
            raise GuardError('invalid_lease')
        try:
            secret = json.loads(lease_path.read_text('utf8'))
        except (OSError, ValueError):
            raise GuardError('invalid_lease')
        if (
            secret.get('work_id') != work_id
            or secret.get('generation') != generation
            or not isinstance(secret.get('lease'), str)
        ):
            raise GuardError('invalid_lease')
        work = self.attach(
            work_id, generation, secret['lease'], expected_url
        )
        self.set_provider_delivery(
            proposal_id, 'provider_attached',
            dispatch_id=delivery.get('dispatch_id'),
            conversation_id=conversation_id,
            reason=delivery.get('reason', ''),
        )
        return work

    def attach_manual_handoff(self, proposal_id, chat_url):
        p = self.get(proposal_id)
        if p.get('status') != 'approved' or p.get('kind') != 'handoff':
            raise GuardError('proposal_not_approved')
        if (
            not isinstance(chat_url, str)
            or not re.fullmatch(
                r'https://chatgpt\.com/c/[A-Za-z0-9_-]{1,128}',
                chat_url,
            )
        ):
            raise GuardError('invalid_chat_url')
        outcome = p.get('outcome') or {}
        work_id = outcome.get('work_id')
        generation = outcome.get('generation')
        current = self.s.get_work(work_id)
        if current.get('generation') != generation:
            raise GuardError('stale_generation')
        if current.get('session_state') != 'awaiting_attach':
            if current.get('chat_url') == chat_url:
                return current
            raise GuardError('not_awaiting_attach')
        expected_lease = (
            self.s.runtime / 'leases' /
            f"{work_id}-g{generation}.json"
        ).resolve()
        lease_path = Path(outcome.get('lease_path', '')).resolve()
        if lease_path != expected_lease or not lease_path.is_file():
            raise GuardError('invalid_lease')
        try:
            secret = json.loads(lease_path.read_text('utf8'))
        except (OSError, ValueError):
            raise GuardError('invalid_lease')
        if (
            secret.get('work_id') != work_id
            or secret.get('generation') != generation
            or not isinstance(secret.get('lease'), str)
        ):
            raise GuardError('invalid_lease')
        work = self.attach(
            work_id,
            generation,
            secret['lease'],
            chat_url,
        )
        with self.s.tx() as c:
            row = c.execute(
                'SELECT data FROM proposals WHERE id=?',
                (proposal_id,),
            ).fetchone()
            if not row:
                raise GuardError('proposal_not_found')
            current_proposal = json.loads(row['data'])
            current_outcome = current_proposal.get('outcome') or {}
            current_outcome['manual_delivery'] = {
                'state': 'attached',
                'chat_url': chat_url,
                'updated_at': self.s.clock(),
            }
            current_proposal['outcome'] = current_outcome
            c.execute(
                'UPDATE proposals SET data=? WHERE id=?',
                (
                    json.dumps(
                        current_proposal,
                        ensure_ascii=False,
                    ),
                    proposal_id,
                ),
            )
            self.s._event(
                c,
                work_id,
                'main_handoff_attached',
                {
                    'proposal_id': proposal_id,
                    'generation': generation,
                    'delivery': 'manual',
                },
            )
        atomic_json(
            self.s.runtime / 'handoffs' /
            (proposal_id + '.approved.json'),
            current_proposal,
        )
        return work

    def approve(self, proposal_id, *, confirmation, emergency_ack=False):
        if confirmation != 'APPROVE':
            raise GuardError('human_confirmation_required')
        with self.s.tx() as c:
            row = c.execute('SELECT data FROM proposals WHERE id=?', (proposal_id,)).fetchone()
            if not row:
                raise GuardError('proposal_not_found')
            p = json.loads(row['data'])
            if p['status'] == 'approved':
                return p['outcome']
            if p['expires_at'] <= self.s.clock():
                raise GuardError('proposal_expired')
            w = self.s._work(c, p['work_id'])
            if (w['generation'], w['revision']) != (p['generation'], p['base_revision']):
                raise GuardError('proposal_stale')
            blockers = self._blockers(c, w, p['kind'], p['target'])
            if blockers:
                raise GuardError(blockers[0])
            checked_root(w['root'], self.s.allowed)
            snap = snapshot(w['root'])
            if not p['snapshot']['complete'] or snap['digest'] != p['snapshot']['digest']:
                raise GuardError('workspace_changed')
            if p['kind'] == 'failover' and p['target'] == 'DC' and emergency_ack is not True:
                raise GuardError('emergency_confirmation_required')
            if p['kind'] == 'handoff':
                lease = secrets.token_urlsafe(32)
                w['generation'] += 1
                w['lease_digest'] = secret_digest(lease)
                w['attach_digest'] = snap['digest']
                w['session_state'] = 'awaiting_attach'
                w['web_state'] = 'unknown'
                w['chat_url'] = ''
                lease_path = self.s.runtime / 'leases' / f"{w['id']}-g{w['generation']}.json"
                atomic_json(lease_path, {'work_id': w['id'], 'generation': w['generation'], 'lease': lease}, private=True)
                outcome = {'work_id': w['id'], 'generation': w['generation'], 'kind': 'handoff',
                           'lease_path': str(lease_path), 'session_state': 'awaiting_attach',
                           'browser_delivery': 'manual', 'proposal_id': proposal_id}
            else:
                w['primary'] = p['target']
                outcome = {'work_id': w['id'], 'generation': w['generation'], 'kind': 'failover',
                           'primary': w['primary'], 'job_dispatched': False, 'proposal_id': proposal_id}
            self.s._save(c, w)
            p.update(status='approved', approved_at=self.s.clock(), outcome=outcome)
            c.execute('UPDATE proposals SET data=? WHERE id=?', (json.dumps(p, ensure_ascii=False), proposal_id))
            self.s._event(c, w['id'], 'recovery_approved', outcome)
        atomic_json(self.s.runtime / 'handoffs' / (p['id'] + '.approved.json'), p)
        return outcome

    def attach(self, work_id, generation, lease, chat_url):
        if chat_url and not chat_url.startswith('https://chatgpt.com/c/'):
            raise GuardError('invalid_chat_url')
        with self.s.tx() as c:
            w = self.s._auth(c, work_id, generation, lease, active=False)
            if w['session_state'] != 'awaiting_attach':
                raise GuardError('not_awaiting_attach')
            checked_root(w['root'], self.s.allowed)
            if snapshot(w['root'])['digest'] != w['attach_digest']:
                raise GuardError('workspace_changed')
            w.update(session_state='active', chat_url=chat_url, web_state='responding')
            w.pop('attach_digest', None)
            self.s._save(c, w)
            self.s._event(c, work_id, 'new_session_attached', {'generation': generation})
        return self.s.get_work(work_id)

    def prompt(self, proposal_id):
        p = self.get(proposal_id)
        packet = p['packet']
        preface = ('승인 전 인계 준비본입니다. 새 실행을 시작하지 마십시오.' if p['status'] != 'approved'
                   else '사용자가 승인한 인계입니다. 먼저 인계 상태와 실행 기록을 읽고 확인하십시오.')
        text = f"# WebChat Control 인계\n\n{preface}\n\n"
        text += '과거 명령을 반복하지 마십시오. 실행 중/상태불명 작업은 재조회만 합니다. 권한 차단을 우회하지 마십시오.\n\n'
        text += '```json\n' + json.dumps(packet, ensure_ascii=False, indent=2) + '\n```\n'
        if p['status'] == 'approved' and p['kind'] == 'handoff':
            out = p['outcome']
            text += '\n새 generation: ' + str(out['generation']) + '\n'
            text += '인증 정보는 메시지에 복사하지 말고, 승인된 로컬 도구로 아래 세션 파일을 사용하십시오.\n'
            text += '세션 파일: ' + out['lease_path'] + '\n'
            text += ('프로젝트 관리 디렉터리에서 `python -m webchat_control.cli --home . attach --lease-file "'
                     + out['lease_path'] + '" --chat-url "현재 새 채팅 URL"`을 실행하고 root와 checkpoint를 확인하십시오.\n')
        return text

    def tick(self):
        """No timer-based timeout -> re-execute transition; explicit evidence only."""
        for w in self.s.public_state()['works']:
            if w['session_state'] == 'active' and w['web_state'] in {'stalled', 'disconnected'}:
                try:
                    self.prepare(w['id'])
                except (OSError, GuardError):
                    # Local state remains intact; health collector reports failures separately.
                    continue
