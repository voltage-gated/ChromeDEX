(() => {
  'use strict';
  const recentErrors = [];
  function reportError(error) {
    const message = String(error?.stack || error?.message || error).slice(0, 1000);
    // Error messages/stacks can contain URLs or conversation text; keep only a safe type.
    const type = ['Error', 'TypeError', 'RangeError', 'SyntaxError', 'ReferenceError', 'DOMException'].includes(error?.name) ? error.name : 'Error';
    recentErrors.push({ time: new Date().toISOString(), type, message: '확장 내부 오류' });
    if (recentErrors.length > 5) recentErrors.shift();
    console.warn('[tfc]', message);
  }
  const P = globalThis.__tfc;
  if (!P || !globalThis.chrome?.storage) return;

  // content.js marks tool items with data-tfc-tool="<kind>"; content.css hides only that attribute.
  // No :has() anywhere: v0.4.3 with broad :has() rules coincided with multi-second long tasks on the live page.
  const TURN = '[data-talvt-turn-state]';
  const MARK = 'data-tfc-tool';
  const MARKED = '[data-tfc-tool]';
  const MSG = '[data-chatgpt-search-message-ids]';
  const REFRESH_MS = 800;

  let settings = { ...P.DEFAULTS };
  let active = false;
  let timer = 0;
  let lastRun = 0;
  const bars = new WeakMap();
  const perf = { refresh: { count: 0, lastMs: 0, totalMs: 0, maxMs: 0, lastAt: null, turnsProcessed: 0 }, mutationCallbacks: 0, longtask: null };
  let longtaskObserver = null;
  function recordLongtasks(entries) {
    for (const entry of entries) {
      if (entry.duration < 50) continue;
      const tasks = perf.longtask;
      tasks.count++;
      tasks.maxMs = Math.max(tasks.maxMs, entry.duration);
      tasks.recent.push({ at: new Date(performance.timeOrigin + entry.startTime).toISOString(), durationMs: entry.duration });
      if (tasks.recent.length > 5) tasks.recent.shift();
    }
  }
  try {
    if (globalThis.PerformanceObserver?.supportedEntryTypes?.includes('longtask')) {
      perf.longtask = { count: 0, maxMs: 0, recent: [] };
      longtaskObserver = new PerformanceObserver((list) => recordLongtasks(list.getEntries()));
      longtaskObserver.observe({ type: 'longtask', buffered: true });
    }
  } catch (_) { perf.longtask = null; longtaskObserver = null; }

  const MARKDOWN = '[data-markdown-text-style], [class*="MarkdownRoot"]';
  const ACTIVITY = '[class*="group/activity-header"]';
  const CSP = 'button[aria-label^="CSP"]';
  // Finds tool items in one turn: element -> kind. Only cheap selectors and short ancestor walks.
  function classify(turn) {
    const found = new Map();
    const add = (element, kind) => { if (element && element !== turn && !found.has(element)) found.set(element, kind); };
    // Tool call: an MCP app or a CSP badge inside a search-message wrapper. The item is the wrapper's
    // parent (block-* in the main list, a classless div in an expanded activity panel).
    for (const anchor of turn.querySelectorAll('[data-mcp-app-portal-target], ' + CSP)) {
      const message = anchor.closest(MSG);
      if (!message || !turn.contains(message)) continue;
      const parent = message.parentElement;
      add(parent && parent !== turn && parent.children.length === 1 ? parent : message, 'block');
    }
    // Step summary rows: text-size-chat > div > activity-header. The "N 동안 처리함" / "생각 중"
    // header has the same shape but sits directly under a flex-1 wrapper.
    for (const header of turn.querySelectorAll(ACTIVITY)) {
      if (header.closest(MSG)) continue;
      const row = header.parentElement?.parentElement;
      if (!row || !row.matches('[class*="text-size-chat"]') || row.parentElement?.classList.contains('flex-1')) continue;
      add(row, 'row');
    }
    // Rows of an expanded activity panel that hold no model commentary.
    for (const row of turn.querySelectorAll('[class~="gap-4"] > [class*="text-size-chat"]')) {
      if (!row.querySelector(MARKDOWN)) add(row, 'step');
    }
    // "Waiting for a tool result." as a <p> or a bare MarkdownRoot: hide the list item holding only it.
    for (const element of turn.querySelectorAll('p, [data-markdown-text-style]')) {
      const text = element.textContent;
      if (text.length > 40 || !P.isWaiting(text)) continue;
      let target = element;
      while (target.parentElement && target.parentElement !== turn && target.parentElement.children.length === 1) target = target.parentElement;
      add(P.isWaiting(target.textContent) ? target : element, 'waiting');
    }
    return found;
  }
  function applyMarks(turn, found) {
    for (const element of turn.querySelectorAll(MARKED)) if (!found.has(element)) element.removeAttribute(MARK);
    for (const [element, kind] of found) if (element.getAttribute(MARK) !== kind) element.setAttribute(MARK, kind);
  }
  // Marked items in document order, outermost only (a row inside a hidden block is not counted twice).
  function toolItems(turn) {
    const items = [];
    for (const element of turn.querySelectorAll(MARKED)) {
      const outer = element.parentElement?.closest(MARKED);
      if (!outer || !turn.contains(outer)) items.push(element);
    }
    return items;
  }
  function barFor(turn) {
    let bar = bars.get(turn);
    if (bar) return bar;
    bar = document.createElement('div');
    bar.className = 'tfc-bar';
    bar.setAttribute('role', 'button');
    bar.tabIndex = 0;
    const label = document.createElement('span');
    const toggle = document.createElement('span');
    toggle.className = 'tfc-toggle';
    bar.append(label, toggle);
    const activate = () => {
      if (turn.hasAttribute('data-tfc-open')) turn.removeAttribute('data-tfc-open');
      else turn.setAttribute('data-tfc-open', '');
      paint(turn, bar, Number(bar.dataset.count) || 0);
    };
    bar.addEventListener('click', activate);
    bar.addEventListener('keydown', (event) => {
      if (event.key === 'Enter' || event.key === ' ') { event.preventDefault(); activate(); }
    });
    bars.set(turn, bar);
    return bar;
  }
  function paint(turn, bar, count) {
    const open = turn.hasAttribute('data-tfc-open');
    const text = '\u{1f527} 도구 호출 ' + count + '회';
    const toggle = open ? '접기 ▾' : '펼치기 ▸';
    if (bar.dataset.count === String(count) && bar.dataset.open === String(open)) return;
    bar.dataset.count = String(count);
    bar.dataset.open = String(open);
    bar.firstChild.textContent = text;
    bar.lastChild.textContent = toggle;
    bar.setAttribute('aria-expanded', String(open));
  }
  function refreshTurn(turn) {
    applyMarks(turn, classify(turn));
    const items = toolItems(turn);
    const bar = barFor(turn);
    if (!items.length) { bar.remove(); return; }
    const first = items[0];
    // Only touch the DOM when the bar is not already in place, so our own insert does not loop.
    if (first.parentElement && bar.nextElementSibling !== first) first.parentElement.insertBefore(bar, first);
    paint(turn, bar, items.length);
  }
  // Completed turns are recounted only when something inside them changes.
  const dirtyTurns = new Set();
  let fullScan = true;
  function refresh() {
    timer = 0;
    lastRun = performance.now();
    if (!active) return;
    const started = lastRun;
    const metrics = perf.refresh;
    metrics.count++;
    metrics.lastAt = new Date(performance.timeOrigin + started).toISOString();
    try {
      const all = fullScan;
      fullScan = false;
      for (const turn of document.querySelectorAll(TURN)) {
        const bar = bars.get(turn);
        if (all || dirtyTurns.has(turn) || turn.getAttribute('data-talvt-turn-state') !== 'complete' || (bar && Number(bar.dataset.count) > 0 && !bar.isConnected)) {
          metrics.turnsProcessed++;
          refreshTurn(turn);
        }
      }
      dirtyTurns.clear();
    } catch (error) { reportError(error); }
    finally {
      metrics.lastMs = performance.now() - started;
      metrics.totalMs += metrics.lastMs;
      metrics.maxMs = Math.max(metrics.maxMs, metrics.lastMs);
    }
  }
  function schedule() {
    if (!active || timer) return;
    timer = setTimeout(refresh, Math.max(0, REFRESH_MS - (performance.now() - lastRun)));
  }
  // childList only: no attribute or text observation, and no per-node queue.
  const observer = new MutationObserver((mutations) => {
    perf.mutationCallbacks++;
    let relevant = false;
    for (const mutation of mutations) {
      for (const node of mutation.addedNodes) {
        if (node.nodeType !== Node.ELEMENT_NODE || node.classList.contains('tfc-bar')) continue;
        relevant = true;
        const turn = mutation.target.closest?.(TURN);
        if (turn) dirtyTurns.add(turn); else fullScan = true;
        break;
      }
    }
    if (relevant) schedule();
  });
  function start() {
    if (active) return;
    active = true;
    document.documentElement.classList.add('tfc-on');
    observer.observe(document, { childList: true, subtree: true });
    schedule();
  }
  function stop() {
    active = false;
    observer.disconnect();
    clearTimeout(timer);
    timer = 0;
    document.documentElement.classList.remove('tfc-on');
    for (const bar of document.querySelectorAll('.tfc-bar')) bar.remove();
    for (const element of document.querySelectorAll(MARKED)) element.removeAttribute(MARK);
    for (const turn of document.querySelectorAll('[data-tfc-open]')) turn.removeAttribute('data-tfc-open');
  }
  function sendSettings() {
    window.dispatchEvent(new CustomEvent('tfc:settings', { detail: JSON.stringify({ ...settings, deferWidgets: settings.enabled && settings.deferWidgets }) }));
  }
  function applySettings(value) {
    settings = P.normalizeSettings(value);
    const root = document.documentElement;
    root.classList.toggle('tfc-stop-shimmer', settings.enabled && settings.stopShimmer);
    root.classList.toggle('tfc-content-visibility', settings.enabled && settings.contentVisibility);
    sendSettings();
    if (settings.enabled) start(); else stop();
  }
  window.addEventListener('tfc:ready', sendSettings);
  chrome.storage.local.get(P.DEFAULTS, (value) => applySettings(chrome.runtime.lastError ? P.DEFAULTS : value));
  chrome.storage.onChanged.addListener((changes, area) => {
    if (area !== 'local') return;
    const value = { ...settings };
    let changed = false;
    for (const key of Object.keys(P.DEFAULTS)) if (Object.hasOwn(changes, key)) { value[key] = changes[key].newValue ?? P.DEFAULTS[key]; changed = true; }
    if (changed) applySettings(value);
  });

  // The bridge responds in the same dispatch call. Never retain an earlier response.
  let mainStatus = null;
  let requestingStatus = false;
  function hostCounts(value) {
    const result = Object.create(null);
    if (!value || typeof value !== 'object') return result;
    for (const [host, count] of Object.entries(value)) {
      if (/^[a-z0-9.*-]{1,253}$/i.test(host) && Number.isSafeInteger(count) && count >= 0) result[host] = count;
    }
    return result;
  }
  window.addEventListener('tfc:status', (event) => {
    if (!requestingStatus || typeof event.detail !== 'string') return;
    try {
      const value = JSON.parse(event.detail);
      if (typeof value?.settingsKnown !== 'boolean' || typeof value.deferWidgets !== 'boolean') return;
      if (!['held', 'released', 'connected', 'disconnected'].every((key) => Number.isSafeInteger(value[key]) && value[key] >= 0)) return;
      mainStatus = { settingsKnown: value.settingsKnown, deferWidgets: value.deferWidgets, held: value.held, released: value.released, connected: value.connected, disconnected: value.disconnected, hosts: hostCounts(value.hosts) };
    } catch (_) { /* an invalid bridge response is unavailable, not diagnostic text */ }
  });

  const EVIDENCE = [CSP, '[data-mcp-app-portal-target]', '[data-mcp-app-frame]', ACTIVITY].join(',');
  const BANNER_PHRASES = ['메시지 전송 시간이 초과', '연결이 해제되었습니다', '전체 답변을 기다리는 중', '다시 시도', 'Something went wrong', 'network error', '표시하지 못했습니다', '열지 못함'];
  function turnState(turn) {
    const state = turn?.getAttribute('data-talvt-turn-state');
    return ['complete', 'in_progress', 'streaming'].includes(state) ? state : (state ? 'other' : null);
  }
  function maskPath(path) {
    // Only known route words survive; conversation, project, GPT IDs and slugs do not.
    const routes = new Set(['c', 'g', 'project', 'projects', 'chat', 'new', 'search', 'settings', 'library']);
    const masked = path.split('/').map((part) => !part || routes.has(part) ? part : '[id]').join('/');
    return masked.length > 512 ? masked.slice(0, 512) + '…' : masked;
  }
  function structure(element) {
    return { tag: element.tagName, cls: (element.getAttribute('class') || '').slice(0, 70), data: element.getAttributeNames().filter((name) => name.startsWith('data-')).slice(0, 8), kids: element.children.length };
  }
  function describe(element, maxDepth, depth = 0) {
    const node = structure(element);
    // No aria values, text, src or data values: even short descendants may be model prose.
    if (depth < maxDepth) node.children = Array.from(element.children).slice(0, 6).map((child) => describe(child, maxDepth, depth + 1));
    return node;
  }
  function evidenceKind(element) {
    if (element.matches(CSP)) return 'csp';
    if (element.hasAttribute('data-mcp-app-portal-target')) return 'mcp-portal';
    if (element.hasAttribute('data-mcp-app-frame')) return 'mcp-frame';
    return 'activity-header';
  }
  function evidenceText(element, kind) {
    const raw = element.textContent || '';
    if (!['csp', 'activity-header'].includes(kind) || element.closest(MARKDOWN) || element.querySelector(MARKDOWN)) return '[' + raw.length + ' chars]';
    const text = P.normalize(raw);
    return text.length <= 60 ? text : '[' + raw.length + ' chars]';
  }
  function iframeHost(frame, grouped = false) {
    try {
      const host = new URL(frame.getAttribute('data-tfc-src') || frame.getAttribute('src') || 'about:blank', document.baseURI).hostname.toLowerCase();
      if (!host) return null;
      return grouped && /(?:^|\.)web-sandbox\.oaiusercontent\.com$/.test(host) ? '*.web-sandbox.oaiusercontent.com' : host;
    } catch (_) { return null; }
  }
  function bannerCounts() {
    const root = document.querySelector('main');
    const counts = BANNER_PHRASES.map(() => 0);
    if (!root) return { banners: [], textNodesScanned: 0, scanLimitReached: false };
    const walker = document.createTreeWalker(root, NodeFilter.SHOW_TEXT);
    let node;
    let scanned = 0;
    while (scanned < 30000 && (node = walker.nextNode())) {
      scanned++;
      if (node.parentElement?.closest('script, style, noscript, textarea, input')) continue;
      const text = node.nodeValue.toLowerCase();
      BANNER_PHRASES.forEach((phrase, index) => {
        const target = phrase.toLowerCase();
        let from = 0;
        let at;
        while ((at = text.indexOf(target, from)) !== -1) { counts[index]++; from = at + target.length; }
      });
    }
    return { banners: BANNER_PHRASES.flatMap((phrase, index) => counts[index] ? [{ phrase, count: counts[index] }] : []), textNodesScanned: scanned, scanLimitReached: scanned === 30000 && !!walker.nextNode() };
  }
  function boundedJSON(dump) {
    const encoder = new TextEncoder();
    dump.truncated = [];
    let json = JSON.stringify(dump, null, 2);
    // Shrink the largest collections first, preserving all section types and the summary.
    while (encoder.encode(json).byteLength > 60 * 1024) {
      const choices = [
        ['turns', dump.turns], ['missed', dump.missed], ['overHidden', dump.overHidden],
        ['thoughtHeaders.items', dump.thoughtHeaders.items], ['recentErrors', dump.recentErrors],
        ['perf.longtask.recent', dump.perf.longtask?.recent],
        ['main.hosts', dump.main?.hosts], ['page.iframes.hosts', dump.page.iframes.hosts]
      ].filter(([, value]) => value && (Array.isArray(value) ? value.length : Object.keys(value).length));
      choices.sort((a, b) => encoder.encode(JSON.stringify(b[1])).byteLength - encoder.encode(JSON.stringify(a[1])).byteLength);
      if (!choices.length) break;
      const [name, value] = choices[0];
      const size = Array.isArray(value) ? value.length : Object.keys(value).length;
      const keep = Math.floor(size / 2);
      if (Array.isArray(value)) value.splice(keep);
      else for (const key of Object.keys(value).slice(keep)) delete value[key];
      let record = dump.truncated.find((entry) => entry.field === name);
      if (!record) { record = { field: name, removed: 0 }; dump.truncated.push(record); }
      record.removed += size - keep;
      json = JSON.stringify(dump, null, 2);
    }
    return json;
  }
  function diagnosticDump() {
    mainStatus = null;
    requestingStatus = true;
    try { window.dispatchEvent(new CustomEvent('tfc:status-request')); }
    finally { requestingStatus = false; }
    if (longtaskObserver) recordLongtasks(longtaskObserver.takeRecords());
    const capturedAt = new Date().toISOString();
    const turns = Array.from(document.querySelectorAll(TURN));
    const frames = Array.from(document.querySelectorAll('iframe'));
    const extraHosts = P.compileHosts(settings.extraPatterns);
    const missed = [];
    const overHidden = [];
    let missedCount = 0;
    let overHiddenCount = 0;
    let completeLoaded = 0;
    let completeHeld = 0;
    let pendingHeld = 0;
    const turnInfo = turns.map((turn) => {
      const state = turnState(turn);
      const items = toolItems(turn);
      const folded = { block: 0, step: 0, row: 0, waiting: 0 };
      for (const item of items) {
        const kind = item.getAttribute(MARK);
        if (kind in folded) folded[kind]++;
      }
      // Inspect all selector targets, including descendants, but never duplicate a wrapper.
      for (const item of turn.querySelectorAll(MARKED)) {
        const textLength = item.textContent.length;
        // Short tool labels are often rendered as markdown; only longer markdown is suspicious.
        const markdown = textLength > 80 && (item.matches(MARKDOWN) || !!item.querySelector(MARKDOWN));
        if (!markdown && textLength <= 300) continue;
        overHiddenCount++;
        if (overHidden.length < 5) overHidden.push({ reasons: [...(markdown ? ['markdown'] : []), ...(textLength > 300 ? ['long-text'] : [])], textLength, state, item: describe(item, 2) });
      }
      for (const evidence of turn.querySelectorAll(EVIDENCE)) {
        if (evidence.closest(MARKED) || (evidence.matches(ACTIVITY) && P.isThought(evidence.textContent))) continue;
        missedCount++;
        if (missed.length >= 10) continue;
        let item = evidence;
        while (item.parentElement && item.parentElement !== turn && item.parentElement.children.length < 2) item = item.parentElement;
        const chain = [];
        for (let ancestor = evidence; ancestor && chain.length < 10; ancestor = ancestor.parentElement) {
          chain.push(structure(ancestor));
          if (ancestor === turn) break;
        }
        const kind = evidenceKind(evidence);
        missed.push({ kind, evidence: evidenceText(evidence, kind), state, chain, item: describe(item, 3) });
      }
      const widgets = { total: 0, held: 0, loaded: 0 };
      for (const frame of turn.querySelectorAll('iframe')) {
        if (!frame.closest('[data-mcp-app-portal-target], [data-mcp-app-frame]') && !P.isWidgetSrc(frame.getAttribute('data-tfc-src') || frame.getAttribute('src'), extraHosts, document.baseURI)) continue;
        widgets.total++;
        if (frame.hasAttribute('data-tfc-src')) widgets.held++;
        // loaded means a real URL was assigned, not that the cross-origin load finished.
        else if (P.isWidgetSrc(frame.getAttribute('src'), extraHosts, document.baseURI)) widgets.loaded++;
      }
      if (state === 'complete') { completeLoaded += widgets.loaded; completeHeld += widgets.held; }
      else pendingHeld += widgets.held;
      const bar = bars.get(turn);
      const present = !!bar?.isConnected && turn.contains(bar);
      return { state, tools: items.length, folded, bar: present, barPositionOK: present ? bar.nextElementSibling === items[0] : null, open: turn.hasAttribute('data-tfc-open'), widgets, cspBadges: turn.querySelectorAll(CSP).length, activityHeaders: turn.querySelectorAll(ACTIVITY).length, commentary: turn.querySelectorAll(MARKDOWN).length, textLength: Math.max(0, turn.textContent.length - (present ? bar.textContent.length : 0)) };
    });
    const hosts = Object.create(null);
    for (const frame of frames) {
      const host = iframeHost(frame, true);
      if (host) hosts[host] = (hosts[host] || 0) + 1;
    }
    const stopSelectors = ['button[data-testid="stop-button"]', 'button[aria-label*="중지"]', 'button[aria-label*="Stop"]'];
    const stopMatches = stopSelectors.filter((selector) => document.querySelector(selector));
    let animations = null;
    try { animations = document.getAnimations().length; } catch (_) { /* unsupported */ }
    const heap = performance.memory;
    const memory = heap ? { usedJSHeapSizeMB: Number((heap.usedJSHeapSize / 1048576).toFixed(1)), totalJSHeapSizeMB: Number((heap.totalJSHeapSize / 1048576).toFixed(1)) } : null;
    const page = { elements: document.getElementsByTagName('*').length, iframes: { total: frames.length, held: frames.filter((frame) => frame.hasAttribute('data-tfc-src')).length, hosts }, stopButton: { present: stopMatches.length > 0, selectors: stopMatches }, ...bannerCounts(), memory, animations, cadencedShimmer: document.querySelectorAll('[class*="cadencedShimmer"]').length };
    const headers = Array.from(document.querySelectorAll(ACTIVITY)).filter((element) => P.isThought(element.textContent));
    const thoughtHeaders = { count: headers.length, items: headers.slice(0, 5).map((element) => {
      let visible = null;
      try { visible = element.checkVisibility?.() ?? null; } catch (_) { /* unsupported */ }
      return { state: turnState(element.closest(TURN)), visible };
    }) };
    const round = (value) => Number(value.toFixed(1));
    const metrics = perf.refresh;
    const perfInfo = { refresh: { count: metrics.count, lastMs: round(metrics.lastMs), averageMs: round(metrics.count ? metrics.totalMs / metrics.count : 0), maxMs: round(metrics.maxMs), lastAt: metrics.lastAt, turnsProcessed: metrics.turnsProcessed }, mutationCallbacks: perf.mutationCallbacks, longtask: perf.longtask && { count: perf.longtask.count, maxMs: round(perf.longtask.maxMs), recent: perf.longtask.recent.map((entry) => ({ at: entry.at, durationMs: round(entry.durationMs) })) } };
    const hints = [];
    if (missedCount) hints.push('접히지 않은 도구 흔적 ' + missedCount + '개(missed 참고)');
    if (overHiddenCount) hints.push('숨긴 항목 중 긴 텍스트/해설 포함 ' + overHiddenCount + '개 — 오탐 가능(overHidden 참고)');
    if (completeLoaded) hints.push('완료된 답변에서 로드된 위젯 ' + completeLoaded + '개');
    if (completeHeld) hints.push('완료된 답변의 위젯 보류 ' + completeHeld + '개');
    if (pendingHeld) hints.push('진행 중 답변의 위젯 보류 ' + pendingHeld + '개 — 정지 버튼 지연 원인 가능');
    if (page.stopButton.present) hints.push('정지 버튼 표시 중');
    if (page.banners.length) hints.push('오류/연결 배너 감지: ' + page.banners.map((banner) => banner.phrase).join(', '));
    if (perfInfo.longtask?.count) hints.push('50ms 이상 long task ' + perfInfo.longtask.count + '회, 최장 ' + perfInfo.longtask.maxMs + ' ms');
    if (!mainStatus?.settingsKnown) hints.push('설정 미수신(MAIN)');
    if (recentErrors.length) hints.push('확장 내부 오류 ' + recentErrors.length + '개(recentErrors 참고)');
    if (!hints.length) hints.push('이상 없음');
    const version = chrome.runtime.getManifest?.().version || null;
    // Preserve legacy top-level counts for existing diagnostic readers.
    return boundedJSON({
      summary: { version, capturedAt, chrome: Number(navigator.userAgent.match(/Chrome\/(\d+)/)?.[1]) || null, path: maskPath(location.pathname), hints },
      version, settings: { ...settings, extraPatterns: settings.extraPatterns.split(',').map((part) => part.trim().toLowerCase()).filter((part) => /^[a-z0-9.*-]{1,200}$/.test(part)).slice(0, 50).join(',') }, main: mainStatus, active, recentErrors: recentErrors.map((entry) => ({ ...entry })),
      turns: turnInfo, page, perf: perfInfo, missed, missedCount, overHidden, overHiddenCount, thoughtHeaders,
      iframes: { total: frames.length, deferred: page.iframes.held }, activityHeaders: document.querySelectorAll(ACTIVITY).length, cspBadges: document.querySelectorAll(CSP).length
    });
  }
  chrome.runtime.onMessage.addListener((message, _sender, respond) => {
    if (message?.type !== 'tfc:diagnostics') return;
    try { respond({ ok: true, json: diagnosticDump() }); }
    catch (error) { reportError(error); respond({ ok: false, error: String(error.message || error) }); }
  });
})();
