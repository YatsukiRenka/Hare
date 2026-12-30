// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka
(function () {
  'use strict';

  const US = '\u001f';
  const el = (id) => document.getElementById(id);

  const STATUS_TEXT = {
    ok: '已保存并完成部署，新配置已生效。',
    unchanged: '当前配置与已生效内容一致，无需写入或部署。',
    saved_pending_reload: '配置已保存并部署，但未检测到正在运行的紫毫输入法服务；待服务启动后生效。',
    busy: '另一项部署、保存、导入或云同步任务正在运行，请等待完成后重试。',
    conflict: '目标配置文件或方案源码已被外部修改。当前草稿已保留，请核对或重新载入后再保存。',
    base_file_conflict: '检测到用户目录存在旧版基础配置（default.yaml 或 weasel.yaml 的 config_version 低于共享目录），继续部署会被 Rime 移入 trash；请移除旧副本改用 *.custom.yaml 或提高其 config_version 后重试。',
    unsupported_yaml: '现有自定义 YAML 包含暂不支持自动改写的结构（如别名、合并键或重叠路径），原文件未改动。',
    validation_failed: '配置未通过校验（例如尝试禁用最后一个可用翻译器或越界值），请修正后重试。',
    backup_failed: '写入前创建备份失败，已中止操作，原配置文件未被改动。',
    maintenance_failed: '无法安全通知紫毫输入法进入维护模式（服务无响应），请重启输入法服务后重试。',
    deploy_failed_rolled_back: '部署校验失败，已自动回滚并恢复原有配置；当前编辑草稿已保留供修正。',
    deploy_failed: '重新部署失败，未改动任何自定义配置文件。',
    reload_failed: '新配置已部署生效，但通知输入法服务恢复失败；请手动重启紫毫输入法。',
    recovery_required: '部署或自动回滚未能完整收尾，已停止自动写入。请先保留并核对下方显示的备份路径后手动恢复。',
    read_failed: '无法生成安全的会话校验令牌，请刷新状态后重试。',
    schema_open_failed: '无法读取所选方案的已部署配置，请先重新部署后再试。',
    schema_not_enabled: '所选方案当前未启用，请刷新方案列表。'
  };

  const REASON_TEXT = {
    conditional_declaration: '条件声明（只读）',
    stale_managed_ownership: '方案源码已升级，需先核对托管记录',
    overlapping_pipeline_patch: '存在手动管线改写（只读）',
    overlapping_switches_patch: '存在手动开关改写（只读）',
    unsupported_yaml: '自定义 YAML 暂不支持自动改写',
    unsupported_switch_declaration: '开关声明格式不支持自动编辑'
  };

  const PIPELINE_LABEL = {
    processor: 'Processor',
    filter: 'Filter',
    translator: 'Translator'
  };

  const PIPELINE_GROUP = {
    processor: 'Processors（处理器）',
    filter: 'Filters（滤镜）',
    translator: 'Translators（翻译器）'
  };

  const state = {
    nextReq: 10000,
    pendingReqs: new Map(),
    pendingFocusItem: '',
    schema: '',
    targetFile: '',
    revision: '',
    draftToken: '',
    dirtyCount: 0,
    loading: false,
    applying: false,
    globalBusy: false,
    symbolsDirty: false,
    filter: 'all', // all | switch | processor | filter | translator
    query: '',
    counts: { sw: 0, proc: 0, filt: 0, trans: 0, lua: 0 },
    staleOwnership: false,
    unsupportedYaml: false,
    ownershipDiag: '',
    recoveryRequired: false,
    swPage: 1,
    swTotalPages: 1,
    swTotalItems: 0,
    swItems: [],
    luaPage: 1,
    luaTotalPages: 1,
    luaTotalItems: 0,
    luaItems: [],
    expanded: {}, // item_id -> detail object | 'loading'
    pendingEditsQueue: [], // queued { item, value } while plugins.begin is in flight
    beginInFlight: false,
    pairedWarning: false,
    alertLevel: '',
    alertTitle: '',
    alertDesc: '',
    backupDisplay: '',
    showReload: false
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

  function postPlugin(verb, fields, tag) {
    const wv = window.chrome && window.chrome.webview;
    if (!wv) return 0;
    const req = (window.HareShell && typeof window.HareShell.nextRequestId === 'function')
      ? window.HareShell.nextRequestId()
      : (state.nextReq++);
    state.pendingReqs.set(String(req), tag || verb);
    wv.postMessage(encodeMsg(verb, Object.assign({ request: req }, fields || {})));
    return req;
  }

  function isDirty() {
    return state.dirtyCount > 0;
  }

  function notifyCatalogDirty() {
    window.dispatchEvent(new CustomEvent('hare:plugin-catalog-dirty', {
      detail: {
        dirty: isDirty(),
        count: state.dirtyCount,
        schema: state.schema,
        targetFile: state.targetFile
      }
    }));
  }

  function setAlert(level, title, desc, backupDisplay, showReload) {
    state.alertLevel = level || '';
    state.alertTitle = title || '';
    state.alertDesc = desc || '';
    state.backupDisplay = backupDisplay || '';
    state.showReload = Boolean(showReload);
    renderAlert();
  }

  function renderAlert() {
    const banner = el('pcat-alert-banner');
    if (!banner) return;
    if (!state.alertLevel) {
      banner.hidden = true;
      return;
    }
    banner.hidden = false;
    banner.className = 'cfg-banner ' + (
      state.alertLevel === 'recovery' ? 'is-recovery'
        : (state.alertLevel === 'error' ? 'is-error' : 'is-warn')
    );
    el('pcat-alert-title').textContent = state.alertTitle;
    el('pcat-alert-desc').textContent = state.alertDesc;
    const bakWrap = el('pcat-backup-wrap');
    if (state.backupDisplay) {
      bakWrap.hidden = false;
      el('pcat-backup-path').textContent = state.backupDisplay;
    } else {
      bakWrap.hidden = true;
      el('pcat-backup-path').textContent = '';
    }
    el('pcat-alert-actions').hidden = !state.showReload;
  }

  function renderConflictBanner() {
    const banner = el('pcat-conflict-banner');
    if (!banner) return;
    if (!state.symbolsDirty) {
      banner.hidden = true;
      return;
    }
    banner.hidden = false;
    const fname = state.targetFile || (state.schema ? state.schema + '.custom.yaml' : '自定义配置');
    el('pcat-conflict-title').textContent = '目标文件存在未保存草稿（只读保护）';
    el('pcat-conflict-desc').textContent =
      '「符号候选」中存在针对 ' + fname + ' 的未保存修改。为防止覆盖草稿，下方开关与 Lua 组件编辑区暂为只读。';
  }

  function renderCountsAndFilter() {
    const total = state.counts.sw + state.counts.lua;
    el('pcat-cnt-all').textContent = String(total);
    el('pcat-cnt-switch').textContent = String(state.counts.sw);
    el('pcat-cnt-proc').textContent = String(state.counts.proc);
    el('pcat-cnt-filt').textContent = String(state.counts.filt);
    el('pcat-cnt-trans').textContent = String(state.counts.trans);
    el('pcat-switches-badge').textContent = state.swTotalItems + ' 项';
    el('pcat-lua-badge').textContent = state.luaTotalItems + ' 项';

    document.querySelectorAll('#plugins-filter-bar .pcat-chip').forEach((btn) => {
      const active = btn.dataset.filter === state.filter;
      btn.classList.toggle('is-active', active);
      btn.setAttribute('aria-pressed', active ? 'true' : 'false');
    });

    el('plugins-switches-section').hidden =
      state.filter !== 'all' && state.filter !== 'switch';
    el('plugins-lua-section').hidden = state.filter === 'switch';
  }

  function controlsDisabled() {
    return state.loading || state.applying || state.globalBusy ||
      state.symbolsDirty || state.recoveryRequired || !state.revision;
  }

  function renderSwitches() {
    const list = el('pcat-switches-list');
    const empty = el('pcat-switches-empty');
    const pager = el('pcat-switches-pager');
    if (!list) return;
    list.textContent = '';

    if (!state.swItems.length) {
      empty.hidden = false;
      empty.textContent = state.query
        ? '没有匹配当前关键词的方案开关。'
        : '当前方案未声明可管理的方案开关。';
      pager.hidden = true;
      return;
    }
    empty.hidden = true;

    const disabledAll = controlsDisabled();
    for (const item of state.swItems) {
      const row = document.createElement('div');
      row.className = 'pcat-row';

      const main = document.createElement('div');
      main.className = 'pcat-row-main';

      const titleLine = document.createElement('div');
      titleLine.className = 'pcat-row-title-line';
      const title = document.createElement('span');
      title.className = 'pcat-row-title';
      title.textContent = item.label || item.name || item.id;
      titleLine.appendChild(title);

      if (item.name && item.name !== item.label) {
        const code = document.createElement('code');
        code.className = 'plugins-code-inline';
        code.textContent = item.name;
        titleLine.appendChild(code);
      }

      if (item.swKind === 'radio') {
        const rb = document.createElement('span');
        rb.className = 'cfg-badge';
        rb.textContent = '单选组';
        titleLine.appendChild(rb);
      }
      if (item.persisted) {
        const pb = document.createElement('span');
        pb.className = 'cfg-badge is-warn';
        pb.textContent = '记忆运行态';
        titleLine.appendChild(pb);
      }
      if (!item.writable) {
        const ro = document.createElement('span');
        ro.className = 'cfg-badge is-warn';
        ro.textContent = '只读';
        titleLine.appendChild(ro);
      }
      main.appendChild(titleLine);

      const sub = document.createElement('div');
      sub.className = 'pcat-row-sub';
      if (!item.writable && item.reason) {
        sub.textContent = REASON_TEXT[item.reason] || item.reason;
      } else if (item.states.length) {
        sub.textContent = '状态标签：' + item.states.join(' / ');
      } else {
        sub.textContent = '默认 reset 行为控制';
      }
      main.appendChild(sub);

      const ctrl = document.createElement('div');
      ctrl.className = 'pcat-row-ctrl';
      if (item.swKind === 'binary' || item.swKind === 'radio') {
        const sel = document.createElement('select');
        sel.className = 'pcat-sw-select';
        sel.dataset.focusItem = item.id;
        sel.setAttribute('aria-label', (item.label || item.name || item.id) + ' 默认状态');

        const optInherit = document.createElement('option');
        optInherit.value = 'inherit';
        optInherit.textContent = '继承方案默认';
        sel.appendChild(optInherit);

        if (item.swKind === 'binary') {
          const s0 = item.states[0] || '关';
          const s1 = item.states[1] || '开';
          const o0 = document.createElement('option');
          o0.value = '0';
          o0.textContent = '0 · ' + s0;
          sel.appendChild(o0);
          const o1 = document.createElement('option');
          o1.value = '1';
          o1.textContent = '1 · ' + s1;
          sel.appendChild(o1);
        } else {
          const cnt = Math.max(item.optionCount, item.states.length);
          for (let i = 0; i < cnt; i++) {
            const oi = document.createElement('option');
            oi.value = String(i);
            oi.textContent = i + ' · ' + (item.states[i] || ('选项 ' + i));
            sel.appendChild(oi);
          }
        }

        sel.value = item.value;
        sel.disabled = disabledAll || !item.writable;
        sel.addEventListener('change', () => {
          item.value = sel.value;
          enqueueDraftEdit(item.id, sel.value);
        });
        ctrl.appendChild(sel);
      } else {
        const roTxt = document.createElement('span');
        roTxt.className = 'pcat-row-sub';
        roTxt.textContent = '不支持自动编辑';
        ctrl.appendChild(roTxt);
      }

      row.appendChild(main);
      row.appendChild(ctrl);
      list.appendChild(row);
    }

    if (state.swTotalPages > 1) {
      pager.hidden = false;
      el('pcat-switches-pager-info').textContent =
        '共 ' + state.swTotalItems + ' 项 · 第 ' + state.swPage + ' / ' + state.swTotalPages + ' 页';
      el('pcat-switches-prev').disabled = state.swPage <= 1 || state.loading;
      el('pcat-switches-next').disabled = state.swPage >= state.swTotalPages || state.loading;
    } else {
      pager.hidden = true;
    }
  }

  function renderLuaComponents() {
    const list = el('pcat-lua-list');
    const empty = el('pcat-lua-empty');
    const pager = el('pcat-lua-pager');
    if (!list) return;
    list.textContent = '';

    if (!state.luaItems.length) {
      empty.hidden = false;
      empty.textContent = state.query
        ? '没有匹配当前关键词的 Lua 组件。'
        : '当前方案未声明 Lua 扩展组件。';
      pager.hidden = true;
      return;
    }
    empty.hidden = true;

    const disabledAll = controlsDisabled();
    let lastGroup = '';

    for (const item of state.luaItems) {
      if (item.kind !== lastGroup) {
        lastGroup = item.kind;
        const grp = document.createElement('div');
        grp.className = 'pcat-group-label';
        grp.textContent = PIPELINE_GROUP[item.kind] || item.kind;
        list.appendChild(grp);
      }

      const row = document.createElement('div');
      row.className = 'pcat-row' + (item.enabled ? '' : ' is-disabled');

      const main = document.createElement('div');
      main.className = 'pcat-row-main';

      const titleLine = document.createElement('div');
      titleLine.className = 'pcat-row-title-line';

      const lbl = document.createElement('label');
      lbl.className = 'pcat-lua-check';
      const cb = document.createElement('input');
      cb.type = 'checkbox';
      cb.dataset.focusItem = item.id;
      cb.checked = item.enabled;
      cb.disabled = disabledAll || !item.writable;
      cb.addEventListener('change', () => {
        item.enabled = cb.checked;
        row.classList.toggle('is-disabled', !item.enabled);
        enqueueDraftEdit(item.id, item.enabled ? '1' : '0');
      });
      const title = document.createElement('span');
      title.className = 'pcat-row-title';
      title.textContent = item.label || item.abbr || item.id;
      lbl.appendChild(cb);
      lbl.appendChild(title);
      titleLine.appendChild(lbl);

      const roleBadge = document.createElement('span');
      roleBadge.className = 'cfg-badge';
      roleBadge.textContent = PIPELINE_LABEL[item.kind] || item.kind;
      titleLine.appendChild(roleBadge);

      if (!item.enabled) {
        const disBadge = document.createElement('span');
        disBadge.className = 'cfg-badge is-warn';
        disBadge.textContent = '已停用·可恢复';
        titleLine.appendChild(disBadge);
      }
      if (item.paired) {
        const pairBadge = document.createElement('span');
        pairBadge.className = 'cfg-badge';
        pairBadge.textContent = '成对组件';
        titleLine.appendChild(pairBadge);
      }
      if (item.conditional) {
        const condBadge = document.createElement('span');
        condBadge.className = 'cfg-badge is-warn';
        condBadge.textContent = '条件声明·只读';
        titleLine.appendChild(condBadge);
      } else if (!item.writable) {
        const roBadge = document.createElement('span');
        roBadge.className = 'cfg-badge is-warn';
        roBadge.textContent = item.owner === 'stale_ownership' ? '方案升级失配' : '只读';
        titleLine.appendChild(roBadge);
      }
      main.appendChild(titleLine);

      if (!item.writable && item.reason) {
        const sub = document.createElement('div');
        sub.className = 'pcat-row-sub';
        sub.textContent = REASON_TEXT[item.reason] || item.reason;
        main.appendChild(sub);
      }

      const ctrl = document.createElement('div');
      ctrl.className = 'pcat-row-ctrl';
      const detailState = state.expanded[item.id];
      const isExpanded = Boolean(detailState);
      const btnExp = document.createElement('button');
      btnExp.type = 'button';
      btnExp.className = 'plugins-btn-compact';
      btnExp.setAttribute('aria-expanded', isExpanded ? 'true' : 'false');
      btnExp.textContent = isExpanded ? '收起表达式' : '展开表达式';
      btnExp.addEventListener('click', () => {
        if (state.expanded[item.id]) {
          delete state.expanded[item.id];
          renderLuaComponents();
        } else {
          state.expanded[item.id] = { prescription: item.abbr || '', loading: true };
          renderLuaComponents();
          if (state.schema && state.revision) {
            postPlugin('plugins.detail', {
              schema: state.schema,
              revision: state.revision,
              item: item.id
            });
          }
        }
      });
      ctrl.appendChild(btnExp);

      row.appendChild(main);
      row.appendChild(ctrl);

      if (isExpanded) {
        const box = document.createElement('div');
        box.className = 'pcat-detail-box';
        box.textContent = '表达式：' + (detailState.prescription || item.abbr || '');
        if (detailState.when) {
          const wm = document.createElement('div');
          wm.className = 'pcat-detail-meta';
          wm.textContent = '生效条件 (when)：' + detailState.when;
          box.appendChild(wm);
        }
        row.appendChild(box);
      }

      list.appendChild(row);
    }

    if (state.luaTotalPages > 1) {
      pager.hidden = false;
      el('pcat-lua-pager-info').textContent =
        '共 ' + state.luaTotalItems + ' 项 · 第 ' + state.luaPage + ' / ' + state.luaTotalPages + ' 页';
      el('pcat-lua-prev').disabled = state.luaPage <= 1 || state.loading;
      el('pcat-lua-next').disabled = state.luaPage >= state.luaTotalPages || state.loading;
    } else {
      pager.hidden = true;
    }
  }

  // M7: Scope-aware pending focus resolution so concurrent switches vs Lua
  // responses only touch & consume pendingFocusItem for their own list!
  function tryFocusPendingItem(scope) {
    if (!state.pendingFocusItem) return;
    const id = state.pendingFocusItem;
    const isSwitchId = id.startsWith('sw:');
    const isLuaId = id.startsWith('lua:');
    if (scope === 'switch' && !isSwitchId) return;
    if (scope === 'lua' && !isLuaId) return;

    const containerSelector = isSwitchId
      ? '#pcat-switches-list'
      : (isLuaId ? '#pcat-lua-list' : '#plugin-catalog-root');
    const node = document.querySelector(
      containerSelector + ' [data-focus-item="' + id + '"]'
    );
    if (node) {
      state.pendingFocusItem = '';
      if (typeof node.scrollIntoView === 'function') {
        node.scrollIntoView({ block: 'center', behavior: 'smooth' });
      }
      if (typeof node.focus === 'function') {
        node.focus();
      }
      return;
    }
    if (isSwitchId && state.swPage < state.swTotalPages) {
      state.swPage++;
      fetchSwitchesPage();
    } else if (isLuaId && state.luaPage < state.luaTotalPages) {
      state.luaPage++;
      fetchLuaPage();
    }
  }

  function renderPairedBanner() {
    const pairBanner = el('pcat-paired-banner');
    if (pairBanner) {
      pairBanner.hidden = !state.pairedWarning;
      if (state.pairedWarning) {
        el('pcat-paired-desc').textContent =
          '检测到成对的处理器 / 滤镜组件处于一开一关状态，请确认是否需要同步调整配对组件。';
      }
    }
  }

  function renderAll() {
    const root = el('plugin-catalog-root');
    if (root) {
      root.hidden = !state.schema;
    }
    renderConflictBanner();
    renderAlert();
    renderPairedBanner();
    renderCountsAndFilter();
    renderSwitches();
    renderLuaComponents();
    tryFocusPendingItem('all');
  }

  function fetchSwitchesPage() {
    if (!state.schema) return;
    postPlugin('plugins.list', {
      schema: state.schema,
      kind: 'switch',
      page: state.swPage,
      query: state.query
    }, 'list_switch');
  }

  function fetchLuaPage() {
    if (!state.schema) return;
    const luaKind = (state.filter === 'processor' || state.filter === 'filter' ||
      state.filter === 'translator') ? state.filter : 'all';
    postPlugin('plugins.list', {
      schema: state.schema,
      kind: luaKind,
      page: state.luaPage,
      query: state.query
    }, 'list_lua');
  }

  function fetchPages() {
    if (!state.schema) return;
    fetchSwitchesPage();
    fetchLuaPage();
  }

  function loadSchema(schemaId, opts) {
    if (!schemaId) {
      state.schema = '';
      state.revision = '';
      state.draftToken = '';
      state.dirtyCount = 0;
      state.swItems = [];
      state.luaItems = [];
      notifyCatalogDirty();
      renderAll();
      return;
    }
    state.schema = schemaId;
    state.revision = '';
    state.draftToken = '';
    state.dirtyCount = 0;
    state.pendingEditsQueue = [];
    state.beginInFlight = false;
    state.pairedWarning = false;
    state.recoveryRequired = false;
    state.swPage = 1;
    state.luaPage = 1;
    state.expanded = {};
    state.loading = true;
    setAlert('', '', '', '', false);
    notifyCatalogDirty();
    renderAll();
    const fields = { schema: schemaId };
    if (opts && opts.reconcile) fields.reconcile = '1';
    postPlugin('plugins.read', fields, 'read');
  }

  function enqueueDraftEdit(itemId, value) {
    if (!state.schema || !state.revision) return;
    if (state.draftToken) {
      postPlugin('plugins.set', {
        draft: state.draftToken,
        item: itemId,
        value: value
      });
      return;
    }
    state.pendingEditsQueue.push({ item: itemId, value: value });
    if (!state.beginInFlight) {
      state.beginInFlight = true;
      postPlugin('plugins.begin', {
        schema: state.schema,
        revision: state.revision
      });
    }
  }

  function discardDraft() {
    state.pendingEditsQueue = [];
    state.beginInFlight = false;
    state.pairedWarning = false;
    if (state.draftToken) {
      const tok = state.draftToken;
      state.draftToken = '';
      state.dirtyCount = 0;
      postPlugin('config.discard', { draft: tok });
    } else {
      state.dirtyCount = 0;
    }
    notifyCatalogDirty();
    fetchPages();
    renderAll();
  }

  function applyDraft() {
    if (!state.draftToken || !state.revision || !isDirty() ||
      state.applying || state.globalBusy || state.symbolsDirty) {
      return;
    }
    state.applying = true;
    setAlert('', '', '', '', false);
    const statusEl = el('plugins-status');
    if (statusEl) {
      statusEl.className = '';
      statusEl.textContent = '正在写入开关与 Lua 组件配置并重新部署…';
    }
    renderAll();
    postPlugin('plugins.apply', {
      draft: state.draftToken,
      revision: state.revision,
      confirm: '1'
    });
  }

  function handleStateMessage(values) {
    if (values.schema && state.schema && values.schema !== state.schema) return;
    state.loading = false;
    if (values.ok !== '1') {
      const code = values.code || 'schema_open_failed';
      setAlert('error', '读取插件与开关失败', STATUS_TEXT[code] || code, '', true);
      renderAll();
      return;
    }
    state.schema = values.schema || state.schema;
    state.targetFile = values.targetFile || (state.schema + '.custom.yaml');
    state.revision = values.revision || '';
    state.counts.sw = Number(values.switchCount) || 0;
    state.counts.proc = Number(values.processorCount) || 0;
    state.counts.filt = Number(values.filterCount) || 0;
    state.counts.trans = Number(values.translatorCount) || 0;
    state.counts.lua = Number(values.luaCount) || 0;
    state.staleOwnership = values.staleOwnership === '1';
    state.unsupportedYaml = values.unsupportedYaml === '1';
    state.ownershipDiag = values.diagnostic || '';

    if (state.unsupportedYaml) {
      setAlert('warn', '自定义 YAML 暂不支持自动改写', STATUS_TEXT.unsupported_yaml, '', true);
    } else if (state.staleOwnership) {
      setAlert('warn', '检测到方案源码升级或受托管记录失配',
        '当前方案源码与已保存的 Lua 停用记录不一致，已暂停受影响管线的自动改写以防错位。',
        '', true);
    } else {
      setAlert('', '', '', '', false);
    }

    fetchPages();
    renderAll();
  }

  function handleListMessage(values) {
    if (values.ok !== '1') return;
    if (values.schema && state.schema && values.schema !== state.schema) return;
    const count = Number(values.count) || 0;

    // M7: Decouple switches vs Lua DOM rendering so a concurrent sibling
    // response NEVER rebuilds and destroys a newly focused control!
    if (values.kind === 'switch') {
      state.swPage = Number(values.page) || 1;
      state.swTotalPages = Math.max(1, Number(values.totalPages) || 1);
      state.swTotalItems = Number(values.totalItems) || 0;
      const items = [];
      for (let i = 0; i < count; i++) {
        const p = 'item' + i + '_';
        const meta = (values[p + 'meta'] || '1,0,0,0,0').split(',');
        const rawStates = values[p + 'states'] || '';
        items.push({
          id: values[p + 'id'] || '',
          swKind: values[p + 'swKind'] || 'unsupported',
          name: values[p + 'name'] || '',
          label: values[p + 'label'] || '',
          states: rawStates ? rawStates.split('|') : [],
          value: values[p + 'value'] || 'inherit',
          writable: meta[0] === '1',
          persisted: meta[1] === '1',
          hasReset: meta[2] === '1',
          customOverride: meta[3] === '1',
          optionCount: Number(meta[4]) || 0,
          reason: values[p + 'reason'] || ''
        });
      }
      state.swItems = items;
      renderCountsAndFilter();
      renderSwitches();
      tryFocusPendingItem('switch');
    } else {
      state.luaPage = Number(values.page) || 1;
      state.luaTotalPages = Math.max(1, Number(values.totalPages) || 1);
      state.luaTotalItems = Number(values.totalItems) || 0;
      const items = [];
      for (let i = 0; i < count; i++) {
        const p = 'item' + i + '_';
        const flags = (values[p + 'flags'] || '1,0,0').split(',');
        items.push({
          id: values[p + 'id'] || '',
          kind: values[p + 'kind'] || 'filter',
          label: values[p + 'label'] || '',
          abbr: values[p + 'abbr'] || '',
          enabled: values[p + 'enabled'] === '1',
          owner: values[p + 'owner'] || 'active',
          writable: flags[0] === '1',
          conditional: flags[1] === '1',
          paired: flags[2] === '1',
          reason: values[p + 'reason'] || ''
        });
      }
      state.luaItems = items;
      renderCountsAndFilter();
      renderLuaComponents();
      tryFocusPendingItem('lua');
    }
  }

  function handleDetailMessage(values) {
    if (values.ok !== '1' || !values.item) return;
    if (state.expanded[values.item]) {
      state.expanded[values.item] = {
        prescription: values.prescription || '',
        when: values.when || '',
        loading: false
      };
      renderLuaComponents();
    }
  }

  function handleDraftMessage(values) {
    const reqKey = values.request || '';
    // H5: NEVER consume config.draft receipts belonging to other workspaces!
    if (!reqKey || !state.pendingReqs.has(reqKey)) return;
    if (values.workspace && values.workspace !== 'plugins') return;
    const tag = state.pendingReqs.get(reqKey);
    state.pendingReqs.delete(reqKey);

    if (tag === 'config.discard') {
      return;
    }
    state.beginInFlight = false;
    if (values.ok !== '1') {
      state.pendingEditsQueue = [];
      const code = values.code || 'conflict';
      if (code === 'recovery_required' || values.recoveryRequired === '1') {
        state.recoveryRequired = true;
        setAlert('recovery', '部署或回滚未完整收尾，需要手动恢复', STATUS_TEXT.recovery_required, values.backupDisplay || '', true);
        renderAll();
        return;
      }
      setAlert('warn', '无法开启编辑草稿', STATUS_TEXT[code] || code, '', true);
      fetchPages();
      return;
    }
    if (values.dirty === '0' && values.sequence === '0') {
      return;
    }
    state.draftToken = values.draft || '';
    const queued = state.pendingEditsQueue.slice();
    state.pendingEditsQueue = [];
    for (const q of queued) {
      postPlugin('plugins.set', {
        draft: state.draftToken,
        item: q.item,
        value: q.value
      }, 'plugins.set');
    }
  }

  function handleUpdatedMessage(values) {
    const reqKey = values.request || '';
    // H5: NEVER consume config.updated receipts belonging to other workspaces!
    if (!reqKey || !state.pendingReqs.has(reqKey)) return;
    if (values.workspace && values.workspace !== 'plugins') return;
    state.pendingReqs.delete(reqKey);

    if (values.ok !== '1') {
      const code = values.code || 'validation_failed';
      if (code === 'recovery_required') {
        state.recoveryRequired = true;
        setAlert('recovery', '部署或回滚未完整收尾，需要手动恢复', STATUS_TEXT.recovery_required, values.backupDisplay || '', true);
        renderAll();
        return;
      }
      setAlert('warn', '修改未通过校验', STATUS_TEXT[code] || (values.diagnostic || code), '', false);
      fetchPages();
      return;
    }
    state.dirtyCount = Number(values.dirtyCount) || 0;
    state.pairedWarning = values.pairedWarning === '1';
    notifyCatalogDirty();
    renderPairedBanner();
    renderAlert();
  }

  function handleResultMessage(values) {
    const reqKey = values.request || '';
    const isOurs = Boolean(reqKey && state.pendingReqs.has(reqKey));
    if (values.operation !== 'plugins.apply' && !isOurs) return;
    if (values.operation && values.operation !== 'plugins.apply') return;
    if (isOurs) state.pendingReqs.delete(reqKey);
    state.applying = false;
    const ok = values.ok === '1';
    const code = values.code || (ok ? 'ok' : 'deploy_failed_rolled_back');
    const isPostPublishConflict = values.postPublishConflict === '1';
    const msg = STATUS_TEXT[code] || code;
    const bak = values.backupDisplay || '';

    // H2: Do not advance revision on conflict, post-publish conflict, or recovery_required!
    if (ok && !isPostPublishConflict && values.revision) state.revision = values.revision;
    else if (!ok && code !== 'conflict' && code !== 'recovery_required' && values.recoveryRequired !== '1' && values.revision) {
      state.revision = values.revision;
    }

    const statusEl = el('plugins-status');
    if (ok && isPostPublishConflict) {
      state.draftToken = '';
      state.dirtyCount = 0;
      state.pairedWarning = false;
      state.recoveryRequired = false;
      state.revision = '';
      notifyCatalogDirty();
      const warnMsg = '部署已完成，但目标文件随后被外部修改，请先重新载入磁盘状态后再继续编辑。';
      setAlert('warn', '部署后检测到外部修改', warnMsg, '', true);
      if (statusEl) { statusEl.className = 'warn'; statusEl.textContent = warnMsg; }
    } else if (ok) {
      state.draftToken = '';
      state.dirtyCount = 0;
      state.pairedWarning = false;
      state.recoveryRequired = false;
      notifyCatalogDirty();
      if (code === 'reload_failed' || values.reloadFailed === '1') {
        setAlert('warn', '配置已部署（通知服务恢复失败）', STATUS_TEXT.reload_failed, '', false);
        if (statusEl) { statusEl.className = 'warn'; statusEl.textContent = STATUS_TEXT.reload_failed; }
      } else if (code === 'saved_pending_reload' || values.reloadPending === '1') {
        setAlert('warn', '配置已部署（待服务重载）', STATUS_TEXT.saved_pending_reload, '', false);
        if (statusEl) { statusEl.className = 'warn'; statusEl.textContent = STATUS_TEXT.saved_pending_reload; }
      } else {
        setAlert('', '', '', '', false);
        if (statusEl) { statusEl.className = code === 'unchanged' ? '' : 'ok'; statusEl.textContent = msg; }
      }
      if (state.schema) postPlugin('plugins.read', { schema: state.schema });
    } else if (code === 'recovery_required' || values.recoveryRequired === '1') {
      state.recoveryRequired = true;
      state.draftToken = '';
      state.dirtyCount = 0;
      state.revision = '';
      notifyCatalogDirty();
      setAlert('recovery', '部署或回滚未完整收尾，需要手动恢复', msg, bak, true);
      if (statusEl) { statusEl.className = 'error'; statusEl.textContent = msg; }
    } else if (code === 'conflict') {
      setAlert('warn', '检测到外部修改或版本冲突', msg, bak, true);
      if (statusEl) { statusEl.className = 'warn'; statusEl.textContent = msg; }
    } else {
      const isWarn = code === 'unsupported_yaml' || code === 'validation_failed';
      setAlert(isWarn ? 'warn' : 'error',
        isWarn ? '配置未应用' : '保存与部署未完成',
        msg, bak, code === 'deploy_failed_rolled_back');
      if (statusEl) { statusEl.className = isWarn ? 'warn' : 'error'; statusEl.textContent = msg; }
    }
    renderAll();
  }

  function bindEvents() {
    let searchTimer = 0;
    const searchInput = el('pcat-search');
    if (searchInput) {
      searchInput.addEventListener('input', () => {
        state.query = searchInput.value.trim();
        state.swPage = 1;
        state.luaPage = 1;
        clearTimeout(searchTimer);
        searchTimer = setTimeout(fetchPages, 120);
      });
    }

    document.querySelectorAll('#plugins-filter-bar .pcat-chip').forEach((btn) => {
      btn.addEventListener('click', () => {
        state.filter = btn.dataset.filter || 'all';
        state.swPage = 1;
        state.luaPage = 1;
        renderCountsAndFilter();
        fetchPages();
      });
    });

    const swPrev = el('pcat-switches-prev');
    const swNext = el('pcat-switches-next');
    if (swPrev) swPrev.addEventListener('click', () => {
      if (state.swPage > 1) { state.swPage--; fetchSwitchesPage(); }
    });
    if (swNext) swNext.addEventListener('click', () => {
      if (state.swPage < state.swTotalPages) { state.swPage++; fetchSwitchesPage(); }
    });

    const luaPrev = el('pcat-lua-prev');
    const luaNext = el('pcat-lua-next');
    if (luaPrev) luaPrev.addEventListener('click', () => {
      if (state.luaPage > 1) { state.luaPage--; fetchLuaPage(); }
    });
    if (luaNext) luaNext.addEventListener('click', () => {
      if (state.luaPage < state.luaTotalPages) { state.luaPage++; fetchLuaPage(); }
    });

    const btnReload = el('pcat-btn-reload');
    if (btnReload) btnReload.addEventListener('click', () => {
      if (state.schema) loadSchema(state.schema, { reconcile: true });
    });

    // Cross-draft conflict banner buttons (resolving Stage 8 symbols draft)
    const gotoSym = el('pcat-conflict-goto');
    if (gotoSym) gotoSym.addEventListener('click', () => {
      const card = el('plugins-symbols-card');
      if (card) card.scrollIntoView({ block: 'nearest' });
      const cb = el('plugins-symbols-enabled');
      if (cb) cb.focus();
    });
    const saveSym = el('pcat-conflict-save');
    if (saveSym) saveSym.addEventListener('click', () => {
      window.dispatchEvent(new CustomEvent('hare:symbols-request-apply'));
    });
    const discSym = el('pcat-conflict-discard');
    if (discSym) discSym.addEventListener('click', () => {
      window.dispatchEvent(new CustomEvent('hare:symbols-request-discard'));
    });

    window.addEventListener('hare:plugins-schema-changed', (e) => {
      const schemaId = (e && e.detail && e.detail.schema) || '';
      loadSchema(schemaId);
    });
    window.addEventListener('hare:symbols-dirty-changed', (e) => {
      state.symbolsDirty = Boolean(e && e.detail && e.detail.dirty);
      renderAll();
    });

    if (window.chrome && window.chrome.webview) {
      window.chrome.webview.addEventListener('message', (event) => {
        const { verb, values } = decodeMsg(event.data);
        if (verb === 'plugins.state') handleStateMessage(values);
        else if (verb === 'plugins.list') handleListMessage(values);
        else if (verb === 'plugins.detail') handleDetailMessage(values);
        else if (verb === 'config.draft') handleDraftMessage(values);
        else if (verb === 'config.updated') handleUpdatedMessage(values);
        else if (verb === 'config.result') handleResultMessage(values);
        else if (verb === 'config.invalidated') {
          if (state.schema && !isDirty() &&
            window.HareShell && window.HareShell.activeTab() === 'plugins') {
            loadSchema(state.schema);
          }
        }
      });
    }

    if (window.HareShell) {
      window.HareShell.onGlobalBusy((on) => {
        state.globalBusy = Boolean(on);
        renderAll();
      });
    }
  }

  function focusItem(itemId) {
    if (!itemId) return;
    state.pendingFocusItem = itemId;
    state.query = '';
    const searchInput = el('pcat-search');
    if (searchInput) searchInput.value = '';
    if (itemId.startsWith('sw:')) {
      state.filter = 'switch';
      state.swPage = 1;
    } else if (itemId.startsWith('lua:')) {
      state.filter = 'all';
      state.luaPage = 1;
    }
    if (state.schema) {
      renderCountsAndFilter();
      if (itemId.startsWith('sw:')) {
        fetchSwitchesPage();
      } else if (itemId.startsWith('lua:')) {
        fetchLuaPage();
      } else {
        fetchPages();
      }
    }
  }

  window.HarePluginCatalog = {
    isDirty,
    dirtyCount: () => state.dirtyCount,
    discard: discardDraft,
    apply: applyDraft,
    focusItem,
    reload: () => { if (state.schema) loadSchema(state.schema, { reconcile: true }); }
  };

  bindEvents();
})();
