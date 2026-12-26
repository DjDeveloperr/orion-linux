#include "autofill_scripts.h"

namespace orion::gtk {

std::string
get_autofill_script()
{
    return R"(
// autofill-user-script.js
(() => {
  if (window.__autofill_installed) return;
  window.__autofill_installed = true;

  function isVisible(el) {
    if (!el || !el.isConnected) return false;
    const style = window.getComputedStyle(el);
    if (!style || style.display === 'none' || style.visibility === 'hidden' || parseFloat(style.opacity || '1') <= 0.01) {
      return false;
    }
    const rect = el.getBoundingClientRect();
    return rect.width > 1 && rect.height > 1;
  }

  // Collect enclosing Shadow DOM hosts (e.g. Reddit <faceplate-text-input name="username">)
  function getShadowHosts(el) {
    const hosts = [];
    let root = el && typeof el.getRootNode === 'function' ? el.getRootNode() : null;
    let depth = 0;
    while (root && root.host && depth++ < 8) {
      hosts.push(root.host);
      root = typeof root.host.getRootNode === 'function' ? root.host.getRootNode() : null;
    }
    return hosts;
  }

  function getCombinedFieldText(el) {
    if (!el) return '';
    const parts = [
      el.name || '',
      el.id || '',
      el.placeholder || '',
      el.getAttribute('aria-label') || '',
      el.getAttribute('autocomplete') || '',
      el.getAttribute('data-testid') || '',
      ...getLabelsForInput(el),
    ];
    for (const host of getShadowHosts(el)) {
      parts.push(
        host.getAttribute('name') || '',
        host.id || '',
        host.getAttribute('label') || '',
        host.getAttribute('placeholder') || '',
        host.getAttribute('aria-label') || '',
        host.getAttribute('autocomplete') || '',
        host.getAttribute('data-testid') || ''
      );
    }
    return parts.join(' ').toLowerCase();
  }

  function getAutocompleteValue(el) {
    if (!el) return '';
    const direct = (el.getAttribute('autocomplete') || el.autocomplete || '').toLowerCase();
    if (direct && direct !== 'off') return direct;
    for (const host of getShadowHosts(el)) {
      const hac = (host.getAttribute('autocomplete') || '').toLowerCase();
      if (hac && hac !== 'off') return hac;
    }
    return direct;
  }

  function triggerEvents(el) {
    try {
      const proto = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value');
      if (proto && proto.set) {
        proto.set.call(el, el.value);
      }

      // composed: true is essential for Web Components (e.g. Reddit <faceplate-text-input>)
      // so the input/change events cross the shadow root boundary to parent form components.
      const evInput = new Event('input', { bubbles: true, composed: true, cancelable: true });
      const evChange = new Event('change', { bubbles: true, composed: true, cancelable: true });
      el.dispatchEvent(evInput);
      el.dispatchEvent(evChange);

      // Also sync form-associated custom element host .value if present
      const hosts = getShadowHosts(el);
      if (hosts.length > 0) {
        const host = hosts[0];
        try {
          if ('value' in host && host.value !== el.value) {
            host.value = el.value;
          }
          host.dispatchEvent(new Event('input', { bubbles: true, composed: true, cancelable: true }));
          host.dispatchEvent(new Event('change', { bubbles: true, composed: true, cancelable: true }));
        } catch (he) {}
      }
    } catch (e) {
      console.warn('autofill: triggerEvents error', e);
    }
  }

  // Recursively walk document AND nested open Shadow DOM roots (arbitrary depth)
  function *deepQuerySelectors(root, selector, seen = new Set()) {
    if (!root || seen.has(root)) return;
    seen.add(root);

    let nodes = [];
    try {
      nodes = root.querySelectorAll(selector);
    } catch (e) {}
    for (const n of nodes) yield n;

    let allEls = [];
    try {
      allEls = root.querySelectorAll('*');
    } catch (e) {}
    for (const el of allEls) {
      if (el.shadowRoot) {
        yield* deepQuerySelectors(el.shadowRoot, selector, seen);
      }
    }
  }

  function findPasswordField() {
    for (const p of deepQuerySelectors(document, 'input[type="password"]')) {
      if (p && !p.disabled && !p.readOnly && isVisible(p)) return p;
    }
    for (const el of deepQuerySelectors(document, 'input')) {
      if (!el || el.disabled || el.readOnly || !isVisible(el)) continue;
      const ac = getAutocompleteValue(el);
      if (ac.includes('current-password') || ac.includes('new-password')) return el;
      const combined = getCombinedFieldText(el);
      if (/\b(pass|pwd|password)\b/.test(combined) && (el.type === 'password' || el.type === 'text')) {
        return el;
      }
    }
    return null;
  }

  function getLabelsForInput(input) {
    if (!input) return [];
    const out = [];
    if (input.labels && input.labels.length) {
      for (const l of input.labels) {
        const t = (l.textContent || '').trim();
        if (t) out.push(t);
      }
    }
    const id = input.id;
    if (id) {
      const root = typeof input.getRootNode === 'function' ? input.getRootNode() : document;
      try {
        const lab = root.querySelector(`label[for="${CSS.escape(id)}"]`);
        if (lab && lab.textContent) out.push(lab.textContent.trim());
      } catch (e) {}
    }
    return out;
  }

  function matchUsernameCandidates() {
    // 1. Prefer the exact username input the user just focused (if still connected & visible)
    if (window.__orionLastFocusedUsernameInput && isVisible(window.__orionLastFocusedUsernameInput)) {
      return window.__orionLastFocusedUsernameInput;
    }

    // 2. Autocomplete attribute on input or its Shadow host
    for (const el of deepQuerySelectors(document, 'input')) {
      if (el.disabled || el.readOnly || !isVisible(el)) continue;
      const t = (el.type || 'text').toLowerCase();
      if (t !== 'text' && t !== 'email' && t !== 'tel') continue;
      const ac = getAutocompleteValue(el);
      if (/\b(username|email)\b/.test(ac)) return el;
    }

    // 3. Explicit type=email
    for (const el of deepQuerySelectors(document, 'input[type="email"]')) {
      if (!el.disabled && !el.readOnly && isVisible(el)) return el;
    }

    // 4. Heuristics across input + Shadow host attributes
    const userHints = ['username', 'user', 'login', 'email', 'account', 'uname', 'identifier'];
    const inputs = [];
    for (const el of deepQuerySelectors(document, 'input')) {
      if (el.disabled || el.readOnly || !isVisible(el)) continue;
      const t = (el.type || 'text').toLowerCase();
      if (t !== 'text' && t !== 'email') continue;
      const combined = getCombinedFieldText(el);
      let score = 0;
      for (const hint of userHints) {
        if (combined.includes(hint)) score += (hint === 'username' || hint === 'email' ? 3 : 1);
      }
      if (score > 0) inputs.push({ el, score });
    }

    if (inputs.length) {
      inputs.sort((a, b) => b.score - a.score);
      return inputs[0].el;
    }

    return null;
  }

  function findBestUsernameForPassword(passEl) {
    if (!passEl) return matchUsernameCandidates();

    if (window.__orionLastFocusedUsernameInput &&
        window.__orionLastFocusedUsernameInput !== passEl &&
        isVisible(window.__orionLastFocusedUsernameInput)) {
      return window.__orionLastFocusedUsernameInput;
    }

    // Search within enclosing form (including Shadow DOM inputs inside custom form controls)
    const form = passEl.form || getShadowHosts(passEl).find(h => h.closest && h.closest('form'))?.closest('form');
    if (form) {
      const candidates = [];
      for (const el of deepQuerySelectors(form, 'input')) {
        if (el === passEl) continue;
        const t = (el.type || 'text').toLowerCase();
        if (['hidden', 'password', 'submit', 'button', 'image', 'file', 'checkbox', 'radio'].includes(t)) continue;
        if (el.disabled || el.readOnly || !isVisible(el)) continue;
        candidates.push(el);
      }
      for (const c of candidates) {
        if (/\b(username|email)\b/.test(getAutocompleteValue(c))) return c;
      }
      if (candidates.length) {
        const scored = candidates.map(el => {
          const combined = getCombinedFieldText(el);
          const score = (combined.match(/username|user|email|login|account|identifier|uname/g) || []).length;
          return { el, score };
        }).sort((a, b) => b.score - a.score);
        if (scored[0].score > 0) return scored[0].el;
        return candidates.find(el => el.type === 'email') || candidates.find(el => el.type === 'text') || candidates[0];
      }
    }

    const byHeuristics = matchUsernameCandidates();
    if (byHeuristics && byHeuristics !== passEl) return byHeuristics;

    // Fallback: nearest visible text/email input before passEl across Shadow DOM
    const allInputs = Array.from(deepQuerySelectors(document, 'input')).filter(i => {
      if (i.disabled || i.readOnly || !isVisible(i)) return false;
      const t = (i.type || 'text').toLowerCase();
      return i === passEl || t === 'text' || t === 'email';
    });
    const passIndex = allInputs.indexOf(passEl);
    if (passIndex > 0) return allInputs[passIndex - 1];

    return null;
  }

  function setValueAndNotify(el, value) {
    if (!el) return;
    try {
      el.focus();
      const proto = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value');
      if (proto && proto.set) {
        proto.set.call(el, value);
      } else {
        el.value = value;
      }
      triggerEvents(el);
      el.blur();
    } catch (e) {
      try {
        if (el.isContentEditable) {
          el.textContent = value;
          triggerEvents(el);
        }
      } catch (ee) { console.warn('autofill setValue failed', ee); }
    }
  }

  // Primary fill routine (supports single-step, multi-step username-first, and nested Shadow DOM)
  async function autofillWith(username, password, options = {}) {
    const { autoSubmit = false, maxRetries = 4, skipUsername = false, retryDelay = 200 } = options;
    let attempts = 0;

    while (attempts++ < maxRetries) {
      const passEl = findPasswordField();
      const userEl = passEl ? findBestUsernameForPassword(passEl) : matchUsernameCandidates();

      if (!passEl && (!userEl || skipUsername)) {
        await new Promise(r => setTimeout(r, retryDelay));
        continue;
      }

      if (userEl && !skipUsername && username) {
        setValueAndNotify(userEl, username);
        try { userEl.dataset.autofilled = '1'; } catch (e) {}
      }

      if (passEl && password) {
        setValueAndNotify(passEl, password);
        try { passEl.dataset.autofilled = '1'; } catch (e) {}
      }

      if (autoSubmit && passEl) {
        try {
          const form = passEl.form || getShadowHosts(passEl).find(h => h.closest && h.closest('form'))?.closest('form');
          if (form) {
            if (typeof form.requestSubmit === 'function') {
              form.requestSubmit();
            } else {
              form.dispatchEvent(new Event('submit', { bubbles: true, composed: true, cancelable: true }));
              if (typeof form.submit === 'function') form.submit();
            }
          } else {
            let nextSubmit = null;
            for (const btn of deepQuerySelectors(document, 'button[type="submit"], input[type="submit"]')) {
              if (isVisible(btn)) { nextSubmit = btn; break; }
            }
            if (nextSubmit) nextSubmit.click();
          }
        } catch (e) { console.warn('autofill submit failed', e); }
      }

      return { filled: !!(userEl || passEl), usernameField: !!userEl, passwordField: !!passEl };
    }

    return { filled: false };
  }

  function handleAutofillEvent(e) {
    window.__orionAutofilling = true;
    try {
      const detail = (e && e.detail) || {};
      const username = detail.username || '';
      const password = detail.password || '';
      const autoSubmit = !!detail.autoSubmit;
      const maxRetries = detail.maxRetries || 4;
      const skipUsername = !!detail.skipUsername;
      autofillWith(username, password, { autoSubmit, maxRetries, skipUsername })
        .then(result => {
          window.dispatchEvent(new CustomEvent('Autofill:result', { detail: result }));
        })
        .finally(() => {
          setTimeout(() => { window.__orionAutofilling = false; }, 120);
        });
    } catch (err) {
      window.__orionAutofilling = false;
      console.warn('autofill handler error', err);
    }
  }

  window.addEventListener('Autofill:fill', handleAutofillEvent, false);

  window.Autofill = {
    fill: (username, password, opts) => autofillWith(username, password, opts || {})
  };
})();
)";
}

