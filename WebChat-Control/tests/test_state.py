import tempfile
import unittest
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
from webchat_control.state import Store
from webchat_control.safety import GuardError

class StateTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.home = Path(self.temp.name)
        self.root = self.home / 'workspaces' / '한글 test'
        self.root.mkdir(parents=True)
        self.now = 1000.0
        self.store = Store(self.home, clock=lambda: self.now)
        self.work, self.lease = self.store.create_work(self.root, 'A', '안전 검증', 'DC', managed=True)
    def tearDown(self):
        self.temp.cleanup()
    def claim(self, key='one', argv=None, **kw):
        return self.store.claim_run(self.work['id'], 1, self.lease, key,
                                    argv or ['python', '-c', 'pass'], 'DC', **kw)
    def test_create_is_durable_without_secret_in_public_state(self):
        other = Store(self.home)
        self.assertEqual(other.get_work(self.work['id'])['title'], '안전 검증')
        self.assertNotIn(self.lease, str(other.public_state()))
        self.assertNotIn('lease_digest', other.get_work(self.work['id']))
    def test_lane_cannot_be_double_booked(self):
        with self.assertRaisesRegex(GuardError, 'lane_busy'):
            self.store.create_work(self.root, 'A', 'other', 'AD', managed=True)
    def test_outside_root_is_rejected(self):
        with self.assertRaisesRegex(GuardError, 'outside_allowed_roots'):
            self.store.create_work(self.home, 'B', 'unsafe', 'DC', managed=True)
    def test_operation_key_is_idempotent(self):
        one, created = self.claim()
        two, created_again = self.claim()
        self.assertTrue(created)
        self.assertFalse(created_again)
        self.assertEqual(one['id'], two['id'])
    def test_same_key_with_different_payload_rejected(self):
        self.claim()
        with self.assertRaisesRegex(GuardError, 'operation_key_conflict'):
            self.claim(argv=['python', '-c', 'print(1)'])
    def test_concurrent_duplicate_claims_have_single_owner(self):
        with ThreadPoolExecutor(max_workers=6) as pool:
            out = list(pool.map(lambda _: self.claim(), range(6)))
        self.assertEqual(sum(created for _, created in out), 1)
        self.assertEqual(len({run['id'] for run, _ in out}), 1)
    def test_second_active_operation_is_blocked(self):
        self.claim()
        with self.assertRaisesRegex(GuardError, 'active_or_unknown_run'):
            self.claim(key='two')
    def test_wrong_lease_is_rejected(self):
        with self.assertRaisesRegex(GuardError, 'invalid_lease'):
            self.store.checkpoint(self.work['id'], 1, 'bad', {'next_action': 'unsafe'})
    def test_old_generation_is_rejected(self):
        with self.assertRaisesRegex(GuardError, 'stale_generation'):
            self.store.checkpoint(self.work['id'], 0, self.lease, {'next_action': 'unsafe'})
    def test_checkpoint_preserves_constraints_and_bumps_revision(self):
        self.store.checkpoint(self.work['id'], 1, self.lease, {'next_action': '검사', 'completed': ['조사']})
        w = self.store.get_work(self.work['id'])
        self.assertEqual(w['checkpoint']['next_action'], '검사')
        self.assertGreater(w['revision'], 0)
    def test_session_observation_is_scoped_and_expires(self):
        self.store.observe(self.work['id'], 1, self.lease, 'AD', 'ok', ['read'], 'actual tool call', root=str(self.root))
        self.assertEqual(self.store.session_tools(self.work['id'])['AD']['status'], 'ok')
        self.now += 301
        self.assertEqual(self.store.session_tools(self.work['id'])['AD']['status'], 'stale')
    def test_observations_do_not_leak_to_other_chat(self):
        self.store.observe(self.work['id'], 1, self.lease, 'AD', 'ok', ['read'], 'success', root=str(self.root))
        root_b = self.home / 'workspaces' / 'separate-b'
        root_b.mkdir()
        b, _ = self.store.create_work(root_b, 'B', 'B', 'DS', managed=True)
        self.assertEqual(self.store.session_tools(b['id'])['AD']['status'], 'unknown')
    def test_local_health_never_promotes_session_health(self):
        self.store.record_local({'AD': {'status': 'reachable', 'checked_at': self.now}})
        self.assertEqual(self.store.session_tools(self.work['id'])['AD']['status'], 'unknown')
    def test_reported_evidence_keeps_source_and_redacts_secrets(self):
        self.store.observe(self.work['id'], 1, self.lease, 'AD', 'error', [], 'Authorization: Bearer abcdefghijklmn', root=str(self.root))
        o = self.store.session_tools(self.work['id'])['AD']
        self.assertEqual(o['source'], 'agent_reported')
        self.assertNotIn('abcdefghijklmn', o['reason'])
    def test_wrong_primary_cannot_start_run(self):
        with self.assertRaisesRegex(GuardError, 'not_current_primary'):
            self.store.claim_run(self.work['id'], 1, self.lease, 'z', ['python'], 'AD')
    def test_public_state_exposes_non_authorizing_queue_projection(self):
        public = self.store.public_state()
        project = public['projects'][0]
        self.assertEqual(
            project['main_chat']['work_id'],
            self.work['id'],
        )
        self.assertEqual(project['main_chat']['generation'], 1)
        self.assertFalse(project['main_chat']['has_bound_chat'])
        self.assertEqual(project['subsession_count'], 0)
        self.assertEqual(public['queue'][0]['work_id'], self.work['id'])
        self.assertEqual(public['queue'][0]['lane'], 'A')
        self.assertEqual(public['queue'][0]['queue_state'], 'ready')
        planner = public['planner']
        self.assertEqual(planner['mode'], 'proposal_only')
        self.assertEqual(planner['queue_persistence'], 'projection_only')
        self.assertIs(planner['execution_authorized'], False)
        self.assertIs(planner['mutation_authorized'], False)
        self.assertIs(planner['deletion_authorized'], False)
        self.assertIs(planner['automatic_dispatch'], False)
        self.assertEqual(planner['host_boundary'], 'unverified')
        safety = public['safety']
        self.assertEqual(safety['policy'], 'chromedex-host-lockdown-20260922-v1')
        self.assertIs(safety['runtime_loaded'], True)
        self.assertIs(safety['host_execution_enabled'], False)
        self.assertIs(safety['automatic_cleanup_enabled'], False)
        self.assertIs(safety['permanent_delete_available'], False)
        self.assertIs(safety['os_boundary_verified'], False)
        sandbox = public['sandbox']
        self.assertEqual(sandbox['phase'], 'phase_c_pending')
        self.assertEqual(sandbox['capability_probe'], 'not_performed')
        self.assertIsNone(sandbox['windows_sandbox_enabled'])
        self.assertIsNone(sandbox['wsb_cli_available'])
        self.assertIs(sandbox['launch_authorized'], False)
        self.assertIs(sandbox['automatic_stop'], False)
        self.assertIs(sandbox['automatic_cleanup'], False)
        registry = public['sandbox_registry']
        self.assertEqual(registry['status'], 'ok')
        self.assertEqual(registry['jobs'], [])
        self.assertEqual(registry['total_seen'], 0)
        self.assertIs(registry['read_only'], True)

    def test_project_main_is_unique_and_public(self):
        main = self.store.project_main(self.work['project_id'])
        self.assertEqual(main['id'], self.work['id'])
        self.assertEqual(main['role'], 'MAIN')
        self.assertNotIn('lease_digest', main)

    def test_bind_main_chat_is_idempotent_and_conflict_safe(self):
        project_id = self.work['project_id']
        url = 'https://chatgpt.com/c/main-chat-001'
        first = self.store.bind_main_chat(project_id, 1, url)
        second = self.store.bind_main_chat(project_id, 1, url)
        self.assertEqual(first['chat_url'], url)
        self.assertEqual(second['chat_url'], url)
        with self.assertRaisesRegex(
            GuardError,
            'main_chat_binding_conflict',
        ):
            self.store.bind_main_chat(
                project_id,
                1,
                'https://chatgpt.com/c/main-chat-002',
            )

    def test_bind_main_chat_rejects_stale_generation(self):
        with self.assertRaisesRegex(GuardError, 'stale_generation'):
            self.store.bind_main_chat(
                self.work['project_id'],
                2,
                'https://chatgpt.com/c/main-chat-001',
            )

    def test_public_project_counts_subsessions(self):
        worker_root = self.home / 'workspaces' / 'worker-b'
        worker_root.mkdir()
        self.store.create_chat_work(
            self.work['project_id'],
            worker_root,
            'B',
            'WORKER',
            'Worker',
            'AD',
            managed=True,
        )
        public = self.store.public_state()
        project = public['projects'][0]
        self.assertEqual(project['subsession_count'], 1)
        self.assertEqual(
            project['main_chat']['work_id'],
            self.work['id'],
        )

    def test_rename_project_main_is_metadata_only(self):
        project_id = self.work['project_id']
        root_before = self.store.get_work(self.work['id'])['root']
        project, main = self.store.rename_project_main(
            project_id,
            '새 Project 이름',
            '새 MAIN 이름',
        )
        self.assertEqual(project['name'], '새 Project 이름')
        self.assertEqual(main['title'], '새 MAIN 이름')
        self.assertEqual(main['id'], self.work['id'])
        self.assertEqual(main['generation'], 1)
        self.assertEqual(main['root'], root_before)
        self.assertTrue(self.root.is_dir())

    def test_rename_project_main_preserves_bound_chat(self):
        project_id = self.work['project_id']
        url = 'https://chatgpt.com/c/rename-preserve-chat'
        self.store.bind_main_chat(project_id, 1, url)
        _, main = self.store.rename_project_main(
            project_id,
            'Project 2',
            'MAIN 2',
        )
        self.assertEqual(main['chat_url'], url)
        self.assertEqual(main['generation'], 1)

if __name__ == '__main__': unittest.main()
