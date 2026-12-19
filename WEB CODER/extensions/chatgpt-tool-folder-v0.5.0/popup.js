(() => {
  'use strict';
  const P = globalThis.__tfc;
  const status = document.getElementById('status');
  const diagnosticHints = document.getElementById('diagnostic-hints');
  const keys = Object.keys(P.DEFAULTS).filter((key) => document.getElementById(key));
  const inputs = Object.fromEntries(keys.map((key) => [key, document.getElementById(key)]));
  let saveTimer = 0;
  chrome.storage.local.get(P.DEFAULTS, (value) => {
    if (chrome.runtime.lastError) { status.textContent = '설정을 불러오지 못했습니다.'; return; }
    const settings = P.normalizeSettings(value);
    for (const key of keys) {
      if (key === 'extraPatterns') inputs[key].value = settings[key];
      else inputs[key].checked = settings[key];
    }
  });
  function save() {
    const value = {};
    for (const key of keys) value[key] = key === 'extraPatterns' ? inputs[key].value.trim() : inputs[key].checked;
    chrome.storage.local.set(value, () => {
      status.textContent = chrome.runtime.lastError ? '설정 저장 실패' : '저장됨';
    });
  }
  for (const key of keys) inputs[key].addEventListener(key === 'extraPatterns' ? 'input' : 'change', () => {
    clearTimeout(saveTimer);
    if (key === 'extraPatterns') saveTimer = setTimeout(save, 250);
    else save();
  });
  inputs.extraPatterns.addEventListener('change', () => { clearTimeout(saveTimer); save(); });
  document.getElementById('diagnostics').addEventListener('click', async () => {
    status.textContent = '진단 수집 중…';
    diagnosticHints.textContent = '';
    try {
      const [tab] = await chrome.tabs.query({ active: true, currentWindow: true });
      if (!tab?.id) throw new Error('활성 탭을 찾지 못했습니다.');
      const response = await chrome.tabs.sendMessage(tab.id, { type: 'tfc:diagnostics' });
      if (!response?.ok || typeof response.json !== 'string') throw new Error(response?.error || '진단 응답이 없습니다.');
      const diagnostic = JSON.parse(response.json);
      const hints = Array.isArray(diagnostic.summary?.hints) ? diagnostic.summary.hints.filter((hint) => typeof hint === 'string') : [];
      await navigator.clipboard.writeText(response.json);
      const kb = (new TextEncoder().encode(response.json).byteLength / 1024).toFixed(1);
      status.textContent = '복사됨 (' + kb + ' KB, 힌트 ' + hints.length + '개)';
      for (const hint of hints.slice(0, 3)) {
        const line = document.createElement('span');
        line.textContent = hint.length > 100 ? hint.slice(0, 99) + '…' : hint;
        if (diagnosticHints.childNodes.length) diagnosticHints.append(document.createElement('br'));
        diagnosticHints.append(line);
      }
    } catch (_) {
      status.textContent = '복사 실패: ChatGPT 탭을 새로고침하고 다시 시도하세요. 브라우저의 클립보드 권한도 확인하세요.';
    }
  });
})();