std::string
get_input_focus_script()
{
    return R"(
(() => {
  if (window.__orion_input_focus_installed) return;
  window.__orion_input_focus_installed = true;

  function getShadowHosts(el) {
    const hosts = [];
    let root = el && typeof el.getRootNode === 'function' ? el.getRootNode() : null;
    let depth = 0;
    while (root && root.host && depth++ < 8) {
      hosts.push(root.host);
      root = typeof root.host.getRootNode === 'function' ? root.host.getRootNode() : null;
    }
    return hosts;
  }

  function resolveFocusedInput(e) {
    let el = (e && typeof e.composedPath === 'function' && e.composedPath().length > 0)
      ? e.composedPath()[0]
      : (e ? e.target : null);

    // Unwrap delegatesFocus custom elements (e.g. Reddit <faceplate-text-input>)
    let depth = 0;
    while (el && el.shadowRoot && el.shadowRoot.activeElement && depth++ < 8) {
      el = el.shadowRoot.activeElement;
    }
    if (el && el.tagName !== 'INPUT' && el.shadowRoot) {
      const inner = el.shadowRoot.querySelector('input');
      if (inner) el = inner;
    }
    return (el && el.tagName === 'INPUT') ? el : null;
  }

  function hasSiblingPasswordField(el) {
    const hosts = getShadowHosts(el);
    const scope = el.form
      || hosts.find(h => h.closest && h.closest('form, [role="dialog"], auth-flow-modal, auth-flow-login'))?.closest('form, [role="dialog"], auth-flow-modal, auth-flow-login')
      || (hosts.length > 0 ? hosts[hosts.length - 1].parentElement : null);
    if (!scope) return false;

    const stack = [scope];
    const seen = new Set();
    while (stack.length) {
      const cur = stack.pop();
      if (!cur || seen.has(cur)) continue;
      seen.add(cur);
      if (cur.querySelector && cur.querySelector('input[type="password"]')) return true;
      const all = cur.querySelectorAll ? cur.querySelectorAll('*') : [];
      for (const child of all) {
        if (child.shadowRoot) stack.push(child.shadowRoot);
      }
    }
    return false;
  }

  function isUsernameField(el) {
    if (!el || el.tagName !== 'INPUT') return false;

    const type = (el.type || 'text').toLowerCase();
    if (type === 'password') return false;
    if (type !== 'text' && type !== 'email') return false;

    const hosts = getShadowHosts(el);
    const acList = [
      (el.getAttribute('autocomplete') || el.autocomplete || '').toLowerCase(),
      ...hosts.map(h => (h.getAttribute('autocomplete') || '').toLowerCase()),
    ];
    if (acList.some(ac => /\b(username|email)\b/.test(ac))) {
      return true;
    }

    if (type === 'email') {
      return true;
    }

    const parts = [
      el.name || '',
      el.id || '',
      el.placeholder || '',
      el.getAttribute('aria-label') || '',
      el.getAttribute('data-testid') || '',
    ];
    if (el.labels && el.labels.length) {
      for (const l of el.labels) parts.push(l.textContent || '');
    }
    for (const h of hosts) {
      parts.push(
        h.getAttribute('name') || '',
        h.id || '',
        h.getAttribute('label') || '',
        h.getAttribute('placeholder') || '',
        h.getAttribute('aria-label') || '',
        h.getAttribute('data-testid') || ''
      );
    }

    const combined = parts.join(' ').toLowerCase();
    const usernameKeywords = [
      'user', 'username', 'login', 'userid', 'user_id', 'account', 'email', 'identifier'
    ];
    if (usernameKeywords.some(k => combined.includes(k))) {
      return true;
    }

    // Fallback: visible text input sharing a login form/modal with a password input
    return hasSiblingPasswordField(el);
  }

  function autofillFocusHandler(e) {
    if (window.__orionAutofilling) return;
    const el = resolveFocusedInput(e);
    if (!el || el.disabled || el.readOnly) return;

    const htmlType = (el.type || 'text').toLowerCase();
    if (htmlType !== 'text' && htmlType !== 'email' && htmlType !== 'password') return;

    let type = 'other';
    if (htmlType === 'password') {
      type = 'password';
    } else if (isUsernameField(el)) {
      type = 'username';
      window.__orionLastFocusedUsernameInput = el;
    }

    if (type === 'other') return;

    const rect = el.getBoundingClientRect();
    if (rect.width <= 1 || rect.height <= 1) return;

    window.webkit.messageHandlers.inputFocus.postMessage({
      type: type,
      tag: el.tagName,
      htmlType: htmlType,
      x: rect.x + window.scrollX,
      y: rect.y + window.scrollY,
      width: rect.width,
      height: rect.height,
      scrollX: window.scrollX,
      scrollY: window.scrollY
    });
  }

  // Capture phase so modals/Web Components calling stopPropagation() cannot swallow focusin
  document.addEventListener('focusin', autofillFocusHandler, true);
})();
)";
}

