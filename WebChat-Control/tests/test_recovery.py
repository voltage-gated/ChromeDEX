import json
import tempfile
import unittest
from pathlib import Path
from webchat_control.state import Store
from webchat_control.recovery import Recovery
from webchat_control.safety import GuardError

class RecoveryTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.home = Path(self.temp.name)
        self.root = self.home / 'workspaces' / 'sample'
        self.root.mkdir(parents=True)
        (self.root / 'source.txt').write_text('original', encoding='utf8')
        self.now = 1000.0
        self.s = Store(self.home, clock=lambda: self.now)
        self.w, self.lease = self.s.create_work(self.root, 'A', 'Test', 'AD', managed=True)
        self.r = Recovery(self.s)
    def tearDown(self): self.temp.cleanup()
    def prepare(self, **kw): return self.r.prepare(self.w['id'], **kw)
    def approve(self, p, **kw): return self.r.approve(p['id'], confirmation='APPROVE', **kw)
    def test_prepare_does_not_change_owner_or_generation(self):
        p = self.prepare()
        self.assertEqual(p['status'], 'prepared')
        self.assertEqual(self.s.get_work(self.w['id'])['generation'], 1)
        self.s.checkpoint(self.w['id'], 1, self.lease, {'next_action': 'still owned'})
    def test_approval_without_explicit_confirmation_is_rejected(self):
        p = self.prepare()
        with self.assertRaisesRegex(GuardError, 'human_confirmation_required'):
            self.r.approve(p['id'], confirmation='')
    def test_valid_approval_revokes_old_lease_and_requires_attach(self):
        out = self.approve(self.prepare())
        w = self.s.get_work(self.w['id'])
        self.assertEqual(w['generation'], 2)
        self.assertEqual(w['session_state'], 'awaiting_attach')
        with self.assertRaisesRegex(GuardError, 'stale_generation'):
            self.s.checkpoint(w['id'], 1, self.lease, {})
        fresh = json.loads(Path(out['lease_path']).read_text('utf8'))
        with self.assertRaisesRegex(GuardError, 'new_session_not_attached'):
            self.s.claim_run(w['id'], 2, fresh['lease'], 'x', ['python'], 'AD')
        self.r.attach(w['id'], 2, fresh['lease'], 'https://chatgpt.com/c/new-session')
        self.assertEqual(self.s.get_work(w['id'])['session_state'], 'active')
    def test_repeated_approval_does_not_create_third_generation(self):
        p = self.prepare()
        a, b = self.approve(p), self.approve(p)
        self.assertEqual(a['generation'], b['generation'])
        self.assertEqual(self.s.get_work(self.w['id'])['generation'], 2)
    def test_changed_checkpoint_rejects_old_proposal(self):
        p = self.prepare()
        self.s.checkpoint(self.w['id'], 1, self.lease, {'next_action': 'new'})
        with self.assertRaisesRegex(GuardError, 'proposal_stale'):
            self.approve(p)

    def test_metadata_rename_rejects_old_handoff_proposal(self):
        p = self.prepare()
        self.s.rename_project_main(
            self.w['project_id'],
            'Renamed Project',
            'Renamed MAIN',
        )
        with self.assertRaisesRegex(GuardError, 'proposal_stale'):
            self.approve(p)
    def test_changed_file_rejects_old_proposal(self):
        p = self.prepare()
        (self.root / 'source.txt').write_text('changed', encoding='utf8')
        with self.assertRaisesRegex(GuardError, 'workspace_changed'):
            self.approve(p)
    def test_changed_file_after_approval_blocks_attach(self):
        out = self.approve(self.prepare())
        fresh = json.loads(Path(out['lease_path']).read_text('utf8'))
        (self.root / 'source.txt').write_text('changed later', encoding='utf8')
        with self.assertRaisesRegex(GuardError, 'workspace_changed'):
            self.r.attach(self.w['id'], 2, fresh['lease'], '')
    def test_expired_proposal_is_rejected(self):
        p = self.prepare()
        self.now += 601
        with self.assertRaisesRegex(GuardError, 'proposal_expired'):
            self.approve(p)
    def test_accepted_running_unknown_each_block_takeover(self):
        run, _ = self.s.claim_run(self.w['id'], 1, self.lease, 'one', ['python'], 'AD')
        for state in ['accepted', 'running', 'unknown']:
            self.s.update_run(run['id'], 1, self.lease, state)
            p = self.prepare()
            self.assertIn('active_or_unknown_run', p['blocked_reasons'])
            with self.assertRaisesRegex(GuardError, 'active_or_unknown_run'):
                self.approve(p)
    def test_preparation_is_idempotent(self):
        self.assertEqual(self.prepare()['id'], self.prepare()['id'])
    def test_watch_tick_only_prepares(self):
        self.s.web_observe(self.w['id'], 1, self.lease, 'stalled')
        self.r.tick()
        state = self.s.public_state()['works'][0]
        self.assertEqual(state['generation'], 1)
        self.assertEqual(len(state['proposals']), 1)
        self.assertEqual(state['proposals'][0]['status'], 'prepared')
        self.assertFalse(list((self.home / '.runtime' / 'leases').glob('*')) if (self.home / '.runtime' / 'leases').exists() else [])
    def test_passive_silence_does_not_trigger_takeover(self):
        self.now += 3600
        self.r.tick()
        self.assertEqual(self.s.public_state()['works'][0]['proposals'], [])
    def test_unmanaged_work_cannot_be_approved(self):
        root_b = self.home / 'workspaces' / 'unmanaged-b'
        root_b.mkdir()
        other, _ = self.s.create_work(root_b, 'B', 'unmanaged', 'AD', managed=False)
        p = self.r.prepare(other['id'])
        with self.assertRaisesRegex(GuardError, 'unmanaged_writer'):
            self.approve(p)
    def test_permission_denial_is_not_treated_as_failover(self):
        self.s.observe(self.w['id'], 1, self.lease, 'AD', 'blocked', [], 'approval needed', root=self.root, gate='permission')
        self.s.observe(self.w['id'], 1, self.lease, 'DS', 'ok', ['shell'], 'ok', root=self.root)
        with self.assertRaisesRegex(GuardError, 'permission_requires_user_action'):
            self.approve(self.prepare(kind='failover', target='DS'))
    def test_local_only_candidate_cannot_be_approved(self):
        self.s.record_local({'DS': {'status': 'reachable', 'checked_at': self.now}})
        with self.assertRaisesRegex(GuardError, 'candidate_not_verified'):
            self.approve(self.prepare(kind='failover', target='DS'))
    def test_missing_capability_is_rejected(self):
        self.s.observe(self.w['id'], 1, self.lease, 'DS', 'ok', ['read'], 'ok', root=self.root)
        with self.assertRaisesRegex(GuardError, 'candidate_capability_mismatch'):
            self.approve(self.prepare(kind='failover', target='DS'))
    def test_candidate_expiry_rechecked_at_approval(self):
        self.s.observe(self.w['id'], 1, self.lease, 'DS', 'ok', ['shell'], 'ok', root=self.root)
        p = self.prepare(kind='failover', target='DS')
        self.now += 301
        with self.assertRaisesRegex(GuardError, 'candidate_not_verified'):
            self.approve(p)
    def test_valid_failover_changes_route_but_does_not_start_run(self):
        self.s.observe(self.w['id'], 1, self.lease, 'DS', 'ok', ['shell'], 'ok', root=self.root)
        self.approve(self.prepare(kind='failover', target='DS'))
        w = self.s.get_work(self.w['id'])
        self.assertEqual(w['primary'], 'DS')
        self.assertEqual(w['generation'], 1)
        self.assertEqual(self.s.runs(w['id']), [])
        with self.assertRaisesRegex(GuardError, 'not_current_primary'):
            self.s.claim_run(w['id'], 1, self.lease, 'old', ['python'], 'AD')
    def test_emergency_dc_needs_separate_confirmation(self):
        self.s.observe(self.w['id'], 1, self.lease, 'DC', 'ok', ['shell'], 'ok', root=self.root)
        p = self.prepare(kind='failover', target='DC')
        with self.assertRaisesRegex(GuardError, 'emergency_confirmation_required'):
            self.approve(p)
        self.approve(p, emergency_ack=True)
        self.assertEqual(self.s.get_work(self.w['id'])['primary'], 'DC')
    def test_packet_contains_checkpoint_but_no_lease_secret(self):
        self.s.checkpoint(self.w['id'], 1, self.lease, {'next_action': 'do not repeat', 'remaining': ['verify']})
        p = self.prepare()
        self.assertIn('do not repeat', json.dumps(p['packet']))
        self.assertNotIn(self.lease, json.dumps(p))
    def test_closed_generation_cannot_report_success(self):
        self.approve(self.prepare())
        with self.assertRaisesRegex(GuardError, 'stale_generation'):
            self.s.observe(self.w['id'], 1, self.lease, 'AD', 'ok', ['shell'], 'late', root=self.root)

    def _worker(self, lane='B', role='WORKER'):
        root = self.home / 'workspaces' / ('worker-' + lane.lower())
        root.mkdir()
        (root / 'worker.txt').write_text('worker', encoding='utf8')
        return self.s.create_chat_work(
            self.w['project_id'], root, lane, role, role.title(), 'DS', managed=True)

    def test_main_handoff_does_not_change_worker_generation_or_checkpoint(self):
        worker, worker_lease = self._worker()
        self.s.checkpoint(worker['id'], 1, worker_lease,
                          {'completed': ['worker state'], 'next_action': 'keep working'})
        before = self.s.get_work(worker['id'])
        out = self.approve(self.prepare())
        after = self.s.get_work(worker['id'])
        self.assertEqual(out['work_id'], self.w['id'])
        self.assertEqual(after['generation'], before['generation'])
        self.assertEqual(after['checkpoint'], before['checkpoint'])

    def test_worker_handoff_does_not_change_main_generation_or_checkpoint(self):
        worker, _ = self._worker()
        before = self.s.get_work(self.w['id'])
        p = self.r.prepare(worker['id'])
        out = self.r.approve(p['id'], confirmation='APPROVE')
        after = self.s.get_work(self.w['id'])
        self.assertEqual(out['work_id'], worker['id'])
        self.assertEqual(after['generation'], before['generation'])
        self.assertEqual(after['checkpoint'], before['checkpoint'])

    def test_main_packet_has_read_only_sibling_summary_without_lease(self):
        worker, worker_lease = self._worker()
        self.s.checkpoint(
            worker['id'],
            1,
            worker_lease,
            {
                'completed': ['worker done'],
                'next_action': 'do not recreate worker',
            },
        )
        packet = self.prepare()['packet']
        self.assertEqual(packet['project']['id'], self.w['project_id'])
        self.assertEqual({x['work_id'] for x in packet['project_chats']},
                         {self.w['id'], worker['id']})
        self.assertEqual(packet['main_chat']['work_id'], self.w['id'])
        self.assertEqual(
            {x['work_id'] for x in packet['subsessions']},
            {worker['id']},
        )
        worker_summary = next(
            item for item in packet['subsessions']
            if item['work_id'] == worker['id']
        )
        self.assertEqual(
            worker_summary['checkpoint']['completed'],
            ['worker done'],
        )
        self.assertTrue(worker_summary['folder_snapshot']['complete'])
        self.assertTrue(worker_summary['folder_snapshot']['digest'])
        encoded = json.dumps(packet['project_chats'])
        self.assertNotIn('lease', encoded)
        self.assertNotIn('argv', encoded)

    def test_worker_packet_names_main_but_excludes_sibling_private_state(self):
        worker, _ = self._worker()
        packet = self.r.prepare(worker['id'])['packet']
        self.assertEqual(packet['project']['id'], self.w['project_id'])
        self.assertEqual(packet['main_chat']['work_id'], self.w['id'])
        self.assertNotIn('project_chats', packet)
        self.assertNotIn('lease', json.dumps(packet['main_chat']))

    def test_prepare_persists_bounded_browser_handoff_context(self):
        self.s.checkpoint(self.w['id'], 1, self.lease, {
            'completed': ['kept'],
            'remaining': ['continue'],
            'uncertain': ['browser response'],
            'next_action': 'inspect before resume',
        })
        browser_context = {
            'old_conversation_id': 'conversation-old-0001',
            'old_dispatch_id': 'dispatch-old-0001',
            'browser_state': 'STALLED_SUSPECTED',
            'last_observed_at': 1234.5,
        }
        proposal = self.r.prepare(
            self.w['id'], browser_context=browser_context)
        packet = proposal['packet']
        self.assertEqual(packet['browser_context'], browser_context)
        self.assertEqual(packet['completed'], ['kept'])
        self.assertEqual(packet['remaining'], ['continue'])
        self.assertEqual(packet['uncertain'], ['browser response'])
        self.assertIn('local_run_summary', packet)
        self.assertIn('artifact_summary', packet)
        encoded = json.dumps(packet)
        for forbidden in [
            'lease_digest', 'attach_digest', 'debug_port',
            'profile_dir', 'target_id'
        ]:
            self.assertNotIn(forbidden, encoded)

    def test_browser_prompt_requires_approved_handoff(self):
        proposal = self.prepare()
        with self.assertRaisesRegex(GuardError, 'proposal_not_approved'):
            self.r.browser_prompt(proposal['id'])

    def test_browser_prompt_contains_packet_but_no_private_attach_material(self):
        proposal = self.prepare()
        self.approve(proposal)
        text = self.r.browser_prompt(proposal['id'])
        self.assertIn('# WebChat Control 인계', text)
        self.assertIn(proposal['id'], text)
        self.assertNotIn('.runtime', text)
        self.assertNotIn('lease_path', text)
        self.assertNotIn('python -m webchat_control.cli', text)
        self.assertIn('반복하지 마십시오', text)
        self.assertIn('같은 MAIN Work', text)
        self.assertIn('no_replay_items', text)

    def test_main_bootstrap_prompt_is_bounded_and_project_aware(self):
        worker, worker_lease = self._worker()
        self.s.checkpoint(
            worker['id'],
            1,
            worker_lease,
            {'completed': ['done'], 'next_action': 'leave completed'},
        )
        text = self.r.main_bootstrap_prompt(self.w['project_id'])
        self.assertIn('# ChromeDEX MAIN Chat 배정', text)
        self.assertIn(self.w['id'], text)
        self.assertIn(worker['id'], text)
        self.assertIn('subsessions', text)
        self.assertIn('no_replay_items', text)
        self.assertNotIn('lease_digest', text)
        self.assertNotIn('attach_digest', text)
        self.assertNotIn('lease_path', text)
        self.assertNotIn('.runtime', text)
        self.assertLessEqual(len(text.encode('utf8')), 65536)

    def test_latest_approved_handoff_matches_new_generation(self):
        proposal = self.prepare()
        out = self.approve(proposal)
        latest = self.r.latest_approved_handoff(
            self.w['id'],
            out['generation'],
        )
        self.assertIsNotNone(latest)
        self.assertEqual(latest['id'], proposal['id'])

    def test_manual_handoff_attach_uses_same_work_new_generation(self):
        proposal = self.prepare()
        out = self.approve(proposal)
        before_id = self.w['id']
        work = self.r.attach_manual_handoff(
            proposal['id'],
            'https://chatgpt.com/c/manual-main-002',
        )
        self.assertEqual(work['id'], before_id)
        self.assertEqual(work['generation'], out['generation'])
        self.assertEqual(work['session_state'], 'active')
        self.assertEqual(
            work['chat_url'],
            'https://chatgpt.com/c/manual-main-002',
        )
        latest = self.r.get(proposal['id'])
        self.assertEqual(
            latest['outcome']['manual_delivery']['state'],
            'attached',
        )

    def test_manual_handoff_attach_still_checks_workspace_snapshot(self):
        proposal = self.prepare()
        self.approve(proposal)
        (self.root / 'source.txt').write_text(
            'changed after approval',
            encoding='utf8',
        )
        with self.assertRaisesRegex(GuardError, 'workspace_changed'):
            self.r.attach_manual_handoff(
                proposal['id'],
                'https://chatgpt.com/c/manual-main-002',
            )

    def test_provider_attach_requires_accepted_approved_handoff(self):
        proposal = self.prepare()
        self.approve(proposal)
        self.r.set_provider_delivery(
            proposal['id'], 'provider_pending',
            dispatch_id='dispatch-a')
        with self.assertRaisesRegex(
            GuardError, 'provider_delivery_not_accepted'
        ):
            self.r.attach_provider_handoff(
                proposal['id'], 'https://chatgpt.com/c/conv-a')

    def test_provider_attach_uses_private_lease_locally_and_marks_active(self):
        proposal = self.prepare()
        self.approve(proposal)
        self.r.set_provider_delivery(
            proposal['id'], 'accepted',
            dispatch_id='dispatch-a',
            conversation_id='conv-a')
        work = self.r.attach_provider_handoff(
            proposal['id'], 'https://chatgpt.com/c/conv-a')
        self.assertEqual(work['session_state'], 'active')
        self.assertEqual(work['chat_url'], 'https://chatgpt.com/c/conv-a')
        updated = self.r.get(proposal['id'])
        self.assertEqual(
            updated['outcome']['provider_delivery']['state'],
            'provider_attached')

if __name__ == '__main__': unittest.main()
