/*
 * Runs in MAIN at document_start. Never intercepts fetch/XHR or tool execution.
 *
 * Widget deferral, v0.4: an MCP app iframe's URL is held back for one tick, then
 *  - loaded normally if the iframe is NOT inside a completed turn (the answer in
 *    progress needs its widgets: ChatGPT waits for them before finishing the turn),
 *  - kept unloaded (no src at all, so no navigation) if it sits in a completed turn.
 */
(() => {
  'use strict';
  const COMPLETE_TURN = '[data-talvt-turn-state="complete"]';
  let settingsKnown = false;
  let failedOpen = false;
  let releasedCount = 0;
  let deferWidgets = false;
  let extraHosts = [];
  let sequence = 0;
  const held = new Map(); // id -> { ref: WeakRef<iframe>, src, tries }
  const released = new WeakSet(); // frames we already let load; later React writes pass through
  const srcDescriptor = Object.getOwnPropertyDescriptor(HTMLIFrameElement.prototype, 'src');
  const nativeSetAttribute = Element.prototype.setAttribute;
  if (!srcDescriptor || !srcDescriptor.set) return;

  function compileHosts(value) {
    return String(value || '').split(',').map((part) => part.trim().toLowerCase()).filter((part) => /^[a-z0-9.*-]{1,200}$/.test(part)).slice(0, 50).map((part) => new RegExp('^' + part.split('*').map((piece) => piece.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')).join('.*') + '$', 'i'));
  }
  function isWidgetSrc(value) {
    try {
      const url = new URL(value, document.baseURI);
      const host = url.hostname.toLowerCase();
      return /^https?:$/.test(url.protocol) && host !== 'chatgpt.com' && host !== 'chat.openai.com' && host !== 'cdn.platform.openai.com' && (host.includes('oaiusercontent') || host.includes('sandbox') || extraHosts.some((pattern) => pattern.test(host)));
    } catch (_) { return false; }
  }
  function release(id, entry) {
    held.delete(id);
    const frame = entry.ref.deref();
    if (!frame) return;
    if (!released.has(frame)) releasedCount++;
    released.add(frame);
    frame.removeAttribute('data-tfc-src');
    srcDescriptor.set.call(frame, entry.src);
  }
  let timer = 0;
  function decideSoon() {
    if (!timer) timer = setTimeout(decide, 0);
  }
  function decide() {
    timer = 0;
    if (!settingsKnown && !failedOpen) return; // decided once settings arrive (or fail open)
    for (const [id, entry] of held) {
      const frame = entry.ref.deref();
      if (!frame) { held.delete(id); continue; }
      if (!deferWidgets) { release(id, entry); continue; }
      if (frame.isConnected) {
        if (!frame.closest(COMPLETE_TURN)) release(id, entry);
        // else: stays unloaded inside a completed answer
      } else if (++entry.tries > 20) release(id, entry); // never attached: do not hold forever
      else decideSoon();
    }
  }
  function hold(frame, value) {
    if (!frame.dataset.tfcId) frame.dataset.tfcId = 'tfc-frame-' + (++sequence);
    frame.dataset.tfcSrc = value;
    held.set(frame.dataset.tfcId, { ref: new WeakRef(frame), src: value, tries: 0 });
    decideSoon();
  }
  function intercept(frame, value) {
    if (released.has(frame) || typeof value !== 'string' || !isWidgetSrc(value)) return false;
    hold(frame, value);
    return true;
  }
  try {
    Object.defineProperty(HTMLIFrameElement.prototype, 'src', {
      ...srcDescriptor,
      set(value) {
        try { if (intercept(this, value)) return; } catch (_) { /* fall through to native */ }
        return srcDescriptor.set.call(this, value);
      }
    });
    Element.prototype.setAttribute = function (name, value) {
      try {
        if (this instanceof HTMLIFrameElement && typeof name === 'string' && name.toLowerCase() === 'src' && intercept(this, value)) return;
      } catch (_) { /* fall through to native */ }
      return nativeSetAttribute.apply(this, arguments);
    };
    window.addEventListener('tfc:settings', (event) => {
      try {
        const settings = typeof event.detail === 'string' ? JSON.parse(event.detail) : event.detail;
        if (!settings || typeof settings !== 'object') return;
        settingsKnown = true;
        deferWidgets = settings.deferWidgets === true;
        extraHosts = compileHosts(settings.extraPatterns);
        decide();
      } catch (_) { /* bad bridge messages must not affect the page */ }
    });
    // Manual load of one held widget (by data-tfc-id).
    window.addEventListener('tfc:load', (event) => {
      try {
        const id = event.detail;
        const entry = typeof id === 'string' && held.get(id);
        if (entry) release(id, entry);
      } catch (_) { /* ignore */ }
    });
    // A synchronous, string-only bridge: isolated worlds cannot exchange detail objects.
    window.addEventListener('tfc:status-request', () => {
      try {
        let connected = 0;
        let disconnected = 0;
        const hosts = Object.create(null);
        for (const [id, entry] of held) {
          const frame = entry.ref.deref();
          if (!frame) { held.delete(id); continue; }
          if (frame.isConnected) connected++; else disconnected++;
          try {
            const host = new URL(entry.src, document.baseURI).hostname.toLowerCase();
            if (host) hosts[host] = (hosts[host] || 0) + 1;
          } catch (_) { /* no URLs in diagnostics */ }
        }
        window.dispatchEvent(new CustomEvent('tfc:status', { detail: JSON.stringify({
          settingsKnown, deferWidgets, held: connected + disconnected,
          released: releasedCount, connected, disconnected, hosts
        }) }));
      } catch (_) { /* diagnostics must not affect the page */ }
    });
    // Fail open without claiming that settings were received.
    setTimeout(() => { if (!settingsKnown) { failedOpen = true; deferWidgets = false; decide(); } }, 3000);
    window.dispatchEvent(new CustomEvent('tfc:ready'));
  } catch (_) {
    try {
      Object.defineProperty(HTMLIFrameElement.prototype, 'src', srcDescriptor);
      Element.prototype.setAttribute = nativeSetAttribute;
    } catch (_) { /* leave the page alone */ }
  }
})();
