/* Pure helpers: shared by the isolated script and Node tests. */
(function (root) {
  'use strict';
  const PATTERNS = Object.freeze({
    // Korean endings cannot use \\b (Korean letters are not JS word characters).
    status: [
      /^(?:.{0,40}\s)?(?:여는 중|열림|열기)(?:[.!…]|\s)*$/u,
      /^(?:(?:Opening|Opened|opened)\b(?:\s+.{1,40})?|.{1,40}\s+(?:Opening|Opened|opened)\b)(?:[.!…]|\s)*$/u,
      /(?:여는 중|열림)$/u
    ],
    badge: [/^CSP\s*(?:꺼짐|켜짐|off|on)$/i],
    waiting: [/^Waiting for a tool result\.?$/i],
    busy: [/(?:여는 중|Opening\b|Waiting for a tool result)/i],
    thought: [/(\d+\s*[hms]\s*)+\s*동안\s*(처리|생각)함|^(Thought|Worked|Reasoned) for |^생각\s*중|^Thinking/i]
  });
  const DEFAULTS = Object.freeze({ enabled: true, deferWidgets: true, autoLoadOnExpand: false, stopShimmer: true, contentVisibility: true, extraPatterns: '' });
  const normalize = (text) => typeof text === 'string' ? text.replace(/\s+/g, ' ').trim() : '';
  function shortText(text) {
    return typeof text === 'string' && text.length < 80 ? normalize(text) : '';
  }
  function matches(list, text) { return list.some((pattern) => pattern.test(text)); }
  function statusText(text) {
    return shortText(text).replace(/\s*CSP\s*(?:꺼짐|켜짐|off|on)\s*$/i, '').trim();
  }
  function isStatus(text, hasBadge, hasAppIcon) {
    const value = statusText(text);
    return !!value && !!(hasBadge || hasAppIcon) && matches(PATTERNS.status, value);
  }
  function isBadge(text) { const value = shortText(text); return !!value && matches(PATTERNS.badge, value); }
  function isWaiting(text) { const value = shortText(text); return !!value && matches(PATTERNS.waiting, value); }
  function isBusy(text) { const value = shortText(text); return !!value && matches(PATTERNS.busy, value); }
  function isThought(text) { const value = shortText(text); return !!value && matches(PATTERNS.thought, value); }
  function normalizeSettings(value) {
    const source = value && typeof value === 'object' ? value : {};
    return {
      enabled: typeof source.enabled === 'boolean' ? source.enabled : DEFAULTS.enabled,
      deferWidgets: typeof source.deferWidgets === 'boolean' ? source.deferWidgets : DEFAULTS.deferWidgets,
      autoLoadOnExpand: typeof source.autoLoadOnExpand === 'boolean' ? source.autoLoadOnExpand : DEFAULTS.autoLoadOnExpand,
      stopShimmer: typeof source.stopShimmer === 'boolean' ? source.stopShimmer : DEFAULTS.stopShimmer,
      contentVisibility: typeof source.contentVisibility === 'boolean' ? source.contentVisibility : DEFAULTS.contentVisibility,
      extraPatterns: typeof source.extraPatterns === 'string' ? source.extraPatterns.slice(0, 10000) : ''
    };
  }
  // Comma-separated host globs, NOT arbitrary regexes or URL/path patterns.
  function compileHosts(value) {
    return String(value || '').split(',').map((part) => part.trim().toLowerCase()).filter((part) => /^[a-z0-9.*-]{1,200}$/.test(part)).slice(0, 50).map((part) => new RegExp('^' + part.split('*').map((piece) => piece.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')).join('.*') + '$', 'i'));
  }
  function isWidgetSrc(value, extraHosts = [], base = 'https://chatgpt.com/') {
    try {
      const url = new URL(value, base);
      if (!/^https?:$/.test(url.protocol)) return false;
      const host = url.hostname.toLowerCase();
      if (host === 'chatgpt.com' || host === 'chat.openai.com' || host === 'cdn.platform.openai.com') return false;
      return host.includes('oaiusercontent') || host.includes('sandbox') || extraHosts.some((pattern) => pattern.test(host));
    } catch (_) { return false; }
  }
  const api = Object.freeze({ PATTERNS, DEFAULTS, normalize, shortText, statusText, isStatus, isBadge, isWaiting, isBusy, isThought, normalizeSettings, compileHosts, isWidgetSrc });
  root.__tfc = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(globalThis);
