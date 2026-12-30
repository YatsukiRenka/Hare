// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka
(function () {
  'use strict';

  const US = '\u001f';
  const CHUNK_RAW_BYTES = 3072;
  const MAX_DOC_BYTES = 262144;
  const el = (id) => document.getElementById(id);

  const CODE_TEXT = {
    ok: '已保存并完成部署，新配置已生效。',
    unchanged: '当前配置与已生效内容一致，无需写入或部署。',
    saved_pending_reload: '配置已保存并部署，但未检测到正在运行的紫毫输入法服务；待服务启动后生效。',
    busy: '另一项部署、保存、导入或云同步任务正在运行，请等待完成后重试。',
    conflict: '目标配置文件已被外部修改或被其他标签页占用。当前草稿已保留，请核对或重新载入。',
    base_file_conflict: '检测到用户目录存在旧版基础配置（default.yaml 或 weasel.yaml 的 config_version 低于共享目录），继续部署会被 Rime 移入 trash；请移除旧副本改用 *.custom.yaml 或提高其 config_version 后重试。',
    unsupported_yaml: '现有自定义 YAML 包含暂不支持自动改写的结构，原文件未改动；请改用「高级文本」编辑。',
    validation_failed: '配置或 YAML 语法未通过校验，请修正标红项后重试。',
    backup_failed: '写入前创建备份失败，已中止操作，原配置文件未被改动。',
    maintenance_failed: '无法安全通知紫毫输入法进入维护模式（服务无响应），请重启输入法服务后重试。',
    deploy_failed_rolled_back: '部署校验失败，已自动回滚并恢复原有配置；当前编辑草稿已保留供修正。',
    deploy_failed: '部署失败，未改动任何自定义配置文件。',
    reload_failed: '新配置已部署生效，但通知输入法服务恢复失败；请手动重启紫毫输入法。',
    recovery_required: '部署或自动回滚未能完整收尾，已停止自动写入。请保留并核对下方备份目录后手动恢复。'
  };

  const OWNER_LABELS = {
    appearance: '外观',
    schemas: '方案与部署',
    plugins: '插件与开关',
    skin: '图片皮肤',
    general: '通用设置',
    advanced: '高级文本',
    cloud: '云同步',
    import: '数据导入'
  };

  const state = {
    activeTopTab: 'cloud',
    subtab: 'search',
    loaded: false,
    busy: false,
    nextReqId: 1,
    pendingReqs: new Map(),

    // Search / descriptor state
    schemaId: '',
    pendingSchemaId: '',
    schemaName: '',
    revisions: { default: '', weasel: '', schema: '' },
    query: '',
    group: 'all',
    page: 1,
    totalPages: 1,
    totalItems: 0,
    items: [],
    searchTimer: null,

    generalDraftToken: '',
    generalDraftTarget: '',
    generalDirty: false,
    // H10: Per-target recovery locks ("default", "weasel", "schema:<id>").
    generalRecoveryTargets: new Set(),
    generalRecoveryAlertTarget: '',
    pendingEdit: null,
    enumChoicesCache: new Map(), // itemId -> [{ v, l }]

    // Advanced text editor state
    textTarget: 'weasel',
    // M1: Schema-scoped active document identity tracked separately from
    // dropdown selection so UI can never show schema B while saving to schema A!
    activeDocTarget: '',
    activeDocSchemaId: '',
    // M10: Lock textarea & actions while async text.open / text.read is in
    // flight and reject stale/out-of-order responses by request ID!
    textLoading: false,
    textLoadRequestId: 0,
    textReadRequestId: 0,
    docLoaded: false,
    docToken: '',
    docFilename: 'weasel.custom.yaml',
    docRevision: '',
    docEditable: true,
    docOversized: false,
    docManaged: false,
    docBom: false,
    docEol: 'CRLF',
    docLockedBy: '',
    docOriginalText: '',
    textDirty: false,
    textNativeDirty: false,
    textConflict: false,
    textRecoveryRequired: false,
    pendingTextAction: null, // { type: 'switch'|'reload', target: string, schemaId?: string, reconcile: bool }
    lastSubmittedText: null,
    readChunks: [],
    isComposing: false,
    errorLine: 0,
    errorCol: 0,

    // Active chunked upload pipeline
    uploadQueue: null, // { mode: 'validate'|'apply', confirmEmpty: bool, confirmMixedEol: bool, submittedText: string, bytes: Uint8Array, uploadToken, offset, validationToken }
    conflictOwner: ''
  };

  function encodeMsg(verb, fields) {
    const parts = [verb];
    for (const [k, v] of Object.entries(fields || {})) {
      if (v === undefined || v === null) continue;
      parts.push(k + '=' + encodeURIComponent(String(v)));
    }
    return parts.join(US);
  }

  function decodeMsg(raw) {
    const parts = String(raw).split(US);
    const verb = parts.shift() || '';
    const values = {};
    for (const part of parts) {
      const idx = part.indexOf('=');
      if (idx > 0) {
        try {
          values[part.slice(0, idx)] = decodeURIComponent(part.slice(idx + 1));
        } catch (_) {
          values[part.slice(0, idx)] = '';
        }
      }
    }
    return { verb, values };
  }

  function post(verb, fields, tag) {
    const wv = window.chrome && window.chrome.webview;
    if (!wv) return 0;
    const req = (window.HareShell && typeof window.HareShell.nextRequestId === 'function')
      ? window.HareShell.nextRequestId()
      : (state.nextReqId++);
    if (tag) state.pendingReqs.set(String(req), tag);
    wv.postMessage(encodeMsg(verb, Object.assign({ request: String(req) }, fields || {})));
    return req;
  }

  function decodeEnumAtom(s) {
    try {
      return decodeURIComponent(s);
    } catch (_) {
      return s;
    }
  }

  function normalizeDecodedText(rawDecoded) {
    const rawText = rawDecoded.replace(/\r\n/g, '\n').replace(/\r/g, '\n');
    return rawText;
  }

  function syncTextNativeDirty(isDirty) {
    const want = Boolean(isDirty);
    if (want === state.textNativeDirty) return;
    if (!state.docToken || !state.docRevision || !state.docEditable || state.textRecoveryRequired) {
      return;
    }
    state.textNativeDirty = want;
    post('text.dirty', {
      document: state.docToken,
      revision: state.docRevision,
      dirty: want ? '1' : '0'
    }, 'text_dirty');
  }

  function bytesToBase64Url(bytes) {
    let bin = '';
    for (let i = 0; i < bytes.length; i++) bin += String.fromCharCode(bytes[i]);
    return btoa(bin).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '');
  }

  function base64UrlToBytes(b64u) {
    if (!b64u) return new Uint8Array(0);
    let b64 = b64u.replace(/-/g, '+').replace(/_/g, '/');
    while (b64.length % 4) b64 += '=';
    const bin = atob(b64);
    const bytes = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
    return bytes;
  }

  function setStatus(level, text) {
    const node = el('gn-status');
    if (!node) return;
    node.className = 'gn-status' + (level ? (' ' + level) : '');
    node.textContent = text || '';
  }

  function showAlert(kind, title, desc, pathText, allowReload) {
    const box = el('gn-alert');
    if (!box) return;
    box.className = 'cfg-banner' + (kind ? (' ' + kind) : '');
    el('gn-alert-title').textContent = title || '';
    el('gn-alert-desc').textContent = desc || '';
    const pbox = el('gn-alert-path');
    if (pathText) {
      pbox.textContent = pathText;
      pbox.hidden = false;
    } else {
      pbox.textContent = '';
      pbox.hidden = true;
    }
    el('gn-alert-reload').hidden = !allowReload;
    box.hidden = false;
  }

  function hideAlert() {
    const box = el('gn-alert');
    if (box) box.hidden = true;
  }

  function showConflict(owner, targetFilename) {
    state.conflictOwner = owner || '';
    const box = el('gn-conflict-banner');
    if (!box) return;
    if (!owner) {
      box.hidden = true;
      return;
    }
    const name = OWNER_LABELS[owner] || owner;
    el('gn-conflict-title').textContent =
      '「' + name + '」中存在针对 ' + (targetFilename || '目标文件') + ' 的未保存修改';
    el('gn-conflict-desc').textContent =
      '为防止覆盖草稿，当前编辑区暂为只读。请先前往该标签页保存并部署，或撤销原草稿。';
    box.hidden = false;
  }

  function notifyDirty() {
    if (window.HareShell) {
      window.HareShell.notifyDirtyChange('general', state.generalDirty || state.textDirty);
    }
  }

  function makeGeneralTargetKey(targetKind, schemaId) {
    if (targetKind === 'schema') {
      const sid = schemaId || state.schemaId || '';
      return sid ? ('schema:' + sid) : 'schema';
    }
    return targetKind || 'weasel';
  }

  function isGeneralTargetLocked(targetKind, schemaId) {
    const key = makeGeneralTargetKey(targetKind, schemaId);
    return state.generalRecoveryTargets.has(key);
  }

  function formatTargetDisplayName(targetKey) {
    if (targetKey === 'default') return 'default.custom.yaml';
    if (targetKey === 'weasel') return 'weasel.custom.yaml';
    if (targetKey && targetKey.startsWith('schema:')) {
      return targetKey.slice(7) + '.custom.yaml';
    }
    return targetKey || '目标配置文件';
  }

  function syncFooter() {
    const footer = el('general-footer');
    if (!footer) return;
    footer.hidden = (state.activeTopTab !== 'general');
    el('gn-footer-search-actions').hidden = (state.subtab !== 'search');
    el('gn-footer-text-actions').hidden = (state.subtab !== 'text');

    const draftTargetLocked = state.generalDraftTarget
      ? isGeneralTargetLocked(state.generalDraftTarget)
      : false;
    const generalLocked = state.busy || draftTargetLocked;
    el('gn-discard-btn').disabled = generalLocked || !state.generalDirty || !state.generalDraftToken;
    el('gn-apply-btn').disabled = generalLocked || !state.generalDirty || !state.generalDraftToken;

    const textLocked = state.busy || state.textLoading || !state.docEditable || state.docOversized ||
      Boolean(state.docLockedBy) || state.textRecoveryRequired || state.textConflict;
    const mixedNeedsConfirm = (state.docEol === 'MIXED') &&
      !(el('gn-text-normalize-eol') && el('gn-text-normalize-eol').checked);
    el('gn-text-reload-btn').disabled = state.busy || state.textLoading;
    el('gn-text-validate-btn').disabled = state.busy || state.textLoading || !state.docEditable || state.docOversized ||
      Boolean(state.docLockedBy) || state.textRecoveryRequired;
    el('gn-text-apply-btn').disabled = textLocked || (state.textDirty && mixedNeedsConfirm);

    const ta = el('gn-editor-textarea');
    if (ta) {
      ta.readOnly = state.textLoading || !state.docEditable || state.docOversized ||
        Boolean(state.docLockedBy) || state.textRecoveryRequired;
      ta.disabled = state.textLoading;
      ta.setAttribute('aria-busy', state.textLoading ? 'true' : 'false');
    }
  }

  function switchSubtab(next, opts) {
    const sub = (next === 'text') ? 'text' : 'search';
    state.subtab = sub;
    const bSearch = el('gn-subtab-search');
    const bText = el('gn-subtab-text');
    bSearch.setAttribute('aria-selected', sub === 'search' ? 'true' : 'false');
    bSearch.tabIndex = sub === 'search' ? 0 : -1;
    bText.setAttribute('aria-selected', sub === 'text' ? 'true' : 'false');
    bText.tabIndex = sub === 'text' ? 0 : -1;
    el('general-subpanel-search').hidden = (sub !== 'search');
    el('general-subpanel-text').hidden = (sub !== 'text');
    if (opts && opts.focus) {
      (sub === 'text' ? bText : bSearch).focus();
    }
    syncFooter();
    if (state.activeTopTab === 'general') {
      if (sub === 'search' && !state.loaded) {
        requestList(1, false);
      } else if (sub === 'text' && !state.docLoaded) {
        openTextDocument(state.textTarget);
      }
    }
  }

  // ---------------------------------------------------------------------------
  // Search & Descriptor List
  // ---------------------------------------------------------------------------
  function requestList(page, forceRefresh, opts) {
    state.page = page || 1;
    const fields = { page: String(state.page), group: state.group };
    if (state.schemaId) fields.schema = state.schemaId;
    // H10: When a recovery reconcileTarget is requested, ALWAYS send
    // general.list with reconcile=1 & reconcileTarget first (never let an
    // active search query drop reconciliation!).
    if (opts && opts.reconcile && opts.reconcileTarget) {
      fields.refresh = '1';
      fields.reconcile = '1';
      fields.reconcileTarget = opts.reconcileTarget;
      post('general.list', fields, 'reconcile_list');
      return;
    }
    if (state.query.trim()) {
      fields.query = state.query.trim();
      post('general.search', fields, 'search');
    } else {
      fields.refresh = forceRefresh ? '1' : '0';
      post('general.list', fields, 'list');
    }
  }

  function beginOrSetDescriptor(item, value) {
    if (state.busy || isGeneralTargetLocked(item.target)) return;
    if (state.generalDraftToken && state.generalDraftTarget === item.target) {
      post('general.set', {
        draft: state.generalDraftToken,
        item: item.id,
        value: String(value)
      }, 'set');
      return;
    }
    if (state.generalDraftToken && state.generalDraftTarget !== item.target) {
      showAlert('is-warn', '单次仅可编辑同一目标文件',
        '当前存在针对其他配置文件的未保存修改，请先点击底部“保存并部署”或“撤销修改”后再编辑此项。', '', false);
      return;
    }
    const rev = state.revisions[item.target] || '';
    const beginFields = { target: item.target, revision: rev };
    if (item.target === 'schema' && state.schemaId) beginFields.schema = state.schemaId;
    state.pendingEdit = { item, value };
    post('general.begin', beginFields, 'begin');
  }

  function renderResults() {
    const list = el('gn-results-list');
    const empty = el('gn-results-empty');
    list.textContent = '';

    if (!state.items.length) {
      el('gn-empty-text').textContent = state.query
        ? ('未找到与「' + state.query + '」匹配的设置项。')
        : '当前分组下暂无设置项。';
      empty.hidden = false;
      el('gn-pager').hidden = true;
      return;
    }
    empty.hidden = true;

    for (const item of state.items) {
      const row = document.createElement('div');
      row.className = 'gn-row';

      const info = document.createElement('div');
      info.className = 'gn-row-info';

      const head = document.createElement('div');
      head.className = 'gn-row-head';
      const lbl = document.createElement('span');
      lbl.className = 'gn-row-label';
      lbl.textContent = item.label;
      head.appendChild(lbl);

      const srcBadge = document.createElement('span');
      srcBadge.className = 'cfg-badge' + (item.source === 'schema' ? ' is-ok' : '');
      srcBadge.textContent = item.source === 'schema'
        ? '方案提供'
        : (item.source === 'switch' ? '开关' : (item.source === 'plugin' ? 'Lua' : (item.source === 'specialized' ? '专页' : '内置')));
      head.appendChild(srcBadge);

      const grpBadge = document.createElement('span');
      grpBadge.className = 'cfg-badge';
      grpBadge.textContent = item.owner !== 'general'
        ? (OWNER_LABELS[item.owner] || item.owner)
        : (item.target === 'schema' ? (state.schemaId || 'schema') : item.target);
      head.appendChild(grpBadge);
      info.appendChild(head);

      const pathNode = document.createElement('div');
      pathNode.className = 'gn-row-path';
      pathNode.textContent = item.path;
      info.appendChild(pathNode);

      if (item.help) {
        const helpNode = document.createElement('p');
        helpNode.className = 'gn-row-help';
        helpNode.textContent = item.help;
        info.appendChild(helpNode);
      }

      const ctrl = document.createElement('div');
      ctrl.className = 'gn-row-ctrl';

      if (item.owner !== 'general') {
        const jumpBtn = document.createElement('button');
        jumpBtn.type = 'button';
        jumpBtn.className = 'gn-btn-sm';
        jumpBtn.textContent = '前往「' + (OWNER_LABELS[item.owner] || item.owner) + '」→';
        jumpBtn.addEventListener('click', () => {
          if (window.HareShell && typeof window.HareShell.focusControl === 'function') {
            window.HareShell.focusControl(item.owner, item.subtab, item.focusItem);
          } else if (window.HareShell) {
            window.HareShell.switchTab(item.owner);
          }
        });
        ctrl.appendChild(jumpBtn);
      } else if (!item.writable) {
        const roBtn = document.createElement('button');
        roBtn.type = 'button';
        roBtn.className = 'gn-btn-sm';
        roBtn.textContent = '在高级文本中打开';
        roBtn.addEventListener('click', () => {
          switchSubtab('text');
          if (state.textTarget !== item.target || !state.docLoaded) {
            requestTextOpenOrGuard('switch', item.target);
          }
        });
        ctrl.appendChild(roBtn);
      } else if (item.type === 'bool') {
        const lblWrap = document.createElement('label');
        lblWrap.className = 'inline';
        const cb = document.createElement('input');
        cb.type = 'checkbox';
        cb.checked = (item.val === 'true' || item.val === '1');
        cb.disabled = state.busy || isGeneralTargetLocked(item.target);
        cb.addEventListener('change', () => beginOrSetDescriptor(item, cb.checked ? 'true' : 'false'));
        const txt = document.createElement('span');
        txt.textContent = cb.checked ? '已开启' : '未开启';
        lblWrap.appendChild(cb);
        lblWrap.appendChild(txt);
        ctrl.appendChild(lblWrap);
      } else if (item.type === 'enum') {
        const sel = document.createElement('select');
        sel.setAttribute('aria-label', item.label);
        sel.dataset.itemId = item.id;
        sel.disabled = state.busy || isGeneralTargetLocked(item.target);
        const cached = state.enumChoicesCache.get(item.id);
        if (cached && cached.length) {
          for (const ch of cached) {
            const opt = document.createElement('option');
            opt.value = ch.v;
            opt.textContent = ch.l;
            sel.appendChild(opt);
          }
        } else if (item.dom === '__detail__') {
          const opt = document.createElement('option');
          opt.value = item.val;
          opt.textContent = item.val || '加载选项中…';
          sel.appendChild(opt);
          const rev = state.revisions[item.target] || state.revisions.weasel || '';
          if (rev) {
            const df = { revision: rev, item: item.id };
            if (state.schemaId) df.schema = state.schemaId;
            post('general.detail', df, 'detail');
          }
        } else {
          const parts = item.dom ? item.dom.split('|').filter(Boolean) : [];
          for (const p of parts) {
            const eq = p.indexOf('=');
            const v = decodeEnumAtom(eq > 0 ? p.slice(0, eq) : p);
            const t = decodeEnumAtom(eq > 0 ? p.slice(eq + 1) : p);
            const opt = document.createElement('option');
            opt.value = v;
            opt.textContent = t;
            sel.appendChild(opt);
          }
        }
        sel.value = item.val;
        sel.addEventListener('change', () => beginOrSetDescriptor(item, sel.value));
        ctrl.appendChild(sel);
      } else if (item.type === 'int') {
        const inp = document.createElement('input');
        inp.type = 'number';
        inp.className = 'cfg-tabular';
        inp.setAttribute('aria-label', item.label);
        inp.disabled = state.busy || isGeneralTargetLocked(item.target);
        const range = item.dom.split('..');
        if (range.length === 2) {
          inp.min = range[0];
          inp.max = range[1];
        }
        inp.value = item.val;
        inp.addEventListener('change', () => beginOrSetDescriptor(item, inp.value.trim()));
        ctrl.appendChild(inp);
      } else {
        const inp = document.createElement('input');
        inp.type = 'text';
        inp.setAttribute('aria-label', item.label);
        inp.disabled = state.busy || isGeneralTargetLocked(item.target);
        const ml = parseInt(item.dom || '64', 10);
        if (ml > 0) inp.maxLength = ml;
        inp.value = item.val;
        inp.addEventListener('change', () => beginOrSetDescriptor(item, inp.value));
        ctrl.appendChild(inp);
      }

      row.appendChild(info);
      row.appendChild(ctrl);
      list.appendChild(row);
    }

    const pager = el('gn-pager');
    pager.hidden = state.totalPages <= 1;
    el('gn-pager-info').textContent =
      '共 ' + state.totalItems + ' 项 · 第 ' + state.page + ' / ' + state.totalPages + ' 页';
    el('gn-prev-page').disabled = state.page <= 1;
    el('gn-next-page').disabled = state.page >= state.totalPages;
  }

  // ---------------------------------------------------------------------------
  // Advanced Text Editor: Safe DOM-node YAML Syntax Highlighter & Chunked I/O
  // ---------------------------------------------------------------------------
  function buildHighlightedLine(lineText, isErrorLine) {
    const spanLine = document.createElement('span');
    spanLine.className = 'gn-hl-line' + (isErrorLine ? ' is-error' : '');

    if (!lineText) {
      spanLine.appendChild(document.createTextNode('\u200b'));
      return spanLine;
    }
    const trimmed = lineText.trimStart();
    if (trimmed.startsWith('#')) {
      const c = document.createElement('span');
      c.className = 'tok-comment';
      c.textContent = lineText;
      spanLine.appendChild(c);
      return spanLine;
    }

    // Split inline comment outside quotes
    let commentIdx = -1;
    let inQ = '';
    for (let i = 0; i < lineText.length; i++) {
      const ch = lineText[i];
      if (inQ) {
        if (ch === '\\' && inQ === '"') { i++; continue; }
        if (ch === inQ) inQ = '';
      } else if (ch === '"' || ch === "'") {
        inQ = ch;
      } else if (ch === '#' && (i === 0 || lineText[i - 1] === ' ' || lineText[i - 1] === '\t')) {
        commentIdx = i;
        break;
      }
    }
    const codePart = commentIdx >= 0 ? lineText.slice(0, commentIdx) : lineText;
    const commentPart = commentIdx >= 0 ? lineText.slice(commentIdx) : '';

    // Key: value split
    const m = /^(\s*(?:-\s+)?)([^:#\n][^:\n]*?)(\s*:\s*)(.*)$/.exec(codePart);
    if (m) {
      if (m[1]) spanLine.appendChild(document.createTextNode(m[1]));
      const kSpan = document.createElement('span');
      kSpan.className = m[2].trim().startsWith('__') ? 'tok-num' : 'tok-key';
      kSpan.textContent = m[2];
      spanLine.appendChild(kSpan);
      spanLine.appendChild(document.createTextNode(m[3]));
      const val = m[4];
      if (val) {
        const vTrim = val.trim();
        const vSpan = document.createElement('span');
        if (/^(true|false|null|~|-?\d+(?:\.\d+)?|0x[0-9a-fA-F]+)$/i.test(vTrim)) {
          vSpan.className = 'tok-num';
        } else {
          vSpan.className = 'tok-str';
        }
        vSpan.textContent = val;
        spanLine.appendChild(vSpan);
      }
    } else {
      spanLine.appendChild(document.createTextNode(codePart));
    }

    if (commentPart) {
      const cSpan = document.createElement('span');
      cSpan.className = 'tok-comment';
      cSpan.textContent = commentPart;
      spanLine.appendChild(cSpan);
    }
    return spanLine;
  }

  function renderEditorOverlay() {
    if (state.isComposing) return;
    const ta = el('gn-editor-textarea');
    const hl = el('gn-editor-highlight');
    const gutter = el('gn-editor-gutter');
    if (!ta || !hl || !gutter) return;

    const text = ta.value;
    const lines = text.split('\n');
    const hlFrag = document.createDocumentFragment();
    const gFrag = document.createDocumentFragment();

    for (let i = 0; i < lines.length; i++) {
      const ln = i + 1;
      const isErr = (state.errorLine > 0 && ln === state.errorLine);
      hlFrag.appendChild(buildHighlightedLine(lines[i].replace(/\r$/, ''), isErr));
      const gRow = document.createElement('div');
      gRow.className = 'gn-gutter-line' + (isErr ? ' is-error' : '');
      gRow.textContent = isErr ? ('! ' + ln) : String(ln);
      gFrag.appendChild(gRow);
    }
    hl.textContent = '';
    hl.appendChild(hlFrag);
    gutter.textContent = '';
    gutter.appendChild(gFrag);

    const bytesLen = new TextEncoder().encode(text).length;
    el('gn-text-meta-size').textContent =
      (bytesLen >= 1024 ? (bytesLen / 1024).toFixed(1) + ' KiB' : bytesLen + ' B') +
      ' · 共 ' + lines.length + ' 行';
    el('gn-text-dirty-badge').hidden = !state.textDirty;
  }

  function showValidationBar(line, col, diag, isOk) {
    const bar = el('text-validation-bar');
    if (!bar) return;
    state.errorLine = isOk ? 0 : (line || 0);
    state.errorCol = isOk ? 0 : (col || 0);
    if (isOk) {
      bar.hidden = true;
    } else {
      el('gn-val-title').textContent = line > 0
        ? ('语法校验失败（第 ' + line + ' 行，第 ' + (col || 1) + ' 列）')
        : '语法校验失败';
      el('gn-val-desc').textContent = diag || CODE_TEXT.validation_failed;
      el('gn-val-jump').hidden = !(line > 0);
      bar.hidden = false;
    }
    renderEditorOverlay();
  }

  function jumpToErrorLine() {
    const ta = el('gn-editor-textarea');
    if (!ta || state.errorLine <= 0) return;
    const lines = ta.value.split('\n');
    let offset = 0;
    for (let i = 0; i < Math.min(state.errorLine - 1, lines.length); i++) {
      offset += lines[i].length + 1;
    }
    const colOff = Math.max(0, (state.errorCol || 1) - 1);
    const pos = Math.min(ta.value.length, offset + colOff);
    ta.focus();
    ta.setSelectionRange(pos, pos);
    ta.scrollTop = Math.max(0, (state.errorLine - 4) * 20);
    el('gn-editor-highlight').scrollTop = ta.scrollTop;
    el('gn-editor-gutter').scrollTop = ta.scrollTop;
  }

  function updateSchemaOptionLabel(displaySchemaId, displaySchemaName) {
    const optSc = el('gn-text-target-schema');
    if (!optSc) return;
    if (displaySchemaId) {
      optSc.textContent = displaySchemaName && displaySchemaName !== displaySchemaId
        ? (displaySchemaId + '.custom.yaml（' + displaySchemaName + '）')
        : (displaySchemaId + '.custom.yaml');
      optSc.disabled = false;
    } else {
      optSc.textContent = '无可用方案配置';
      optSc.disabled = true;
    }
  }

  function openTextDocument(targetKind, opts) {
    const target = targetKind || 'weasel';
    const targetSchema = target === 'schema'
      ? ((opts && opts.schemaId) || state.schemaId || '')
      : '';
    if (target === 'schema' && !targetSchema) {
      setStatus('warn', '当前无可用输入方案，请先选择 weasel 或 default 配置。');
      return;
    }

    state.textTarget = target;
    state.docLoaded = false;
    // M1 & M10: Immediately clear docEditable & old docToken/identity and lock
    // editor while async text.open / text.read is in flight!
    state.docEditable = false;
    state.docToken = '';
    state.docRevision = '';
    state.activeDocTarget = '';
    state.activeDocSchemaId = '';
    state.textLoading = true;
    state.textReadRequestId = 0;
    state.readChunks = [];
    state.uploadQueue = null;
    state.textNativeDirty = false;
    state.textConflict = false;
    state.pendingTextAction = null;
    if (el('gn-text-dirty-guard')) el('gn-text-dirty-guard').hidden = true;
    if (el('gn-text-target')) el('gn-text-target').value = state.textTarget;
    if (target === 'schema') {
      updateSchemaOptionLabel(targetSchema, targetSchema === state.schemaId ? state.schemaName : '');
    }
    hideAlert();
    showValidationBar(0, 0, '', true);
    el('gn-empty-confirm-box').hidden = true;
    syncFooter();

    const fields = { target: target };
    if (opts && opts.reconcile) fields.reconcile = '1';
    if (target === 'schema') {
      fields.schema = targetSchema;
    }
    setStatus('', '正在读取配置文件…');
    state.textLoadRequestId = post('text.open', fields, 'text_open');
  }

  function requestTextOpenOrGuard(actionType, nextTarget, opts) {
    const reconcile = (opts && opts.reconcile !== undefined)
      ? Boolean(opts.reconcile)
      : (actionType === 'reload');
    const nextSchemaId = nextTarget === 'schema'
      ? ((opts && opts.schemaId) || state.schemaId || '')
      : '';
    if (state.textDirty) {
      state.pendingTextAction = {
        type: actionType,
        target: nextTarget,
        schemaId: nextSchemaId,
        reconcile: reconcile
      };
      if (el('gn-text-target')) {
        el('gn-text-target').value = state.activeDocTarget || state.textTarget;
      }
      if (state.activeDocTarget === 'schema' && state.activeDocSchemaId) {
        updateSchemaOptionLabel(state.activeDocSchemaId, '');
      }
      const guard = el('gn-text-dirty-guard');
      if (guard) {
        el('gn-text-dirty-guard-title').textContent = actionType === 'switch'
          ? '切换目标文件前请先处理未保存修改'
          : '重新载入将放弃当前未保存修改';
        const mixedNeedsConfirm = (state.docEol === 'MIXED') &&
          !(el('gn-text-normalize-eol') && el('gn-text-normalize-eol').checked);
        el('gn-dirty-guard-save').disabled = state.busy || state.textLoading || state.textConflict ||
          state.textRecoveryRequired || mixedNeedsConfirm;
        guard.hidden = false;
        el('gn-dirty-guard-cancel').focus();
      }
      return;
    }
    openTextDocument(nextTarget, { schemaId: nextSchemaId, reconcile: reconcile });
  }

  function isGeneralDirty() {
    return Boolean(state.generalDirty || state.pendingEdit);
  }

  function consumePendingSchema() {
    if (isGeneralDirty() || !state.pendingSchemaId) return false;
    const deferred = state.pendingSchemaId;
    state.pendingSchemaId = '';
    if (deferred === state.schemaId) return false;
    state.schemaId = deferred;
    state.page = 1;
    if (state.activeDocTarget !== 'schema' || !state.textDirty) {
      updateSchemaOptionLabel(state.schemaId, '');
    }
    if (state.activeDocTarget === 'schema' && state.activeDocSchemaId &&
        state.activeDocSchemaId !== state.schemaId && !state.textDirty) {
      state.docLoaded = false;
      state.docToken = '';
      state.docRevision = '';
      state.activeDocTarget = '';
      state.activeDocSchemaId = '';
    }
    return true;
  }

  function handleActiveSchemaChange(nextSchema) {
    if (!nextSchema) return;
    // M10: Never overwrite the General workspace's active schemaId while an
    // unsaved general draft is dirty — defer the cross-tab schema switch until
    // the dirty general draft is saved or explicitly discarded!
    const dirtyGeneral = isGeneralDirty();
    if (dirtyGeneral) {
      state.pendingSchemaId = (nextSchema !== state.schemaId) ? nextSchema : '';
    } else {
      state.pendingSchemaId = '';
      if (nextSchema !== state.schemaId) {
        state.schemaId = nextSchema;
        state.loaded = false;
        if (state.activeTopTab === 'general' && state.subtab === 'search') {
          requestList(1, true);
        }
      }
    }
    // M1: Keep Advanced editor schema-scoped identity in sync!
    if (state.activeDocTarget === 'schema' && state.activeDocSchemaId &&
        state.activeDocSchemaId !== nextSchema) {
      if (state.textDirty) {
        // Keep displaying the dirty open schema until user confirms/cancels.
        requestTextOpenOrGuard('switch', 'schema', {
          schemaId: nextSchema,
          reconcile: false
        });
      } else {
        if (!dirtyGeneral) updateSchemaOptionLabel(nextSchema, '');
        if (state.activeTopTab === 'general' && state.subtab === 'text') {
          openTextDocument('schema', { schemaId: nextSchema, reconcile: false });
        } else {
          // Discard stale docToken so activating Advanced text loads new schema.
          state.docLoaded = false;
          state.docToken = '';
          state.docRevision = '';
          state.activeDocTarget = '';
          state.activeDocSchemaId = '';
        }
      }
    } else if (!dirtyGeneral) {
      updateSchemaOptionLabel(nextSchema, '');
    }
  }

  function startChunkedUpload(mode, confirmEmpty) {
    if (state.busy || state.textLoading || !state.docToken || !state.docEditable || state.docOversized || state.textRecoveryRequired) return;
    if (mode === 'apply' && state.textConflict) return;

    const submittedNormalized = el('gn-editor-textarea').value;
    const normalizeMixed = Boolean(el('gn-text-normalize-eol') && el('gn-text-normalize-eol').checked);
    // M3: Mixed CRLF/LF files ALWAYS require explicit user confirmation before
    // saving/applying any modification; NEVER silently rewrite line endings!
    if (mode === 'apply' && state.docEol === 'MIXED' && !normalizeMixed) {
      setStatus('warn', '文件包含混合换行符（CRLF/LF），请先勾选上方“确认保存时将全文混合换行统一规范为 CRLF”后再保存。');
      const warnBox = el('gn-text-mixed-eol-warn');
      if (warnBox) {
        warnBox.hidden = false;
        if (typeof warnBox.scrollIntoView === 'function') {
          warnBox.scrollIntoView({ block: 'nearest' });
        }
      }
      const cb = el('gn-text-normalize-eol');
      if (cb) cb.focus();
      return;
    }

    hideAlert();
    el('gn-empty-confirm-box').hidden = true;

    let text = submittedNormalized;
    if (state.docEol === 'CRLF' || state.docEol === 'MIXED') {
      text = text.replace(/\r?\n/g, '\r\n');
    }
    const encodedBody = new TextEncoder().encode(text);
    let finalBytes = encodedBody;
    if (state.docBom) {
      finalBytes = new Uint8Array(encodedBody.length + 3);
      finalBytes[0] = 0xEF; finalBytes[1] = 0xBB; finalBytes[2] = 0xBF;
      finalBytes.set(encodedBody, 3);
    }
    if (finalBytes.length > MAX_DOC_BYTES) {
      showValidationBar(0, 0, '文本超过 256 KiB 安全上限，无法提交。', false);
      return;
    }

    const boundTarget = state.activeDocTarget || state.textTarget;
    const boundSchema = boundTarget === 'schema'
      ? (state.activeDocSchemaId || state.schemaId || '')
      : '';
    state.uploadQueue = {
      mode: mode,
      confirmEmpty: Boolean(confirmEmpty),
      confirmMixedEol: state.docEol === 'MIXED' && normalizeMixed,
      target: boundTarget,
      schema: boundSchema,
      submittedText: submittedNormalized,
      submittedRawText: text,
      bytes: finalBytes,
      uploadToken: '',
      offset: 0,
      validationToken: ''
    };
    setStatus('', mode === 'apply' ? '正在上传并校验语法…' : '正在校验语法…');
    const beginFields = {
      document: state.docToken,
      revision: state.docRevision,
      bytes: String(finalBytes.length),
      target: boundTarget
    };
    if (boundTarget === 'schema' && boundSchema) {
      beginFields.schema = boundSchema;
    }
    post('text.begin', beginFields, 'text_begin');
  }

  function sendNextUploadChunk() {
    const q = state.uploadQueue;
    if (!q || !q.uploadToken) return;
    if (q.offset >= q.bytes.length) {
      post('text.validate', { upload: q.uploadToken }, 'text_validate');
      return;
    }
    const slice = q.bytes.subarray(q.offset, Math.min(q.bytes.length, q.offset + CHUNK_RAW_BYTES));
    post('text.part', {
      upload: q.uploadToken,
      offset: String(q.offset),
      data: bytesToBase64Url(slice)
    }, 'text_part');
  }

  // ---------------------------------------------------------------------------
  // Host Message Dispatcher
  // ---------------------------------------------------------------------------
  function handleHostMessage(raw) {
    const { verb, values } = decodeMsg(raw);
    const reqKey = values.request || '';
    const tag = reqKey ? state.pendingReqs.get(reqKey) : null;

    if (verb === 'config.selected' && values.ok === '1' && values.schema) {
      // M1 & M10: Synchronize selected schema across Plugins & General Settings!
      handleActiveSchemaChange(values.schema);
      return;
    }

    if (verb === 'config.invalidated') {
      if (!state.generalDirty) {
        state.loaded = false;
        if (state.activeTopTab === 'general' && state.subtab === 'search') {
          requestList(state.page, true);
        }
      }
      if (!state.textDirty) {
        state.docLoaded = false;
        if (state.activeTopTab === 'general' && state.subtab === 'text') {
          openTextDocument(state.textTarget);
        }
      }
      return;
    }

    if (verb === 'general.detail' && tag === 'detail') {
      state.pendingReqs.delete(reqKey);
      if (values.ok === '1' && values.id) {
        const cnt = parseInt(values.choiceCount || '0', 10) || 0;
        if (cnt > 0) {
          const choices = [];
          for (let k = 0; k < cnt; k++) {
            choices.push({ v: values['c' + k + '_v'] || '', l: values['c' + k + '_l'] || '' });
          }
          state.enumChoicesCache.set(values.id, choices);
          renderResults();
        }
      }
      return;
    }

    if (verb === 'general.list' || verb === 'general.search') {
      if (tag) state.pendingReqs.delete(reqKey);
      if (values.ok !== '1') {
        setStatus('error', values.diagnostic || '读取通用设置目录失败。');
        return;
      }
      state.loaded = true;
      // H10: Track recovery lock per individual target!
      state.generalRecoveryTargets = new Set(
        (values.recoveryTargets || '').split('|').filter(Boolean)
      );
      if (state.generalRecoveryTargets.size > 0) {
        if (!state.generalRecoveryAlertTarget ||
            !state.generalRecoveryTargets.has(state.generalRecoveryAlertTarget)) {
          state.generalRecoveryAlertTarget = state.generalRecoveryTargets.values().next().value;
        }
        showAlert('is-recovery',
          '需要手动恢复配置（' + formatTargetDisplayName(state.generalRecoveryAlertTarget) + '）',
          CODE_TEXT.recovery_required, '', true);
      } else {
        state.generalRecoveryAlertTarget = '';
      }
      const prevSchemaId = state.schemaId;
      state.schemaId = values.schemaId || '';
      state.schemaName = values.schemaName || state.schemaId;
      state.revisions.default = values.revDefault || '';
      state.revisions.weasel = values.revWeasel || '';
      state.revisions.schema = values.revSchema || '';
      el('gn-schema-pill').textContent = '当前方案：' + (state.schemaName || '无');
      if (state.activeDocTarget !== 'schema' || !state.textDirty) {
        updateSchemaOptionLabel(state.schemaId, state.schemaName);
      }
      if (prevSchemaId && state.schemaId && prevSchemaId !== state.schemaId &&
          state.activeDocTarget === 'schema' && state.activeDocSchemaId &&
          state.activeDocSchemaId !== state.schemaId && !state.textDirty) {
        state.docLoaded = false;
        state.docToken = '';
        state.docRevision = '';
        state.activeDocTarget = '';
        state.activeDocSchemaId = '';
      }
      const cWarn = el('gn-contrib-warn');
      if (values.contribBad === '1') {
        el('gn-contrib-diag').textContent = values.contribDiag || '格式校验未通过，内置设置不受影响。';
        cWarn.hidden = false;
      } else {
        cWarn.hidden = true;
      }

      state.page = parseInt(values.page || '1', 10) || 1;
      state.totalPages = parseInt(values.totalPages || '1', 10) || 1;
      state.totalItems = parseInt(values.totalItems || '0', 10) || 0;
      const cnt = parseInt(values.count || '0', 10) || 0;
      const items = [];
      for (let i = 0; i < cnt; i++) {
        const pfx = 'item' + i + '_';
        const meta = (values[pfx + 'meta'] || '').split('|');
        const nav = (values[pfx + 'nav'] || '').split('|');
        items.push({
          id: values[pfx + 'id'] || '',
          label: values[pfx + 'label'] || '',
          source: meta[0] || 'builtin',
          type: meta[1] || 'string',
          target: meta[2] || 'weasel',
          writable: meta[3] === '1',
          overrideState: meta[4] || 'inherited',
          group: meta[5] || '',
          val: values[pfx + 'val'] || '',
          path: values[pfx + 'path'] || '',
          help: values[pfx + 'help'] || '',
          dom: values[pfx + 'dom'] || '',
          owner: nav[0] || 'general',
          subtab: nav[1] || '',
          focusItem: nav[2] || ''
        });
      }
      state.items = items;
      renderResults();
      syncFooter();
      if (!state.generalDirty) {
        setStatus('', '已加载 ' + state.totalItems + ' 项设置');
      }
      // H10: After recovery reconciliation completes via general.list, re-run
      // the active search query against the reconciled catalog!
      if (verb === 'general.list' && tag === 'reconcile_list' && state.query.trim()) {
        requestList(1, false);
      }
      return;
    }

    if (verb === 'config.draft' && (tag === 'begin' || tag === 'discard' || tag === 'text_dirty' || tag === 'text_cancel')) {
      if (values.workspace && values.workspace !== 'general' && values.workspace !== 'advanced') {
        return;
      }
      state.pendingReqs.delete(reqKey);
      if (tag === 'text_dirty') {
        if (values.ok !== '1') {
          state.textNativeDirty = false;
          if (values.code === 'draft_conflict') {
            showConflict(values.conflictOwner || 'other', values.target || state.docFilename);
          } else if (values.code === 'recovery_required') {
            state.textRecoveryRequired = true;
            showAlert('is-recovery', '需要手动核对并恢复配置', CODE_TEXT.recovery_required, values.backupDisplay || '', true);
          }
          syncFooter();
        }
        return;
      }
      if (tag === 'text_cancel') {
        return;
      }
      if (tag === 'begin') {
        if (values.ok !== '1') {
          const failedPending = state.pendingEdit;
          state.pendingEdit = null;
          if (values.code === 'recovery_required' || values.recoveryRequired === '1') {
            const lockedKey = values.recoveryTarget ||
              makeGeneralTargetKey(failedPending && failedPending.item ? failedPending.item.target : 'weasel');
            state.generalRecoveryTargets.add(lockedKey);
            state.generalRecoveryAlertTarget = lockedKey;
            showAlert('is-recovery',
              '需要手动恢复配置（' + formatTargetDisplayName(lockedKey) + '）',
              CODE_TEXT.recovery_required, values.backupDisplay || '', true);
            renderResults();
            syncFooter();
          } else if (values.code === 'draft_conflict') {
            showConflict(values.conflictOwner || 'other', values.target || '');
          } else {
            showAlert('is-warn', '配置版本已过期', CODE_TEXT.conflict, '', true);
          }
          return;
        }
        showConflict('', '');
        state.generalDraftToken = values.draft || '';
        state.generalDraftTarget = values.target || '';
        const pending = state.pendingEdit;
        state.pendingEdit = null;
        if (pending) {
          beginOrSetDescriptor(pending.item, pending.value);
        }
      } else if (tag === 'discard') {
        state.generalDraftToken = '';
        state.generalDraftTarget = '';
        state.generalDirty = false;
        notifyDirty();
        syncFooter();
        setStatus('', '已撤销未保存修改');
        consumePendingSchema();
        requestList(state.page, true);
      }
      return;
    }

    if (verb === 'config.updated' && tag === 'set') {
      if (values.workspace && values.workspace !== 'general') return;
      state.pendingReqs.delete(reqKey);
      if (values.ok !== '1') {
        if (values.code === 'recovery_required') {
          const lockedKey = values.recoveryTarget ||
            makeGeneralTargetKey(state.generalDraftTarget || 'weasel');
          state.generalRecoveryTargets.add(lockedKey);
          state.generalRecoveryAlertTarget = lockedKey;
          showAlert('is-recovery',
            '需要手动恢复配置（' + formatTargetDisplayName(lockedKey) + '）',
            CODE_TEXT.recovery_required, values.backupDisplay || '', true);
          renderResults();
          syncFooter();
        }
        setStatus('error', values.diagnostic || CODE_TEXT.validation_failed);
        return;
      }
      state.generalDirty = true;
      for (const it of state.items) {
        if (it.id === values.item) it.val = values.value || '';
      }
      renderResults();
      notifyDirty();
      syncFooter();
      setStatus('', '已修改（' + state.generalDraftTarget + '.custom.yaml，未保存）');
      return;
    }

    if (verb === 'text.document') {
      if (tag) state.pendingReqs.delete(reqKey);
      // M10: Ignore stale/out-of-order text.document responses!
      if (!reqKey || String(state.textLoadRequestId) !== String(reqKey)) {
        return;
      }
      if (values.ok !== '1') {
        // M1: Cleanly clear textLoading so reload stays enabled, while keeping
        // docEditable=false so stale textarea text remains read-only!
        state.textLoading = false;
        state.textLoadRequestId = 0;
        state.docLoaded = false;
        state.docEditable = false;
        state.docToken = '';
        state.docRevision = '';
        syncFooter();
        setStatus('error', values.diagnostic || '读取文件失败');
        return;
      }
      state.docLoaded = true;
      state.docToken = values.document || '';
      state.activeDocTarget = values.target || state.textTarget;
      state.activeDocSchemaId = state.activeDocTarget === 'schema'
        ? (values.schema || state.schemaId || '')
        : '';
      state.docFilename = values.filename || '';
      state.docRevision = values.revision || '';
      state.docEditable = values.editable === '1';
      state.docOversized = values.oversized === '1';
      state.docManaged = values.managed === '1';
      state.docBom = values.bom === '1';
      state.docEol = values.eol || 'CRLF';
      state.docLockedBy = values.lockedBy || '';
      state.textRecoveryRequired = values.recoveryRequired === '1';
      state.textConflict = false;
      state.textNativeDirty = false;
      state.readChunks = [];

      el('gn-text-meta-enc').textContent = (state.docBom ? 'UTF-8 BOM · ' : 'UTF-8 · ') + state.docEol;
      el('gn-text-managed-warn').hidden = !state.docManaged;
      if (el('gn-text-mixed-eol-warn')) {
        el('gn-text-mixed-eol-warn').hidden = (state.docEol !== 'MIXED');
        if (el('gn-text-normalize-eol')) el('gn-text-normalize-eol').checked = false;
      }
      el('gn-text-oversized-banner').hidden = !state.docOversized;
      showConflict(state.docLockedBy, state.docFilename);
      if (state.textRecoveryRequired) {
        showAlert('is-recovery', '需要手动核对并恢复配置', CODE_TEXT.recovery_required, values.backupDisplay || '', true);
      }

      const ta = el('gn-editor-textarea');
      if (values.initialInvalid === '1') {
        showValidationBar(parseInt(values.errorLine || '0', 10), parseInt(values.errorCol || '0', 10),
          values.errorDiag || '当前文件存在语法错误，修正后点击“保存并部署”即可修复并保留备份。', false);
      }

      const byteCount = parseInt(values.bytes || '0', 10) || 0;
      if (state.docOversized || byteCount === 0) {
        state.textLoading = false;
        ta.value = '';
        state.docOriginalText = '';
        state.textDirty = false;
        notifyDirty();
        renderEditorOverlay();
        syncFooter();
        setStatus('', state.docOversized ? '文件超限，已切换只读视图' : ('已打开 ' + state.docFilename + '（空白新文件）'));
      } else {
        syncFooter();
        state.textReadRequestId = post('text.read', { document: state.docToken, offset: '0' }, 'text_read');
      }
      return;
    }

    if (verb === 'text.part') {
      if (tag) state.pendingReqs.delete(reqKey);
      // M10: Ignore stale/out-of-order text.part responses that do NOT match
      // the active textReadRequestId!
      if (!reqKey || String(state.textReadRequestId) !== String(reqKey)) {
        return;
      }
      // M1: Handle active chunked text.read failure cleanly — clear textLoading
      // so reload remains clickable while keeping textarea read-only!
      if (values.ok !== '1' || (values.document && values.document !== state.docToken)) {
        state.textLoading = false;
        state.textReadRequestId = 0;
        state.docLoaded = false;
        state.docEditable = false;
        state.docToken = '';
        state.docRevision = '';
        state.readChunks = [];
        syncFooter();
        setStatus('error', values.diagnostic || '读取文件内容失败，请重新载入。');
        return;
      }
      if (values.data) state.readChunks.push(base64UrlToBytes(values.data));
      if (values.done === '1') {
        const total = state.readChunks.reduce((a, b) => a + b.length, 0);
        const merged = new Uint8Array(total);
        let off = 0;
        for (const c of state.readChunks) { merged.set(c, off); off += c.length; }
        let start = 0;
        if (merged.length >= 3 && merged[0] === 0xEF && merged[1] === 0xBB && merged[2] === 0xBF) {
          start = 3;
        }
        const rawDecoded = new TextDecoder('utf-8').decode(merged.subarray(start));
        const text = normalizeDecodedText(rawDecoded);
        state.textLoading = false;
        state.textReadRequestId = 0;
        el('gn-editor-textarea').value = text;
        state.docOriginalText = text;
        state.textDirty = false;
        state.textNativeDirty = false;
        notifyDirty();
        renderEditorOverlay();
        syncFooter();
        setStatus('', '已加载 ' + state.docFilename);
      } else {
        state.textReadRequestId = post('text.read', { document: state.docToken, offset: values.nextOffset || '0' }, 'text_read');
      }
      return;
    }

    if (verb === 'text.upload') {
      if (tag) state.pendingReqs.delete(reqKey);
      if (values.ok !== '1') {
        state.uploadQueue = null;
        if (values.code === 'recovery_required') {
          state.textRecoveryRequired = true;
          showAlert('is-recovery', '需要手动核对并恢复配置', CODE_TEXT.recovery_required, values.backupDisplay || '', true);
          syncFooter();
        } else if (values.code === 'draft_conflict') {
          showConflict(values.conflictOwner || 'other', state.docFilename);
        } else {
          setStatus('error', values.diagnostic || CODE_TEXT.conflict);
        }
        return;
      }
      if (!state.uploadQueue) return;
      state.uploadQueue.uploadToken = values.upload || state.uploadQueue.uploadToken;
      state.uploadQueue.offset = parseInt(values.nextOffset || '0', 10) || 0;
      if (values.complete === '1') {
        post('text.validate', { upload: state.uploadQueue.uploadToken }, 'text_validate');
      } else {
        sendNextUploadChunk();
      }
      return;
    }

    if (verb === 'text.validation') {
      if (tag) state.pendingReqs.delete(reqKey);
      const q = state.uploadQueue;
      if (values.ok !== '1') {
        const line = parseInt(values.line || '0', 10) || 0;
        const col = parseInt(values.column || '0', 10) || 0;
        showValidationBar(line, col, values.diagnostic || CODE_TEXT.validation_failed, false);
        setStatus('error', '语法存在错误，尚未写入磁盘');
        if (q && q.uploadToken) post('text.cancel', { upload: q.uploadToken }, 'text_cancel');
        state.uploadQueue = null;
        return;
      }
      showValidationBar(0, 0, '', true);
      if (!q) return;

      if (q.mode === 'validate') {
        setStatus('ok', 'YAML 语法与 librime 预解析均已通过（尚未写入磁盘）。');
        post('text.cancel', { upload: q.uploadToken }, 'text_cancel');
        state.uploadQueue = null;
        return;
      }

      if (values.emptyWarning === '1' && !q.confirmEmpty) {
        el('gn-empty-confirm-box').hidden = false;
        setStatus('warn', '请确认是否清空现有自定义配置。');
        post('text.cancel', { upload: q.uploadToken }, 'text_cancel');
        state.uploadQueue = null;
        return;
      }

      state.busy = true;
      state.lastSubmittedText = q.submittedText;
      state.lastSubmittedRawText = q.submittedRawText;
      syncFooter();
      setStatus('', '语法通过，正在备份并部署 ' + state.docFilename + '…');
      const applyFields = {
        upload: q.uploadToken,
        revision: state.docRevision,
        validation: values.validation || '',
        confirm: '1',
        confirmEmpty: q.confirmEmpty ? '1' : '0',
        confirmMixedEol: q.confirmMixedEol ? '1' : '0',
        target: q.target || state.activeDocTarget || state.textTarget
      };
      if (applyFields.target === 'schema' && (q.schema || state.activeDocSchemaId)) {
        applyFields.schema = q.schema || state.activeDocSchemaId;
      }
      post('text.apply', applyFields, 'text_apply');
      return;
    }

    if (verb === 'config.result' && (values.operation === 'general.apply' || values.operation === 'text.apply')) {
      if (tag) state.pendingReqs.delete(reqKey);
      state.busy = false;
      state.uploadQueue = null;
      const ok = values.ok === '1';
      const code = values.code || (ok ? 'ok' : 'deploy_failed_rolled_back');
      const isRecovery = (values.recoveryRequired === '1' || code === 'recovery_required');
      const isPostPublishConflict = (values.postPublishConflict === '1');
      const text = CODE_TEXT[code] || values.diagnostic || code;

      if (values.operation === 'general.apply') {
        const appliedTarget = state.generalDraftTarget;
        if (ok && isPostPublishConflict) {
          state.generalDraftToken = '';
          state.generalDraftTarget = '';
          state.generalDirty = false;
          if (appliedTarget) state.revisions[appliedTarget] = '';
          if (consumePendingSchema()) {
            state.loaded = false;
          }
          notifyDirty();
          const warnMsg = '部署已完成，但目标文件随后被外部修改，请先重新载入磁盘状态后再继续编辑。';
          setStatus('warn', warnMsg);
          showAlert('is-warn', '部署后检测到外部修改', warnMsg, '', true);
        } else if (ok) {
          state.generalDraftToken = '';
          state.generalDraftTarget = '';
          state.generalDirty = false;
          notifyDirty();
          setStatus(code === 'saved_pending_reload' || code === 'reload_failed' ? 'warn' : (code === 'unchanged' ? '' : 'ok'), text);
          hideAlert();
          consumePendingSchema();
          requestList(state.page, true);
        } else {
          if (isRecovery) {
            const lockedKey = values.recoveryTarget || makeGeneralTargetKey(appliedTarget || 'weasel');
            state.generalRecoveryTargets.add(lockedKey);
            state.generalRecoveryAlertTarget = lockedKey;
            state.generalDraftToken = '';
            state.generalDraftTarget = '';
            state.generalDirty = false;
            notifyDirty();
            renderResults();
          }
          setStatus('error', text);
          const kind = isRecovery ? 'is-recovery' : (code === 'conflict' ? 'is-warn' : 'is-error');
          showAlert(kind, isRecovery ? ('需要手动恢复配置（' + formatTargetDisplayName(state.generalRecoveryAlertTarget) + '）') : '保存或部署未成功', text, values.backupDisplay || '', kind !== 'is-error');
        }
      } else {
        // H2: NEVER update state.docRevision on conflict, post-publish conflict, or recovery_required!
        if (ok && !isPostPublishConflict && values.revision) {
          state.docRevision = values.revision;
        } else if (!ok && code !== 'conflict' && !isRecovery && values.revision) {
          state.docRevision = values.revision;
        }

        if (ok && isPostPublishConflict) {
          // H2: Deploy finished, but file was modified externally right after
          // publish. Do NOT bind submitted text as clean or issue writable rev!
          state.lastSubmittedText = null;
          state.lastSubmittedRawText = null;
          state.docRevision = '';
          state.textConflict = true;
          state.textRecoveryRequired = false;
          state.textNativeDirty = false;
          notifyDirty();
          renderEditorOverlay();
          const warnMsg = '部署已完成，但目标文件随后被外部修改。为防止覆盖外部变更，请先重新载入磁盘状态后再继续编辑。';
          setStatus('warn', warnMsg);
          showAlert('is-warn', '部署后检测到外部修改，请先重新载入', warnMsg, '', true);
        } else if (ok) {
          // M2: Compare against the exact submitted text snapshot so edits made
          // while upload/deploy was in flight are NOT marked clean!
          const submitted = (state.lastSubmittedText !== null && state.lastSubmittedText !== undefined)
            ? state.lastSubmittedText
            : el('gn-editor-textarea').value;
          state.docOriginalText = submitted;
          state.lastSubmittedText = null;
          state.lastSubmittedRawText = null;
          state.textConflict = false;
          state.textRecoveryRequired = false;
          if (state.docEol === 'MIXED' && code !== 'unchanged') {
            state.docEol = 'CRLF';
            el('gn-text-meta-enc').textContent = (state.docBom ? 'UTF-8 BOM · ' : 'UTF-8 · ') + state.docEol;
            if (el('gn-text-mixed-eol-warn')) el('gn-text-mixed-eol-warn').hidden = true;
            if (el('gn-text-normalize-eol')) el('gn-text-normalize-eol').checked = false;
          }

          const currentText = el('gn-editor-textarea').value;
          state.textDirty = (currentText !== state.docOriginalText);
          state.textNativeDirty = false;
          if (state.textDirty) {
            syncTextNativeDirty(true);
          }
          notifyDirty();
          renderEditorOverlay();
          setStatus(code === 'saved_pending_reload' || code === 'reload_failed' ? 'warn' : (code === 'unchanged' ? '' : 'ok'), text);
          hideAlert();

          // Complete pending switch/reload action if triggered from dirty guard
          if (!state.textDirty && state.pendingTextAction) {
            const act = state.pendingTextAction;
            state.pendingTextAction = null;
            openTextDocument(act.target, {
              schemaId: act.schemaId || '',
              reconcile: Boolean(act.reconcile)
            });
          }
        } else {
          state.lastSubmittedText = null;
          state.lastSubmittedRawText = null;
          if (isRecovery) {
            state.textRecoveryRequired = true;
          } else if (code === 'conflict') {
            state.textConflict = true;
          }
          // Preserve user's attempted draft in editor for correction/reconciliation!
          setStatus('error', text);
          const kind = isRecovery ? 'is-recovery' : (code === 'conflict' ? 'is-warn' : 'is-error');
          showAlert(kind, isRecovery ? '需要手动核对并恢复配置' : (code === 'conflict' ? '外部修改冲突，请先重新载入' : '部署失败，已保留当前草稿'),
            text, values.backupDisplay || '', true);
        }
      }
      syncFooter();
    }
  }

  // ---------------------------------------------------------------------------
  // DOM Event Wiring
  // ---------------------------------------------------------------------------
  const subnav = document.querySelector('#general-root .cfg-subnav');
  if (subnav) {
    subnav.addEventListener('click', (e) => {
      const btn = e.target.closest('[role="tab"][data-subtab]');
      if (btn) switchSubtab(btn.dataset.subtab);
    });
    subnav.addEventListener('keydown', (e) => {
      const tabs = [el('gn-subtab-search'), el('gn-subtab-text')].filter(Boolean);
      const cur = tabs.indexOf(document.activeElement);
      if (cur < 0) return;
      let next = -1;
      if (e.key === 'ArrowRight' || e.key === 'ArrowLeft') next = (cur + 1) % tabs.length;
      else if (e.key === 'Home') next = 0;
      else if (e.key === 'End') next = tabs.length - 1;
      if (next >= 0) {
        e.preventDefault();
        switchSubtab(tabs[next].dataset.subtab, { focus: true });
      }
    });
  }

  el('gn-search-input').addEventListener('input', (e) => {
    state.query = e.target.value || '';
    el('gn-search-clear').hidden = !state.query;
    if (state.searchTimer) clearTimeout(state.searchTimer);
    state.searchTimer = setTimeout(() => requestList(1, false), 90);
  });
  function clearSearch() {
    state.query = '';
    el('gn-search-input').value = '';
    el('gn-search-clear').hidden = true;
    requestList(1, false);
  }
  el('gn-search-clear').addEventListener('click', clearSearch);
  el('gn-empty-clear').addEventListener('click', clearSearch);
  el('gn-empty-open-text').addEventListener('click', () => switchSubtab('text'));

  el('gn-group-chips').addEventListener('click', (e) => {
    const chip = e.target.closest('.gn-chip');
    if (!chip) return;
    state.group = chip.dataset.group || 'all';
    for (const b of document.querySelectorAll('#gn-group-chips .gn-chip')) {
      b.setAttribute('aria-pressed', b === chip ? 'true' : 'false');
    }
    requestList(1, false);
  });
  el('gn-prev-page').addEventListener('click', () => { if (state.page > 1) requestList(state.page - 1, false); });
  el('gn-next-page').addEventListener('click', () => { if (state.page < state.totalPages) requestList(state.page + 1, false); });

  el('gn-discard-btn').addEventListener('click', () => {
    if (!state.generalDraftToken || state.busy) return;
    post('config.discard', { draft: state.generalDraftToken }, 'discard');
  });
  el('gn-apply-btn').addEventListener('click', () => {
    if (!state.generalDraftToken || state.busy) return;
    const rev = state.revisions[state.generalDraftTarget] || '';
    state.busy = true;
    syncFooter();
    setStatus('', '正在保存并部署配置…');
    post('general.apply', { draft: state.generalDraftToken, revision: rev, confirm: '1' }, 'apply');
  });

  el('gn-text-target').addEventListener('change', (e) => requestTextOpenOrGuard('switch', e.target.value));
  const ta = el('gn-editor-textarea');
  ta.addEventListener('compositionstart', () => { state.isComposing = true; });
  ta.addEventListener('compositionend', () => {
    state.isComposing = false;
    state.textDirty = (ta.value !== state.docOriginalText);
    syncTextNativeDirty(state.textDirty);
    notifyDirty();
    renderEditorOverlay();
    syncFooter();
  });
  ta.addEventListener('input', () => {
    state.textDirty = (ta.value !== state.docOriginalText);
    if (state.errorLine > 0) showValidationBar(0, 0, '', true);
    syncTextNativeDirty(state.textDirty);
    notifyDirty();
    renderEditorOverlay();
    syncFooter();
  });
  if (el('gn-text-normalize-eol')) {
    el('gn-text-normalize-eol').addEventListener('change', () => {
      syncFooter();
      if (el('gn-text-dirty-guard') && !el('gn-text-dirty-guard').hidden) {
        const mixedNeedsConfirm = (state.docEol === 'MIXED') && !el('gn-text-normalize-eol').checked;
        el('gn-dirty-guard-save').disabled = state.busy || state.textConflict ||
          state.textRecoveryRequired || mixedNeedsConfirm;
      }
    });
  }
  ta.addEventListener('scroll', () => {
    el('gn-editor-highlight').scrollTop = ta.scrollTop;
    el('gn-editor-highlight').scrollLeft = ta.scrollLeft;
    el('gn-editor-gutter').scrollTop = ta.scrollTop;
  });

  el('gn-val-jump').addEventListener('click', jumpToErrorLine);
  el('gn-text-reload-btn').addEventListener('click', () => requestTextOpenOrGuard('reload', state.activeDocTarget || state.textTarget, { schemaId: state.activeDocSchemaId || state.schemaId }));
  if (el('gn-dirty-guard-save')) {
    el('gn-dirty-guard-save').addEventListener('click', () => {
      el('gn-text-dirty-guard').hidden = true;
      startChunkedUpload('apply', false);
    });
  }
  if (el('gn-dirty-guard-discard')) {
    el('gn-dirty-guard-discard').addEventListener('click', () => {
      el('gn-text-dirty-guard').hidden = true;
      const act = state.pendingTextAction;
      state.pendingTextAction = null;
      state.textDirty = false;
      syncTextNativeDirty(false);
      notifyDirty();
      openTextDocument(act ? act.target : (state.activeDocTarget || state.textTarget), {
        schemaId: act ? (act.schemaId || '') : (state.activeDocSchemaId || state.schemaId),
        reconcile: act ? Boolean(act.reconcile) : true
      });
    });
  }
  if (el('gn-dirty-guard-cancel')) {
    el('gn-dirty-guard-cancel').addEventListener('click', () => {
      el('gn-text-dirty-guard').hidden = true;
      state.pendingTextAction = null;
      if (el('gn-text-target')) el('gn-text-target').value = state.activeDocTarget || state.textTarget;
      if (state.activeDocTarget === 'schema' && state.activeDocSchemaId) {
        updateSchemaOptionLabel(state.activeDocSchemaId, '');
      }
    });
  }
  el('gn-text-validate-btn').addEventListener('click', () => startChunkedUpload('validate', false));
  el('gn-text-apply-btn').addEventListener('click', () => startChunkedUpload('apply', false));
  el('gn-empty-confirm-ok').addEventListener('click', () => startChunkedUpload('apply', true));
  el('gn-empty-confirm-cancel').addEventListener('click', () => { el('gn-empty-confirm-box').hidden = true; });

  el('gn-conflict-goto').addEventListener('click', () => {
    if (window.HareShell && state.conflictOwner) {
      window.HareShell.switchTab(state.conflictOwner);
    }
  });
  el('gn-conflict-refresh').addEventListener('click', () => {
    showConflict('', '');
    if (state.subtab === 'text') {
      requestTextOpenOrGuard('reload', state.activeDocTarget || state.textTarget, {
        schemaId: state.activeDocSchemaId || state.schemaId
      });
    } else {
      requestList(state.page, true);
    }
  });
  el('gn-alert-reload').addEventListener('click', () => {
    if (state.subtab === 'text') {
      if (!state.textDirty) hideAlert();
      requestTextOpenOrGuard('reload', state.activeDocTarget || state.textTarget, {
        schemaId: state.activeDocSchemaId || state.schemaId,
        reconcile: true
      });
    } else {
      hideAlert();
      // H10: Reconcile ONLY the single target currently requiring recovery!
      const singleTarget = state.generalRecoveryAlertTarget ||
        (state.generalRecoveryTargets.size > 0
          ? state.generalRecoveryTargets.values().next().value
          : '');
      if (singleTarget) {
        requestList(1, true, { reconcile: true, reconcileTarget: singleTarget });
      } else {
        requestList(1, true);
      }
    }
  });
  el('gn-alert-dismiss').addEventListener('click', hideAlert);

  // M1 & M10: Synchronize active schema when changed in Plugins workspace
  window.addEventListener('hare:plugins-schema-changed', (e) => {
    const nextSchema = (e && e.detail && e.detail.schema) || '';
    handleActiveSchemaChange(nextSchema);
  });

  window.addEventListener('hare:dirty-change', (e) => {
    if (!e || !e.detail || e.detail.dirty) return;
    const tab = e.detail.tab || '';
    if (!tab) return;
    if (state.conflictOwner && tab === state.conflictOwner) {
      showConflict('', '');
    }
    if (state.docLockedBy && state.docLockedBy === tab) {
      state.docLockedBy = '';
      syncFooter();
      if (state.subtab === 'text' && !state.textDirty) {
        openTextDocument(state.activeDocTarget || state.textTarget, {
          schemaId: state.activeDocSchemaId || state.schemaId,
          reconcile: false
        });
      } else if (!state.textDirty) {
        state.docLoaded = false;
      }
    }
  });

  // Keyboard shortcuts: Ctrl+F focuses search in 通用设置; Ctrl+S saves in 高级文本
  window.addEventListener('keydown', (e) => {
    if (state.activeTopTab !== 'general') return;
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'f' && state.subtab === 'search') {
      e.preventDefault();
      const inp = el('gn-search-input');
      if (inp) { inp.focus(); inp.select(); }
    } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 's' && state.subtab === 'text') {
      e.preventDefault();
      if (!el('gn-text-apply-btn').disabled) startChunkedUpload('apply', false);
    }
  });

  window.HareGeneralWorkspace = { switchSubtab, openTextDocument };

  if (window.HareShell) {
    window.HareShell.onTabActivate('__any__', (tab) => {
      state.activeTopTab = tab;
      syncFooter();
    });
    window.HareShell.onTabActivate('general', () => {
      state.activeTopTab = 'general';
      syncFooter();
      if (state.subtab === 'search') {
        if (!state.loaded) requestList(1, false);
      } else if (!state.docLoaded) {
        openTextDocument(state.textTarget);
      }
    });
    window.HareShell.registerDirtyGuard('general', () => state.generalDirty || state.textDirty);
    window.HareShell.onGlobalBusy((on) => {
      state.busy = Boolean(on);
      syncFooter();
    });
  }

  if (window.chrome && window.chrome.webview) {
    window.chrome.webview.addEventListener('message', (event) => handleHostMessage(event.data));
  }
})();