std::string
get_form_submit_script()
{
    return R"(
(function() {
    function *deepQueryInputs(root, seen = new Set()) {
        if (!root || seen.has(root)) return;
        seen.add(root);
        let nodes = [];
        try { nodes = root.querySelectorAll('input'); } catch (e) {}
        for (const n of nodes) yield n;
        let all = [];
        try { all = root.querySelectorAll('*'); } catch (e) {}
        for (const el of all) {
            if (el.shadowRoot) yield* deepQueryInputs(el.shadowRoot, seen);
        }
    }

    function extractCredentials(scope) {
        let username = "";
        let password = "";

        for (const input of deepQueryInputs(scope || document)) {
            const type = (input.type || "text").toLowerCase();
            if (!password && type === "password" && input.value) {
                password = input.value;
            }
            if (!username && type !== "password" && (type === "text" || type === "email" || (input.autocomplete || "").includes("username"))) {
                if (input.value) username = input.value;
            }
        }

        return { username, password };
    }

    function submitHandler(scope) {
        const creds = extractCredentials(scope || document);
        if (creds.username || creds.password) {
            window.webkit.messageHandlers.formSubmit.postMessage(creds);
        }
    }

    document.addEventListener("submit", function(e) {
        const target = (e.composedPath && e.composedPath()[0]) || e.target;
        submitHandler(target && target.tagName === 'FORM' ? target : document);
    }, true);

    document.addEventListener("click", function(e) {
        const path = typeof e.composedPath === "function" ? e.composedPath() : [e.target];
        const isSubmit = path.some(n =>
            n && n.tagName && (
                (n.tagName === "BUTTON" && ((n.type || "").toLowerCase() === "submit" || /log\s*in|sign\s*in/i.test(n.textContent || ""))) ||
                (n.tagName === "INPUT" && (n.type || "").toLowerCase() === "submit")
            )
        );
        if (isSubmit) {
            submitHandler(document);
        }
    }, true);
})();
)";
}

