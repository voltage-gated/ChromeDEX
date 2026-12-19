'use strict';
const assert = require('node:assert/strict');
const P = require('../patterns.js');
let assertions = 0;
function check(name, actual, expected = true) {
  assert.equal(actual, expected, name);
  assertions++;
}
for (const text of ['앱 여는 중', 'DevSpace 여는 중', 'DevSpace 열림', '앱 열기', 'Opening app…', 'Opening DevSpace', 'DevSpace opened', 'Opened DevSpace', 'Opening DevSpace CSP off', 'DevSpace 여는 중CSP 꺼짐']) {
  check('status with badge: ' + text, P.isStatus(text, true, false));
  check('status with icon: ' + text, P.isStatus(text, false, true));
  check('no UI evidence: ' + text, P.isStatus(text, false, false), false);
}
for (const text of ['CSP 꺼짐', 'CSP켜짐', 'CSP off', 'CSP ON']) check('badge: ' + text, P.isBadge(text));
for (const text of ['CSP offline', 'This mentions CSP off', 'CSP off later']) check('not badge: ' + text, P.isBadge(text), false);
for (const text of ['Waiting for a tool result.', 'Waiting for a tool result', 'waiting FOR a TOOL result.']) check('waiting: ' + text, P.isWaiting(text));
for (const text of ['Waiting for a tool result. Then continue.', 'I am waiting for a tool result.', 'DevSpace 열림에 대해 설명합니다', '일반 본문', 'x'.repeat(80)]) {
  check('not waiting: ' + text, P.isWaiting(text), false);
  check('not status: ' + text, P.isStatus(text, true, true), false);
}
check('busy Korean', P.isBusy('DevSpace 여는 중'));
check('busy English', P.isBusy('Opening DevSpace'));
check('busy waiting', P.isBusy('Waiting for a tool result.'));
check('completed Korean', P.isBusy('DevSpace 열림'), false);
check('completed English', P.isBusy('DevSpace opened'), false);
const hosts = P.compileHosts('*.example.com, widgets.example.org, [invalid], https://bad.example/path, *.chatgpt.com');
check('valid host patterns only', hosts.length, 3);
for (const url of ['https://abc.web-sandbox.oaiusercontent.com/x', 'https://web-sandbox.example/x', 'https://x.oaiusercontent.com/path', 'https://sub.example.com/widget', 'https://widgets.example.org/a']) check('widget URL: ' + url, P.isWidgetSrc(url, hosts));
for (const url of ['https://chatgpt.com/sandbox', 'https://chat.openai.com/x', 'about:blank', 'blob:https://abc.oaiusercontent.com/a', 'javascript:alert(1)', 'data:text/html,hello', 'https://example.com/', 'https://example.com.evil.org/', '::::']) check('non-widget URL: ' + url, P.isWidgetSrc(url, hosts), false);
check('own-host remains exempt with custom wildcard', P.isWidgetSrc('https://chatgpt.com/x', P.compileHosts('*')), false);
check('case-insensitive host', P.isWidgetSrc('https://ABC.OAIUSERCONTENT.COM/x'));
check('short raw text only', P.isStatus(' '.repeat(80) + '앱 여는 중', true, false), false);
assert.deepEqual(P.normalizeSettings({ enabled: false, deferWidgets: false, autoLoadOnExpand: true, stopShimmer: false, contentVisibility: false, extraPatterns: 'x.com' }), { enabled: false, deferWidgets: false, autoLoadOnExpand: true, stopShimmer: false, contentVisibility: false, extraPatterns: 'x.com' });
assertions++;
assert.deepEqual(P.normalizeSettings({ enabled: 'false', deferWidgets: null, extraPatterns: 42 }), P.DEFAULTS);
assertions++;
check('old settings inherit stopShimmer on', P.normalizeSettings({ enabled: true }).stopShimmer);
check('old settings inherit contentVisibility on', P.normalizeSettings({ enabled: true }).contentVisibility);
check('runner never widget', P.isWidgetSrc('https://cdn.platform.openai.com/deployments/dil/v14/runner.html'), false);
check('runner exempt with wildcard', P.isWidgetSrc('https://cdn.platform.openai.com/deployments/dil/v14/runner.html', P.compileHosts('*')), false);
check('long app summary is not status pattern', P.isStatus('AD 보컬 MIDI와 YIN 피치 정합성', true, true), false);
for (const text of ['3m 16s 동안 처리함', '4m 23s 동안 처리함', '1h 2m 3s 동안 생각함', '16s동안처리함', 'Thought for 2 minutes', 'Worked for 4m 23s', 'reasoned for 1 minute']) check('thought header: ' + text, P.isThought(text));
for (const text of ['Interacted with AgentDock', '점검하고 빌드 계획을 수립함', '앱 여는 중', 'Worked on a tool', '일반 본문', 'x'.repeat(80)]) check('not thought: ' + text, P.isThought(text), false);
for (const url of ['https://mcp-app-012345.web-sandbox.oaiusercontent.com/x', 'https://demo-host-test.ts-net.web-sandbox.oaiusercontent.com/x']) check('measured widget URL: ' + url, P.isWidgetSrc(url));
console.log('PASS patterns.test.js: ' + assertions + ' assertions');
