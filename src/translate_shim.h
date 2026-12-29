#ifndef CHROME_GREEN_SRC_TRANSLATE_SHIM_H_
#define CHROME_GREEN_SRC_TRANSLATE_SHIM_H_

// Injected before the JS below by httpserver.cc as CG_TRANSLATE_CONFIG.
// Implements google.translate.TranslateService for Chromium's translate.js.
inline const char* GetTranslateShimJs() {
  return R"CGJS(
(function () {
  // Chromium may inject element.js twice into the same page (main world and
  // isolated world / CSP retry). Two independent TranslateService instances
  // fighting over one DOM cause duplicate translatePage calls and restore()
  // reverting the translation. A DOM attribute is shared across JS worlds, so the
  // second injection exits before registering a service or signaling ready.
  const docEl = document.documentElement;
  if (docEl && docEl.getAttribute('data-cg-translate-shim') === '1') {
    const skipCfg = window.CG_TRANSLATE_CONFIG || {};
    const line = '[ChromeGreenTranslate] shim skipped: already injected';
    try { console.log(line); } catch (e) {}
    if (skipCfg.log_port) {
      try {
        const url = 'http://127.0.0.1:' + skipCfg.log_port +
          '/api/translate/log?msg=' + encodeURIComponent(line);
        const img = new Image();
        img.src = url;
        fetch(url, { mode: 'no-cors', keepalive: true }).catch(() => {});
      } catch (e) {}
    }
    return;
  }
  if (docEl) docEl.setAttribute('data-cg-translate-shim', '1');

  const state = {
    originals: new Map(), detected: '', signalSent: false, running: false
  };
  const originals = state.originals;
  let CFG = window.CG_TRANSLATE_CONFIG || {};
  let provider = CFG.provider || 'microsoft';

  // Chromium caches element.js after loading it, so the config baked into
  // CG_TRANSLATE_CONFIG goes stale on config-page edits. Refresh from the local
  // server before each translation; on CSP/network failure keep the last CFG.
  let configPending = null;
  const refreshConfig = async () => {
    if (!CFG.log_port || configPending) return configPending;
    configPending = (async () => {
      try {
        const res = await fetch(
          'http://127.0.0.1:' + CFG.log_port + '/api/translate/config',
          { cache: 'no-store' }
        );
        if (!res.ok) return;
        const fresh = await res.json();
        if (fresh && typeof fresh === 'object') {
          CFG = Object.assign({}, CFG, fresh);
          provider = CFG.provider || 'microsoft';
        }
      } catch (e) {}
    })();
    try { await configPending; } finally { configPending = null; }
  };

  // Diagnostic log: browser console + local config server file. Never throw
  // from logging — it must not break translation.
  const log = (msg) => {
    const line = '[ChromeGreenTranslate] ' + String(msg);
    try { console.log(line); } catch (e) {}
    if (!CFG.log_port) return;
    // Two independent GET beacons: an <img> (survives CSP connect-src) and a
    // no-cors fetch (survives CSP img-src). Whichever the page allows gets
    // through. Both are fire-and-forget.
    try {
      const url = 'http://127.0.0.1:' + CFG.log_port +
        '/api/translate/log?msg=' + encodeURIComponent(line);
      const img = new Image();
      img.src = url;
      fetch(url, { mode: 'no-cors', keepalive: true }).catch(() => {});
    } catch (e) {}
  };
  // Never log API keys: keep scheme + host + path only.
  const safeUrl = (u) => {
    try {
      const parsed = new URL(String(u), location.href);
      return parsed.protocol + '//' + parsed.host + parsed.pathname;
    } catch (e) {
      return '<invalid-url>';
    }
  };
  log('shim loaded: provider=' + provider + ' enabled=' + (CFG.enabled !== false) +
      ' cors_proxy=' + (CFG.use_cors_proxy ? '1' : '0') +
      ' cors_proxy_url=' + (CFG.cors_proxy_url ? safeUrl(CFG.cors_proxy_url) : '<empty>') +
      ' custom_url=' + (CFG.custom_url ? safeUrl(CFG.custom_url) : '<empty>') +
      ' api_key=' + (CFG.api_key ? 'set' : 'empty'));

  const langMap = {
    'zh-cn': 'zh-Hans',
    'zh': 'zh-Hans',
    'zh-hans': 'zh-Hans',
    'zh-tw': 'zh-Hant',
    'zh-hk': 'zh-Hant',
    'zh-mo': 'zh-Hant',
    'en-us': 'en',
    'en-gb': 'en',
    'pt-br': 'pt',
    'pt-pt': 'pt',
    'nb-no': 'nb',
    'nn-no': 'nb'
  };
  const normLang = (lang) => {
    if (!lang) return '';
    const s = String(lang);
    return langMap[s.toLowerCase()] || s;
  };

  const langDisplay = (code) => {
    const names = {
      'zh-Hans': 'Simplified Chinese (zh-CN)',
      'zh-Hant': 'Traditional Chinese (zh-TW)',
      'en': 'English', 'ja': 'Japanese', 'ko': 'Korean',
      'fr': 'French', 'de': 'German', 'es': 'Spanish',
      'ru': 'Russian', 'pt': 'Portuguese', 'it': 'Italian',
      'vi': 'Vietnamese', 'th': 'Thai', 'id': 'Indonesian'
    };
    return names[code] || code || 'Simplified Chinese (zh-CN)';
  };

  const myMemoryLang = (code) => {
    if (code === 'zh-Hans') return 'zh-CN';
    if (code === 'zh-Hant') return 'zh-TW';
    return code || 'zh-CN';
  };

  const proxyUrl = (url) => {
    if (!CFG.use_cors_proxy || !CFG.cors_proxy_url) return url;
    return String(CFG.cors_proxy_url)
      .replace('{rawurl}', url)
      .replace('{url}', encodeURIComponent(url));
  };

  const fetchJson = async (url, options, timeoutMs) => {
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), timeoutMs || 30000);
    try {
      log('fetch start: ' + safeUrl(url) + ' method=' + ((options && options.method) || 'GET'));
      const res = await fetch(url, Object.assign({ signal: controller.signal }, options));
      if (!res.ok) throw new Error('HTTP ' + res.status);
      const data = await res.json();
      const serialized = typeof data === 'string' ? data : JSON.stringify(data);
      log('fetch ok: ' + safeUrl(url) + ' bytes=' + serialized.length +
        (CFG.log_text ? ' json=' + serialized.slice(0, 200) : ''));
      return data;
    } catch (error) {
      log('fetch FAILED: ' + safeUrl(url) + ' error=' + (error && error.message ? error.message : String(error)));
      throw error;
    } finally {
      clearTimeout(timer);
    }
  };

  const serviceText = (data, fromArray) => {
    if (!fromArray || !data || !data.map) return { texts: [], detected: '' };
    return {
      texts: data.map((x) => (x.translations && x.translations[0] && x.translations[0].text) || ''),
      detected: (data[0] && data[0].detectedLanguage && data[0].detectedLanguage.language) || ''
    };
  };

  const msTranslate = async (texts, from, to) => {
    const q = new URLSearchParams();
    q.append('to', to);
    q.append('isEnterpriseClient', 'false');
    if (from && from !== 'auto') q.append('from', from);
    const data = await fetchJson(
      'https://edge.microsoft.com/translate/translatetext?' + q.toString(),
      {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(texts)
      },
      30000
    );
    return serviceText(data, true);
  };

  const getByPath = (obj, path) => {
    if (!path) return obj;
    return String(path).split('.').reduce(
      (o, key) => (o == null ? undefined : o[key]),
      obj
    );
  };

  const customTranslate = async (texts, from, to) => {
    const headers = {};
    String(CFG.custom_headers || '').split(/\r?\n/).forEach((line) => {
      const i = line.indexOf(':');
      if (i > 0) headers[line.slice(0, i).trim()] = line.slice(i + 1).trim();
    });
    const esc = (v) => JSON.stringify(String(v || '')).slice(1, -1);
    const urlEsc = (v) => encodeURIComponent(String(v || ''));
    const template = CFG.custom_body || '{"text":"{text}"}';
    const out = [];
    for (const text of texts) {
      const url = String(CFG.custom_url || '')
        .replace(/\{text\}/g, urlEsc(text))
        .replace(/\{from\}/g, urlEsc(from))
        .replace(/\{to\}/g, urlEsc(to));
      const body = String(template)
        .replace(/\{text\}/g, esc(text))
        .replace(/\{from\}/g, esc(from))
        .replace(/\{to\}/g, esc(to));
      const options = { method: CFG.custom_method || 'POST', headers: headers };
      if (options.method.toUpperCase() !== 'GET') options.body = body;
      const data = await fetchJson(proxyUrl(url), options, 30000);
      const value = getByPath(data, CFG.custom_result_path);
      out.push(value == null ? '' : String(value));
    }
    return { texts: out, detected: '' };
  };

  const aiTranslate = async (texts, from, to) => {
    const single = texts.length === 1;
    const instruction = single
      ? 'Translate the following text into ' + to + '. Output only the translated text.'
      : 'Translate each numbered line into ' + to +
        '. Return ONLY a JSON array of translated strings in the same order.';
    const userText = single
      ? texts[0]
      : 'Return a JSON array of ' + texts.length + ' strings.\n\n' +
        texts.map((t, i) => (i + 1) + '. ' + t).join('\n');
    const body = {
      model: CFG.ai_model || 'gpt-4o-mini',
      messages: [
        { role: 'system', content: 'You are a translator. Preserve formatting. No explanations.' },
        { role: 'user', content: instruction + '\n\n' + userText }
      ],
      temperature: 0
    };
    const headers = { 'Content-Type': 'application/json' };
    if (CFG.api_key) headers['Authorization'] = 'Bearer ' + CFG.api_key;
    const data = await fetchJson(
      proxyUrl(CFG.ai_url || 'https://api.openai.com/v1/chat/completions'),
      { method: 'POST', headers: headers, body: JSON.stringify(body) },
      60000
    );
    const choice = (data.choices || [])[0] || {};
    const content = String((choice.message && choice.message.content) || '').trim();
    const cleaned = content.replace(/^```(?:json)?\s*/i, '').replace(/\s*```$/, '');
    if (single) {
      let text = cleaned;
      if (cleaned.startsWith('[')) {
        try {
          const arr = JSON.parse(cleaned);
          if (Array.isArray(arr) && typeof arr[0] === 'string') text = arr[0];
        } catch (e) {}
      }
      return { texts: [text.replace(/^\s*\d+[.)]\s*/, '')], detected: '' };
    }
    let parsed;
    try {
      parsed = JSON.parse(cleaned);
    } catch (e) {
      parsed = cleaned.split('\n');
    }
    const list = Array.isArray(parsed) ? parsed : [];
    return {
      texts: texts.map((_, i) => String(list[i] == null ? '' : list[i]).replace(/^\s*\d+[.)]\s*/, '')),
      detected: ''
    };
  };

  // Batch translation with numbered JSON IDs: one HTTP request per batch
  // instead of one per node.
  const bilibiliTranslate = async (texts, from, to) => {
    const instruction = 'Translate each numbered item into ' + langDisplay(to) +
      '. Preserve line breaks. Return ONLY a JSON object mapping each original ' +
      'string ID to its translated string.';
    const payload = {};
    texts.forEach((text, i) => { payload[String(i + 1)] = text; });
    const data = await fetchJson(
      'https://index-translate.bilibili.com/v1/responses',
      {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({
          model: 'Index-Translate-35B-A3B',
          input: [
            { role: 'system', content: instruction },
            { role: 'user', content: JSON.stringify(payload) }
          ],
          text: { format: { type: 'json_object' } },
          store: false
        })
      },
      45000
    );
    if (data.status && data.status !== 'completed') {
      throw new Error('incomplete response');
    }
    const raw = getByPath(data, 'output.0.content.0.text');
    if (raw == null) throw new Error('empty response');
    let parsed = null;
    try {
      const cleaned = String(raw).replace(/^```(?:json)?\s*/i, '').replace(/\s*```$/, '');
      parsed = JSON.parse(cleaned);
    } catch (e) {}
    if (!parsed || typeof parsed !== 'object') {
      // Single-item fallback: some responses return the plain translated text.
      if (texts.length === 1) return { texts: [String(raw)], detected: '' };
      throw new Error('invalid json response');
    }
    const out = texts.map((_, i) => {
      const value = parsed[String(i + 1)];
      return value == null ? '' : String(value);
    });
    if (out.every((t) => !t)) throw new Error('empty response');
    return { texts: out, detected: '' };
  };

  const myMemoryTranslate = async (texts, from, to) => {
    const out = [];
    for (const text of texts) {
      if (new TextEncoder().encode(text).length > 500) {
        out.push('');  // Let the next provider handle oversized items.
        continue;
      }
      const q = new URLSearchParams();
      q.append('q', text);
      q.append('langpair', 'autodetect|' + myMemoryLang(to));
      const data = await fetchJson(
        'https://api.mymemory.translated.net/get?' + q.toString(),
        undefined, 30000
      );
      if (data.responseStatus !== 200 || data.quotaFinished) {
        throw new Error('quota_or_status');  // Global limit: stop the whole batch.
      }
      const value = data.responseData && data.responseData.translatedText;
      out.push(!value || value === text ? '' : String(value));
    }
    if (out.every((t) => !t)) throw new Error('all items failed');
    return { texts: out, detected: '' };
  };

  const callProvider = (p, texts, from, to) => {
    if (p === 'custom') return customTranslate(texts, from, to);
    if (p === 'ai') return aiTranslate(texts, from, to);
    if (p === 'bilibili') return bilibiliTranslate(texts, from, to);
    if (p === 'mymemory') return myMemoryTranslate(texts, from, to);
    return msTranslate(texts, from, to);
  };

  const providerChain = () => {
    const list = [provider];
    if (CFG.fallback === true) {
      for (const p of ['bilibili', 'mymemory', 'microsoft']) {
        if (!list.includes(p)) list.push(p);
      }
    }
    return list;
  };

  // Per-item fallback across the provider chain: a failed item (or provider)
  // only retries that item on the next provider, instead of discarding the
  // whole batch and restarting from the beginning.
  const translateBatch = async (texts, from, to) => {
    const tried = [];
    const results = new Array(texts.length).fill('');
    let pending = texts.map((_, i) => i);
    let detected = '';
    for (const p of providerChain()) {
      if (!pending.length) break;
      const subset = pending.map((i) => texts[i]);
      try {
        const result = await callProvider(p, subset, from, to);
        const got = result && result.texts ? result.texts : [];
        const next = [];
        let filled = 0;
        for (let k = 0; k < pending.length; ++k) {
          const value = got[k];
          if (value && String(value).trim()) {
            results[pending[k]] = String(value);
            ++filled;
          } else {
            next.push(pending[k]);
          }
        }
        if (filled && result.detected && !detected) detected = result.detected;
        tried.push(p + (filled ? ':' + filled + '/' + subset.length : ':empty'));
        if (filled) {
          if (tried.length > 1) {
            log('fallback succeeded: ' + p + ' after ' + tried.slice(0, -1).join(', '));
          } else if (next.length) {
            log('partial result: ' + p + ' pending=' + next.length);
          }
        }
        pending = next;
      } catch (error) {
        const reason = error && error.message ? error.message : String(error);
        tried.push(p + ':' + reason);
        log('provider FAILED: ' + p + ' error=' + reason);
      }
    }
    if (pending.length) {
      throw new Error('all providers failed: ' + tried.join(' | '));
    }
    return { texts: results, detected: detected };
  };

  const batchByChars = (items, maxChars, maxItems) => {
    const batches = [];
    let current = [];
    let total = 0;
    for (const item of items) {
      if (current.length && (total + item.length > maxChars || current.length >= maxItems)) {
        batches.push(current);
        current = [];
        total = 0;
      }
      current.push(item);
      total += item.length;
    }
    if (current.length) batches.push(current);
    return batches;
  };

  const skipTags = {
    SCRIPT: 1, STYLE: 1, NOSCRIPT: 1, TEXTAREA: 1, CODE: 1, PRE: 1,
    SVG: 1, IFRAME: 1, SELECT: 1, OPTION: 1, BUTTON: 1
  };
  const skipSelector = '[translate="no"],.notranslate,[contenteditable="true"],' +
    'script,style,noscript,textarea,code,pre,svg';
  const collectTextNodes = () => {
    const root = document.body || document.documentElement;
    if (!root) return [];
    const nodes = [];
    const walker = document.createTreeWalker(root, NodeFilter.SHOW_TEXT, {
      acceptNode: (node) => {
        const text = node.nodeValue || '';
        if (text.trim().length < 2) return NodeFilter.FILTER_REJECT;
        const parent = node.parentElement;
        if (!parent || skipTags[parent.tagName]) return NodeFilter.FILTER_REJECT;
        if (parent.closest(skipSelector)) return NodeFilter.FILTER_REJECT;
        return NodeFilter.FILTER_ACCEPT;
      }
    });
    let node;
    while ((node = walker.nextNode()) && nodes.length < 1200) nodes.push(node);
    return nodes;
  };

  const runTranslate = async (sourceLang, targetLang, onProgress) => {
    if (state.running) {
      log('translatePage skipped: already running');
      onProgress(100, true, 0);
      return;
    }
    state.running = true;
    try {
      await refreshConfig();
      const from = normLang(sourceLang);
      const to = normLang(targetLang);
      const nodes = collectTextNodes();
      log('translatePage called: from=' + (from || '<auto>') + ' to=' + to +
          ' textNodes=' + nodes.length + ' primary=' + provider);
      if (!nodes.length) {
        log('ERROR: no text nodes collected');
        onProgress(100, true, 1);
        return;
      }
      const texts = nodes.map((n) => n.nodeValue);
      const batches = provider === 'custom'
        ? texts.map((t) => [t])
        : provider === 'ai'
          ? batchByChars(texts, 6000, 12)
          : (provider === 'bilibili' || provider === 'mymemory')
            ? batchByChars(texts, 6000, 16)
            : batchByChars(texts, 45000, 90);
      let offset = 0;
      for (const batch of batches) {
        const result = await translateBatch(batch, from, to);
        for (let i = 0; i < batch.length; ++i) {
          const node = nodes[offset + i];
          if (!originals.has(node)) originals.set(node, node.nodeValue);
          node.nodeValue = result.texts[i] || batch[i];
        }
        if (result.detected) state.detected = result.detected;
        offset += batch.length;
        onProgress(Math.floor(offset * 100 / nodes.length), false, 0);
      }
      log('translate complete: ' + offset + '/' + nodes.length + ' nodes');
      onProgress(100, true, 0);
    } catch (error) {
      log('ERROR translate failed: ' + (error && error.message ? error.message : String(error)));
      console.error('ChromeGreen translate:', error);
      onProgress(100, true, 1);
    } finally {
      state.running = false;
    }
  };

  const restore = () => {
    log('restore called: ' + originals.size + ' nodes');
    originals.forEach((text, node) => { node.nodeValue = text; });
    originals.clear();
  };

  const service = {
    isAvailable: () => true,
    getDetectedLanguage: () => state.detected || 'und',
    translatePage: (sourceLang, targetLang, onProgress) => {
      runTranslate(sourceLang, targetLang, onProgress);
    },
    restore: restore
  };

  window.google = window.google || {};
  window.google.translate = window.google.translate || {};
  window.google.translate.TranslateService = () => service;
  log('TranslateService registered, waiting for cr.googleTranslate');

  // translate.js defines cr.googleTranslate before this script runs; poll
  // briefly as a safety net in case a Chrome build changes the ordering.
  const notifyLoaded = () => {
    if (state.signalSent) return true;
    const ready = window.cr && window.cr.googleTranslate &&
      typeof window.cr.googleTranslate.onTranslateElementLoad === 'function';
    if (!ready) return false;
    state.signalSent = true;
    log('cr.googleTranslate ready -> onTranslateElementLoad()');
    try {
      window.cr.googleTranslate.onTranslateElementLoad();
    } catch (error) {
      log('onTranslateElementLoad threw: ' + (error && error.message ? error.message : String(error)));
    }
    return true;
  };
  if (!notifyLoaded()) {
    let tries = 0;
    const waitForCr = () => {
      if (notifyLoaded()) return;
      if (++tries >= 50) {
        log('ERROR: cr.googleTranslate never appeared after 500ms');
        return;
      }
      setTimeout(waitForCr, 10);
    };
    setTimeout(waitForCr, 0);
  }
})();
)CGJS";
}

#endif  // CHROME_GREEN_SRC_TRANSLATE_SHIM_H_
