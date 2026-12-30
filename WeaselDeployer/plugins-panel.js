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
    reload_failed: '配置已保存并部署，但通知服务恢复失败，请手动重新部署或重启紫毫。',
    busy: '另一项部署、保存、导入或云同步任务正在运行，请等待完成后重试。',
    conflict: '目标配置文件或方案源码已被外部修改，或存在冲突的手动声明。当前草稿已保留，请核对或刷新磁盘状态后再试。',
    unsupported_yaml: '现有自定义 YAML 包含暂不支持自动改写的结构（如别名、合并键或重叠管线路径），原文件未改动。',
    unsupported_pipeline: '当前方案的滤镜管线结构不支持自动插入符号候选组件，原文件未改动。',
    missing_module: '未找到紫毫内置符号模块（hare/symbols.lua），请重新安装或修复程序共享文件。',
    invalid_key: '快捷键无效，请从允许的按键（F6、F7、F8、F9）中选择。',
    key_conflict: '所选快捷键与当前方案或切换器已有按键冲突，请更换其他按键。',
    backup_failed: '写入前创建备份失败，已中止操作，原配置文件未被改动。',
    maintenance_failed: '无法安全通知紫毫输入法进入维护模式（服务无响应），请重启输入法服务后重试。',
    deploy_failed_rolled_back: '部署校验失败，已自动回滚并恢复原有配置；当前编辑草稿已保留供修正。',
    recovery_required: '部署或自动回滚未能完整收尾，已停止自动写入。请先保留并核对下方显示的备份路径后手动恢复。',
    recovery_required_footer: '部署或自动回滚未完整收尾，请保留恢复横幅中显示的备份路径后手动恢复。',
    read_failed: '无法生成安全的会话校验令牌，请刷新状态后重试。',
    schema_list_failed: '无法枚举已启用的输入方案，请先执行一次常规重新部署。',
    schema_open_failed: '无法读取所选方案的已部署配置，请先重新部署后再试。',
    schema_not_enabled: '所选方案当前未启用，请刷新方案列表。',
    rime_api_unavailable: 'Rime 配置引擎未就绪，请稍后重试。'
  };

  const CONFLICT_REASON_LABEL = {
    'switcher/hotkeys': '方案选单热键',
    'key_binder/bindings': '方案快捷键绑定',
    'editor/bindings': '编辑快捷键',
    'navigator/bindings': '光标导航键',
    'selector/bindings': '选词快捷键',
    'key_binder/tips_key': '提示快捷键',
    'super_tips/tips_key': '超级提示快捷键',
    'tips/key': '提示快捷键',
    'key_binder/search': '反查快捷键'
  };

  const state = {
    initialized: false,
    loading: false,
    applying: false,
    globalBusy: false,
    nextRequestId: 1,
    latestListReq: 0,
    latestReadReq: 0,
    latestApplyReq: 0,
    listAccum: [],
    listPreferred: '',
    schemas: [],
    currentSchema: '',
    pendingSwitchSchema: '',
    revision: '',
    savedEnabled: false,
    savedKey: 'F8',
    draftEnabled: false,
    draftKey: 'F8',
    ownership: 'absent', // absent | managed | conflict | inherited | unsupported_pipeline | unsupported_yaml
    modulesPresent: true,
    keys: [
      { id: 'F6', ok: true, reason: '' },
      { id: 'F7', ok: true, reason: '' },
      { id: 'F8', ok: true, reason: '' },
      { id: 'F9', ok: true, reason: '' }
    ],
    recoveryRequired: false,
    pendingListRefresh: false,
    catalogDirty: false,
    catalogDirtyCount: 0,
    alertLevel: '', // '' | 'warn' | 'error' | 'recovery'
    alertTitle: '',
    alertDesc: '',
    backupDisplay: '',
    statusLevel: '',
    statusMessage: ''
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

  function postSymbols(verb, fields) {
    const wv = window.chrome && window.chrome.webview;
    if (!wv) return 0;
    const req = (window.HareShell && typeof window.HareShell.nextRequestId === 'function')
      ? window.HareShell.nextRequestId()
      : (state.nextRequestId++);
    const payload = Object.assign({ request: req }, fields || {});
    wv.postMessage(encodeMsg(verb, payload));
    return req;
  }

  function schemaDisplayName(schemaId) {
    const found = state.schemas.find((s) => s.id === schemaId);
    if (!found) return schemaId || '';
    return found.name && found.name !== found.id
      ? found.name + ' (' + found.id + ')'
      : found.id;
  }

  function isSymbolsDirty() {
    if (!state.currentSchema) return false;
    return state.draftEnabled !== state.savedEnabled ||
      state.draftKey !== state.savedKey;
  }

  function isDirty() {
    return isSymbolsDirty() || state.catalogDirty;
  }

  function isOwnershipWritable() {
    return state.ownership === 'absent' || state.ownership === 'managed';
  }

  function selectedKeyOption() {
    return state.keys.find((k) => k.id === state.draftKey) || null;
  }

  function isDraftKeyConflicted() {
    if (!state.draftEnabled) return false;
    const opt = selectedKeyOption();
    return Boolean(opt && !opt.ok);
  }

  function notifyDirty() {
    if (window.HareShell && typeof window.HareShell.notifyDirtyChange === 'function') {
      window.HareShell.notifyDirtyChange('plugins', isDirty());
    }
    window.dispatchEvent(new CustomEvent('hare:symbols-dirty-changed', {
      detail: { dirty: isSymbolsDirty(), schema: state.currentSchema }
    }));
  }

  function emitSchemaChanged(schemaId) {
    window.dispatchEvent(new CustomEvent('hare:plugins-schema-changed', {
      detail: { schema: schemaId || '' }
    }));
  }

  function setStatus(level, text) {
    state.statusLevel = level || '';
    state.statusMessage = text || '';
    const node = el('plugins-status');
    if (!node) return;
    node.className = state.statusLevel;
    node.textContent = state.statusMessage;
  }

  function setAlert(level, title, desc, backupDisplay, showReload) {
    state.alertLevel = level || '';
    state.alertTitle = title || '';
    state.alertDesc = desc || '';
    state.backupDisplay = backupDisplay || '';

    const banner = el('plugins-alert-banner');
    if (!banner) return;
    if (!state.alertLevel) {
      banner.hidden = true;
      return;
    }
    banner.hidden = false;
    banner.className = 'plugins-banner ' + (
      state.alertLevel === 'recovery' ? 'is-recovery'
        : (state.alertLevel === 'error' ? 'is-error' : 'is-warn')
    );
    el('plugins-alert-title').textContent = state.alertTitle;
    el('plugins-alert-desc').textContent = state.alertDesc;

    const bakWrap = el('plugins-backup-wrap');
    if (state.backupDisplay) {
      bakWrap.hidden = false;
      el('plugins-backup-path').textContent = state.backupDisplay;
    } else {
      bakWrap.hidden = true;
      el('plugins-backup-path').textContent = '';
    }
    el('plugins-alert-actions').hidden = !showReload;
  }

  function renderDirtySwitchBanner() {
    const banner = el('plugins-dirty-switch-banner');
    if (!banner) return;
    if (!state.pendingSwitchSchema) {
      banner.hidden = true;
      return;
    }
    banner.hidden = false;
    el('plugins-dirty-switch-title').textContent =
      '当前方案「' + schemaDisplayName(state.currentSchema) + '」存在未保存的修改';
    el('plugins-dirty-switch-desc').textContent =
      '切换至「' + schemaDisplayName(state.pendingSwitchSchema) +
      '」前请先保存并部署，或明确放弃当前未保存改动。';
  }

  function renderSchemaDropdown() {
    const sel = el('plugins-schema-select');
    if (!sel) return;
    sel.textContent = '';
    if (!state.schemas.length) {
      const opt = document.createElement('option');
      opt.value = '';
      opt.textContent = '无可用输入方案';
      sel.appendChild(opt);
      sel.disabled = true;
      return;
    }
    for (const s of state.schemas) {
      const opt = document.createElement('option');
      opt.value = s.id;
      opt.textContent = schemaDisplayName(s.id);
      if (s.id === state.currentSchema) opt.selected = true;
      sel.appendChild(opt);
    }
    sel.disabled = state.loading || state.applying || state.globalBusy;
  }

  function renderKeyDropdown() {
    const sel = el('plugins-expand-key');
    if (!sel) return;
    sel.textContent = '';
    const conflicted = [];
    for (const k of state.keys) {
      const opt = document.createElement('option');
      opt.value = k.id;
      let label = k.id === 'F8' ? 'F8（默认）' : k.id;
      if (!k.ok) {
        const reason = CONFLICT_REASON_LABEL[k.reason] || k.reason || '已有按键';
        label += '（与' + reason + '冲突）';
        opt.disabled = true;
        conflicted.push(k.id + '（' + reason + '）');
      }
      opt.textContent = label;
      if (k.id === state.draftKey) opt.selected = true;
      sel.appendChild(opt);
    }

    const hint = el('plugins-key-hint');
    if (isDraftKeyConflicted()) {
      sel.classList.add('is-invalid');
      hint.className = 'plugins-field-hint is-error';
      hint.textContent = '当前选中的 ' + state.draftKey + ' 与已有绑定冲突，请改选其他可用按键。';
    } else if (conflicted.length > 0) {
      sel.classList.remove('is-invalid');
      hint.className = 'plugins-field-hint is-warn';
      hint.textContent = '检测到按键冲突：' + conflicted.join('、') + ' 已自动禁用。';
    } else {
      sel.classList.remove('is-invalid');
      hint.className = 'plugins-field-hint';
      hint.textContent = 'F6、F7、F8、F9 当前均无冲突；仅在存在匹配符号候选时响应。';
    }

    const kbd = el('plugins-example-key-kbd');
    if (kbd) kbd.textContent = state.draftKey || 'F8';
  }

  function renderOwnershipBadge() {
    const badge = el('plugins-ownership-badge');
    if (!badge) return;
    if (!state.modulesPresent) {
      badge.className = 'plugins-badge is-error';
      badge.textContent = '缺少模块';
      return;
    }
    switch (state.ownership) {
      case 'managed':
        badge.className = 'plugins-badge is-ok';
        badge.textContent = '已启用';
        break;
      case 'absent':
        badge.className = 'plugins-badge';
        badge.textContent = '未启用';
        break;
      case 'inherited':
        badge.className = 'plugins-badge is-warn';
        badge.textContent = '继承自父方案';
        break;
      case 'conflict':
        badge.className = 'plugins-badge is-warn';
        badge.textContent = '手动配置冲突';
        break;
      case 'unsupported_pipeline':
        badge.className = 'plugins-badge is-warn';
        badge.textContent = '管线不支持';
        break;
      case 'unsupported_yaml':
        badge.className = 'plugins-badge is-warn';
        badge.textContent = 'YAML 不支持';
        break;
      default:
        badge.className = 'plugins-badge';
        badge.textContent = '只读';
        break;
    }
  }

  function render() {
    renderSchemaDropdown();
    renderDirtySwitchBanner();

    const loadingCard = el('plugins-loading-card');
    const mainCard = el('plugins-symbols-card');

    if (state.loading && !state.currentSchema) {
      loadingCard.hidden = false;
      el('plugins-loading-text').textContent = '正在读取输入方案与符号候选配置…';
      mainCard.hidden = true;
    } else if (!state.schemas.length) {
      loadingCard.hidden = false;
      loadingCard.setAttribute('aria-busy', 'false');
      el('plugins-loading-text').textContent = '未检测到已启用的输入方案，请先执行一次重新部署。';
      mainCard.hidden = true;
    } else {
      loadingCard.hidden = true;
      mainCard.hidden = false;
    }

    const busy = state.loading || state.applying || state.globalBusy;
    const symDirty = isSymbolsDirty();
    const writable = isOwnershipWritable() && !state.recoveryRequired &&
      Boolean(state.revision) && state.modulesPresent && !state.catalogDirty;

    const symConflictBanner = el('plugins-symbols-conflict-banner');
    if (symConflictBanner) {
      symConflictBanner.hidden = !state.catalogDirty;
      if (state.catalogDirty) {
        el('plugins-symbols-conflict-desc').textContent =
          '「方案开关与 Lua 组件」中存在针对 ' + (state.currentSchema || '') +
          '.custom.yaml 的未保存修改。为防止覆盖草稿，符号候选编辑区暂为只读。';
      }
    }

    const enabledBox = el('plugins-symbols-enabled');
    const keySel = el('plugins-expand-key');
    if (enabledBox) {
      enabledBox.checked = state.draftEnabled;
      enabledBox.disabled = busy || !writable;
    }
    renderKeyDropdown();
    if (keySel) {
      keySel.disabled = busy || !writable || !state.draftEnabled;
    }

    renderOwnershipBadge();

    const targetFile = el('plugins-target-file');
    if (targetFile) {
      targetFile.textContent = state.currentSchema
        ? (state.currentSchema + '.custom.yaml')
        : '—';
    }

    const dirty = isDirty();
    const btnReset = el('plugins-btn-reset');
    const btnApply = el('plugins-btn-apply');
    if (btnReset) btnReset.disabled = busy || !dirty;
    if (btnApply) {
      btnApply.disabled = busy || !dirty ||
        (symDirty ? (!writable || isDraftKeyConflicted()) : !state.catalogDirty);
    }

    if (!state.applying && !state.loading) {
      if (state.catalogDirty && state.statusLevel !== 'error' && state.statusLevel !== 'warn') {
        setStatus('', '已修改 ' + state.catalogDirtyCount + ' 项（' + state.currentSchema + '.custom.yaml，未保存）');
      } else if (symDirty && state.statusLevel !== 'error' && state.statusLevel !== 'warn') {
        setStatus('', '已修改（' + state.currentSchema + '.custom.yaml，未保存）');
      } else if (state.statusMessage) {
        setStatus(state.statusLevel, state.statusMessage);
      } else {
        setStatus('', '');
      }
    }
  }

  function requestSchemaList() {
    state.loading = true;
    state.pendingSwitchSchema = '';
    state.listAccum = [];
    state.listPreferred = '';
    setAlert('', '', '', '', false);
    setStatus('', '正在读取方案列表…');
    render();
    state.latestListReq = postSymbols('symbols.list', { page: 1 });
  }

  function requestSchemaState(schemaId) {
    if (!schemaId) return;
    state.loading = true;
    state.currentSchema = schemaId;
    state.pendingSwitchSchema = '';
    state.recoveryRequired = false;
    setAlert('', '', '', '', false);
    setStatus('', '正在读取「' + schemaDisplayName(schemaId) + '」配置…');
    render();
    state.latestReadReq = postSymbols('symbols.read', { schema: schemaId });
    postSymbols('config.select', { schema: schemaId });
    emitSchemaChanged(schemaId);
  }

  function handleListMessage(values) {
    const req = Number(values.request) || 0;
    if (req && req < state.latestListReq) return;

    if (values.code) {
      state.loading = false;
      state.listAccum = [];
      state.listPreferred = '';
      const msg = STATUS_TEXT[values.code] || values.code;
      setAlert('error', '读取输入方案失败', msg, '', true);
      setStatus('error', msg);
      render();
      return;
    }

    const page = Number(values.page) || 1;
    const totalPages = Math.max(1, Number(values.totalPages) || 1);
    if (page === 1) {
      state.listAccum = [];
      state.listPreferred = values.selected || '';
    }
    const count = Number(values.count) || 0;
    for (let i = 0; i < count; i++) {
      const id = values['schema_' + i + '_id'] || '';
      const name = values['schema_' + i + '_name'] || id;
      if (id && !state.listAccum.some((s) => s.id === id)) {
        state.listAccum.push({ id, name });
      }
    }

    // M7: Fetch remaining pages sequentially before finalizing dropdown list.
    if (page < totalPages) {
      state.latestListReq = postSymbols('symbols.list', { page: page + 1 });
      return;
    }

    state.loading = false;
    state.schemas = state.listAccum.slice();
    const preferredHint = state.listPreferred;
    state.listAccum = [];
    state.listPreferred = '';

    if (!state.schemas.length) {
      state.currentSchema = '';
      render();
      return;
    }

    // H6: If ANY draft (symbol OR plugin catalog) is dirty on a still-enabled
    // schema, NEVER trigger requestSchemaState / emitSchemaChanged that would
    // overwrite symbol edits or clear the plugin catalog draft!
    if (isDirty() && state.currentSchema &&
        state.schemas.some((s) => s.id === state.currentSchema)) {
      render();
      return;
    }

    const preferred = preferredHint && state.schemas.some((s) => s.id === preferredHint)
      ? preferredHint
      : state.schemas[0].id;
    requestSchemaState(preferred);
  }

  function handleStateMessage(values) {
    const req = Number(values.request) || 0;
    if (req && req < state.latestReadReq) return;

    state.loading = false;
    state.currentSchema = values.schema || state.currentSchema;
    state.revision = values.revision || '';
    state.savedEnabled = values.enabled === '1';
    state.savedKey = values.expandKey || 'F8';
    state.draftEnabled = state.savedEnabled;
    state.draftKey = state.savedKey;
    state.ownership = values.ownership || 'absent';
    state.modulesPresent = values.modulesPresent !== '0';
    state.recoveryRequired = false;

    const keyCount = Number(values.keyCount) || 0;
    if (keyCount > 0) {
      const keys = [];
      for (let i = 0; i < keyCount; i++) {
        keys.push({
          id: values['key_' + i + '_id'] || '',
          ok: values['key_' + i + '_ok'] === '1',
          reason: values['key_' + i + '_reason'] || ''
        });
      }
      state.keys = keys;
    }

    // Ensure draftKey defaults to first available key if currently disabled & savedKey conflicted
    if (!state.savedEnabled && isDraftKeyConflicted()) {
      const firstAvail = state.keys.find((k) => k.ok);
      if (firstAvail) {
        state.savedKey = firstAvail.id;
        state.draftKey = firstAvail.id;
      }
    }

    if (!state.modulesPresent) {
      setAlert('error', '缺少内置符号模块', STATUS_TEXT.missing_module, '', true);
    } else if (state.ownership === 'inherited') {
      setAlert('warn', '符号候选继承自父方案',
        '当前方案通过继承已包含紫毫符号候选，未在当前自定义文件中重复注入；如需调整请切换至父方案。',
        '', false);
    } else if (state.ownership === 'conflict') {
      setAlert('warn', '检测到手动符号配置或托管区变更', STATUS_TEXT.conflict, '', true);
    } else if (state.ownership === 'unsupported_pipeline') {
      setAlert('warn', '当前方案管线暂不支持自动集成', STATUS_TEXT.unsupported_pipeline, '', false);
    } else if (state.ownership === 'unsupported_yaml') {
      setAlert('warn', '自定义 YAML 暂不支持自动改写', STATUS_TEXT.unsupported_yaml, '', true);
    } else if (values.code && STATUS_TEXT[values.code]) {
      setAlert('warn', '读取配置提示', STATUS_TEXT[values.code], '', true);
    } else {
      setAlert('', '', '', '', false);
    }

    setStatus('', '');
    notifyDirty();
    render();
  }

  function handleResultMessage(values) {
    const req = Number(values.request) || 0;
    if (req && req < state.latestApplyReq) return;

    state.applying = false;
    const ok = values.ok === '1';
    const code = values.code || (ok ? 'ok' : 'deploy_failed_rolled_back');
    const msg = STATUS_TEXT[code] || code;
    const backupDisplay = values.backupDisplay || '';

    if (values.revision) {
      state.revision = values.revision;
    }
    if (values.ownership) {
      state.ownership = values.ownership;
    }

    if (ok) {
      if (values.enabled !== undefined) {
        state.savedEnabled = values.enabled === '1';
        state.draftEnabled = state.savedEnabled;
      } else {
        state.savedEnabled = state.draftEnabled;
      }
      if (values.expandKey) {
        state.savedKey = values.expandKey;
        state.draftKey = state.savedKey;
      } else {
        state.savedKey = state.draftKey;
      }
      state.recoveryRequired = false;

      if (code === 'reload_failed' || values.reloadFailed === '1') {
        setAlert('warn', '配置已保存并部署（通知服务恢复失败）', STATUS_TEXT.reload_failed, '', false);
        setStatus('warn', STATUS_TEXT.reload_failed);
      } else if (code === 'saved_pending_reload' || values.reloadPending === '1') {
        setAlert('warn', '配置已保存并部署（待服务重载）', STATUS_TEXT.saved_pending_reload, '', false);
        setStatus('warn', STATUS_TEXT.saved_pending_reload);
      } else {
        setAlert('', '', '', '', false);
        setStatus(code === 'unchanged' ? '' : 'ok', msg);
      }
      notifyDirty();
      consumePendingListRefreshIfClean();
    } else if (code === 'recovery_required') {
      state.recoveryRequired = true;
      state.revision = '';
      setAlert('recovery', '部署或回滚未完整收尾，需要手动恢复', msg, backupDisplay, true);
      setStatus('error', STATUS_TEXT.recovery_required_footer);
    } else if (code === 'conflict') {
      // Preserve user's draft so they can inspect or reload disk state.
      setAlert('warn', '检测到外部修改或版本过期', msg, backupDisplay, true);
      setStatus('warn', msg);
    } else {
      // Deploy failed & safely rolled back, or busy / key_conflict / maintenance_failed:
      // keep user draft intact for adjustment & retry.
      const isWarn = code === 'key_conflict' || code === 'unsupported_yaml' ||
        code === 'unsupported_pipeline';
      setAlert(isWarn ? 'warn' : 'error',
        isWarn ? '配置未应用' : '保存与部署未完成',
        msg, backupDisplay, code === 'deploy_failed_rolled_back');
      setStatus(isWarn ? 'warn' : 'error', msg);
    }

    render();
  }

  function consumePendingListRefreshIfClean() {
    if (!state.pendingListRefresh || isDirty() || state.applying || state.loading) {
      return;
    }
    state.pendingListRefresh = false;
    if (window.HareShell && window.HareShell.activeTab() === 'plugins') {
      state.initialized = true;
      requestSchemaList();
    } else {
      state.initialized = false;
    }
  }

  function applyDraft() {
    if (!state.currentSchema || !state.revision || state.applying || state.globalBusy) return;
    if (isDraftKeyConflicted()) {
      setStatus('error', STATUS_TEXT.key_conflict);
      render();
      return;
    }
    state.applying = true;
    state.pendingSwitchSchema = '';
    setAlert('', '', '', '', false);
    setStatus('', '正在写入配置并重新部署所选方案…');
    render();
    state.latestApplyReq = postSymbols('symbols.apply', {
      schema: state.currentSchema,
      revision: state.revision,
      enabled: state.draftEnabled ? '1' : '0',
      expandKey: state.draftKey
    });
  }

  function bindEvents() {
    const schemaSel = el('plugins-schema-select');
    if (schemaSel) {
      schemaSel.addEventListener('change', () => {
        const nextId = schemaSel.value;
        if (!nextId || nextId === state.currentSchema) return;
        if (isDirty()) {
          // Do not silently discard unsaved symbol edits.
          state.pendingSwitchSchema = nextId;
          schemaSel.value = state.currentSchema;
          render();
          const stayBtn = el('plugins-btn-stay-schema');
          if (stayBtn) stayBtn.focus();
          return;
        }
        requestSchemaState(nextId);
      });
    }

    const stayBtn = el('plugins-btn-stay-schema');
    if (stayBtn) {
      stayBtn.addEventListener('click', () => {
        state.pendingSwitchSchema = '';
        render();
      });
    }

    const discardSwitchBtn = el('plugins-btn-discard-switch');
    if (discardSwitchBtn) {
      discardSwitchBtn.addEventListener('click', () => {
        const target = state.pendingSwitchSchema;
        state.pendingSwitchSchema = '';
        state.draftEnabled = state.savedEnabled;
        state.draftKey = state.savedKey;
        if (state.catalogDirty && window.HarePluginCatalog) {
          window.HarePluginCatalog.discard();
        }
        notifyDirty();
        if (target) {
          requestSchemaState(target);
        } else {
          render();
        }
      });
    }

    const enabledBox = el('plugins-symbols-enabled');
    if (enabledBox) {
      enabledBox.addEventListener('change', () => {
        state.draftEnabled = Boolean(enabledBox.checked);
        if (state.draftEnabled && isDraftKeyConflicted()) {
          const firstAvail = state.keys.find((k) => k.ok);
          if (firstAvail) state.draftKey = firstAvail.id;
        }
        setStatus('', '');
        notifyDirty();
        render();
      });
    }

    const keySel = el('plugins-expand-key');
    if (keySel) {
      keySel.addEventListener('change', () => {
        state.draftKey = keySel.value || 'F8';
        setStatus('', '');
        notifyDirty();
        render();
      });
    }

    const btnReset = el('plugins-btn-reset');
    if (btnReset) {
      btnReset.addEventListener('click', () => {
        if (state.catalogDirty && window.HarePluginCatalog) {
          window.HarePluginCatalog.discard();
          setStatus('', '');
          render();
          return;
        }
        state.draftEnabled = state.savedEnabled;
        state.draftKey = state.savedKey;
        state.pendingSwitchSchema = '';
        setStatus('', '');
        notifyDirty();
        render();
        consumePendingListRefreshIfClean();
      });
    }

    const btnApply = el('plugins-btn-apply');
    if (btnApply) {
      btnApply.addEventListener('click', () => {
        if (state.catalogDirty && window.HarePluginCatalog) {
          window.HarePluginCatalog.apply();
          return;
        }
        applyDraft();
      });
    }

    const symGoto = el('plugins-sym-conflict-goto');
    if (symGoto) symGoto.addEventListener('click', () => {
      const bar = el('plugins-filter-bar');
      if (bar) bar.scrollIntoView({ block: 'nearest' });
    });
    const symSave = el('plugins-sym-conflict-save');
    if (symSave) symSave.addEventListener('click', () => {
      if (window.HarePluginCatalog) window.HarePluginCatalog.apply();
    });
    const symDisc = el('plugins-sym-conflict-discard');
    if (symDisc) symDisc.addEventListener('click', () => {
      if (window.HarePluginCatalog) window.HarePluginCatalog.discard();
    });

    window.addEventListener('hare:plugin-catalog-dirty', (e) => {
      state.catalogDirty = Boolean(e && e.detail && e.detail.dirty);
      state.catalogDirtyCount = (e && e.detail && Number(e.detail.count)) || 0;
      if (window.HareShell && typeof window.HareShell.notifyDirtyChange === 'function') {
        window.HareShell.notifyDirtyChange('plugins', isDirty());
      }
      render();
      consumePendingListRefreshIfClean();
    });
    window.addEventListener('hare:symbols-request-apply', () => {
      applyDraft();
    });
    window.addEventListener('hare:symbols-request-discard', () => {
      state.draftEnabled = state.savedEnabled;
      state.draftKey = state.savedKey;
      state.pendingSwitchSchema = '';
      setStatus('', '');
      notifyDirty();
      render();
      consumePendingListRefreshIfClean();
    });

    const btnReload = el('plugins-btn-reload-state');
    if (btnReload) {
      btnReload.addEventListener('click', () => {
        if (state.currentSchema) {
          requestSchemaState(state.currentSchema);
        } else {
          requestSchemaList();
        }
      });
    }

    if (window.chrome && window.chrome.webview) {
      window.chrome.webview.addEventListener('message', (event) => {
        const { verb, values } = decodeMsg(event.data);
        if (verb === 'symbols.list') {
          handleListMessage(values);
        } else if (verb === 'symbols.state') {
          handleStateMessage(values);
        } else if (verb === 'symbols.result') {
          handleResultMessage(values);
        } else if (verb === 'symbols.invalidate') {
          // H6: Target-scoped invalidation — never silently clobber unsaved
          // symbol toggle / expandKey edits on unrelated mutations!
          const rawTarget = (values && values.target) ? String(values.target) : '*';
          const targetLower = rawTarget.toLowerCase();
          const activeFile = state.currentSchema
            ? (state.currentSchema + '.custom.yaml').toLowerCase()
            : '';
          const affectsActiveTarget = (targetLower === '*') ||
            (Boolean(activeFile) && targetLower === activeFile);
          const affectsSchemaList = (targetLower === '*') ||
            (targetLower === 'default.custom.yaml');

          if (isDirty()) {
            if (affectsActiveTarget) {
              if (isSymbolsDirty()) {
                state.revision = '';
                setAlert('warn', '当前方案配置已在外部更新',
                  '当前方案的配置文件已在其他标签页或外部更新。您的符号候选草稿已保留，请点击“重新载入状态”同步磁盘状态后再编辑。',
                  '', true);
                setStatus('warn', '当前方案配置已更新，请先重新载入状态。');
              }
              state.pendingListRefresh = true;
              render();
            } else if (affectsSchemaList) {
              state.pendingListRefresh = true;
            }
          } else if (affectsActiveTarget || affectsSchemaList) {
            state.initialized = false;
            state.pendingListRefresh = false;
            if (window.HareShell && window.HareShell.activeTab() === 'plugins') {
              state.initialized = true;
              if (!affectsSchemaList && state.currentSchema) {
                requestSchemaState(state.currentSchema);
              } else {
                requestSchemaList();
              }
            }
          }
        }
      });
    }

    if (window.HareShell) {
      window.HareShell.registerDirtyGuard('plugins', isDirty);
      window.HareShell.onGlobalBusy((on) => {
        state.globalBusy = Boolean(on);
        render();
      });
      window.HareShell.onTabActivate('plugins', () => {
        if (isDirty()) {
          render();
          return;
        }
        if (state.pendingListRefresh) {
          state.pendingListRefresh = false;
          state.initialized = true;
          requestSchemaList();
        } else if (!state.initialized) {
          state.initialized = true;
          requestSchemaList();
        } else {
          render();
        }
      });
    }
  }

  bindEvents();
})();