std::string
get_scrape_username_password_script()
{
    return R"(
(() => {
  const result = {
    username: null,
    password: null
  };

  function *deepInputs(root, seen = new Set()) {
    if (!root || seen.has(root)) return;
    seen.add(root);
    let nodes = [];
    try { nodes = root.querySelectorAll("input"); } catch (e) {}
    for (const n of nodes) yield n;
    let all = [];
    try { all = root.querySelectorAll("*"); } catch (e) {}
    for (const el of all) {
      if (el.shadowRoot) yield* deepInputs(el.shadowRoot, seen);
    }
  }

  for (const el of deepInputs(document)) {
    const type = (el.type || "text").toLowerCase();
    const host = el.getRootNode && el.getRootNode().host ? el.getRootNode().host : null;
    const name = ((el.name || "") + " " + (host ? (host.getAttribute("name") || "") : "")).toLowerCase();
    const id   = ((el.id || "") + " " + (host ? (host.id || "") : "")).toLowerCase();
    const ac   = ((el.autocomplete || "") + " " + (host ? (host.getAttribute("autocomplete") || "") : "")).toLowerCase();

    if (!result.password && type === "password") {
      if (el.value)
        result.password = el.value;
    }

    if (!result.username && type !== "password") {
      if (
        ac.includes("username") ||
        ac.includes("email") ||
        type === "email" ||
        name.includes("user") ||
        name.includes("email") ||
        name.includes("login") ||
        id.includes("user") ||
        id.includes("email") ||
        id.includes("login")
      ) {
        if (el.value)
          result.username = el.value;
      }
    }
  }

  return result;
})();
)";
}

} // namespace orion::gtk
