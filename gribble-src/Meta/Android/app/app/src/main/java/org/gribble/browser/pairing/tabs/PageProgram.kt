package org.gribble.browser.pairing.tabs

// This source is registered only in a named WebKit world, never PAGE_WORLD_NAME.
internal const val PAGE_PROGRAM = """
(() => {
  if (window !== top || location.protocol !== 'https:') return;
  const port = window.gribbleDocument;
  const excluded = 'script,style,noscript,template,iframe,frame,object,embed,canvas,video,audio,svg,' +
    '[hidden],[inert],[aria-hidden=true],[contenteditable],[data-private],[data-sensitive]';
  const fields = 'input,textarea,select,option,output,[role=textbox],[role=combobox]';
  const sensitive = /pass(word|code)?|secret|token|auth|login|otp|verification|pin|cvv|cvc|card|credit|payment|account|bank|ssn/i;
  const ids = new Map();
  let cleanup;
  let epoch, cursor, walker, remaining;
  const visible = el => {
    if (!el || !el.isConnected || el.ownerDocument !== document || el.closest(excluded) ||
        !el.checkVisibility({opacityProperty:true, visibilityProperty:true})) return false;
    const r = el.getBoundingClientRect();
    return r.width > 0 && r.height > 0 && r.bottom > 0 && r.right > 0 &&
      r.left < innerWidth && r.top < innerHeight;
  };
  const clean = (v,n) => (v || '').slice(0,n).replace(/[\uD800-\uDBFF]$/, '').replace(/\s+/g,' ').trim();
  function control(el) {
    if (!(el instanceof HTMLElement) || !visible(el) || el.matches(':disabled,[aria-disabled=true]')) return;
    const label = clean(el.getAttribute('aria-label'),120);
    if (el.matches('input,textarea')) {
      if (!el.matches('textarea,input[type=search],input[type=text],input:not([type])') ||
          el.readOnly || el.autocomplete && !['on','off'].includes(el.autocomplete) ||
          el.form?.querySelector('input[type=password]') ||
          sensitive.test([el.name,el.id,label,el.placeholder,el.getAttribute('autocomplete')].join(' '))) return;
      return {role:'textbox',name:label || clean(el.placeholder,120)};
    }
    if (el.closest(fields)) return;
    const name = label || clean(el.firstChild?.nodeType === 3 ? el.firstChild.nodeValue : '',120);
    if (el.matches('button,[role=button]') && !el.matches('a,input') &&
        !el.closest('a,form') && !el.hasAttribute('form')) return {role:'button',name};
    if (el.matches('a[href]:not([download])') && !document.querySelector('base[target]') &&
        (!el.target || el.target === '_self') && el.protocol === 'https:' && !el.username && !el.password)
      return {role:'link',name};
  }
  function inspect(q) {
    clearTimeout(cleanup);
    cleanup = setTimeout(() => { ids.clear(); walker = cursor = epoch = undefined; }, 120000);
    if (q.cursor) {
      if (epoch !== q.document || q.cursor !== cursor || !walker?.currentNode.isConnected) throw 'stale_target';
    } else {
      ids.clear();
      epoch = q.document;
      walker = document.createTreeWalker(document.body, NodeFilter.SHOW_ELEMENT | NodeFilter.SHOW_TEXT);
      remaining = 12000;
    }
    cursor = undefined;
    const nodes = [];
    let text = '', n, count = 0;
    while (remaining && count++ < 1200 && text.length < 3500 && nodes.length < 48) {
      n = walker.nextNode();
      if (!n) { remaining = 0; break; }
      remaining--;
      if (n.nodeType === 3) {
        const el = n.parentElement;
        if (!el || el.closest(fields) || !visible(el) || getComputedStyle(el).webkitTextSecurity !== 'none') continue;
        const range = document.createRange();
        range.selectNodeContents(n);
        const box = range.getBoundingClientRect();
        if (!box.width || !box.height || box.top >= innerHeight || box.bottom <= 0 ||
            box.left >= innerWidth || box.right <= 0) continue;
        const value = clean(n.nodeValue,512);
        if (value && !sensitive.test(value) && !/\b\d{6,}\b/.test(value)) text += value + '\n';
      } else if (ids.size < 512 && n.matches('button,input,textarea,a[href],[role=button]')) {
        const info = control(n);
        if (!info) continue;
        const element = crypto.randomUUID();
        ids.set(element, {el:n, info, href:n.href});
        nodes.push({element,...info});
      }
    }
    if (remaining) cursor = crypto.randomUUID();
    else walker = null;
    return {nodes,text,cursor};
  }
  function perform(q) {
    if (location.href !== q.url || document.visibilityState !== 'visible' || !document.hasFocus()) throw 'stale_target';
    if (Date.now() >= q.deadline) throw 'expired';
    if (q.method === 'page.inspect') return inspect(q);
    const item = ids.get(q.element);
    if (!item || epoch !== q.document) throw 'stale_target';
    const {el,info,href} = item;
    const now = control(el);
    if (!now || now.role !== info.role || now.name !== info.name || href !== el.href) throw 'stale_target';
    const r = el.getBoundingClientRect();
    const target = document.elementFromPoint(r.left+r.width/2,r.top+r.height/2);
    if (!target || !el.contains(target)) throw 'stale_target';
    if (q.method === 'page.click' && info.role !== 'textbox') el.click();
    else if (q.method === 'page.type' && info.role === 'textbox') {
      el.value = q.text;
      el.dispatchEvent(new Event('input',{bubbles:true}));
    } else throw 'denied';
    return {ok:true};
  }
  port.onmessage = event => {
    const q = JSON.parse(event.data);
    try { port.postMessage(JSON.stringify({id:q.id,result:perform(q)})); }
    catch (e) {
      const error = ['stale_target','expired','denied'].includes(e) ? e : 'failed';
      port.postMessage(JSON.stringify({id:q.id,error}));
    }
  };
  port.postMessage('ready');
})();
"""
