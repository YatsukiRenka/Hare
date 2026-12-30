// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka
(function () {
  'use strict';

  const US = '\u001f';
  const el = (id) => document.getElementById(id);

  const PHASE_ORDER = [
    'scanning',
    'staging',
    'backup',
    'publishing',
    'deploying',
    'restoring_dicts',
    'reloading'
  ];

  const PHASE_TEXT = {
    scanning: {
      short: '扫描',
      title: '正在扫描并校验源目录…',
      cancel: '当前处于只读扫描阶段，可安全取消。'
    },
    staging: {
      short: '暂存',
      title: '正在暂存文件并校验完整性…',
      cancel: '当前处于暂存阶段，取消不会改动目标目录。'
    },
    backup: {
      short: '备份',
      title: '正在备份将被覆盖的原文件…',
      cancel: '已进入备份阶段，请稍候，当前阶段不可中断。'
    },
    publishing: {
      short: '写入',
      title: '正在将文件写入紫毫目标目录…',
      cancel: '已进入写入阶段，为保证目录一致暂不可取消。'
    },
    deploying: {
      short: '部署',
      title: '正在校验并重新部署配置…',
      cancel: '正在由 Rime 引擎重新部署，请勿关闭窗口。'
    },
    restoring_dicts: {
      short: '合并词库',
      title: '正在合并用户词库快照…',
      cancel: '正在合并本地用户词库，请等待当前批次完成。'
    },
    reloading: {
      short: '重载',
      title: '正在通知紫毫输入法重载配置…',
      cancel: '即将完成，正在刷新输入法状态。'
    }
  };

  const CATEGORY_META = [
    {
      key: 'config',
      name: '方案与配置',
      desc: '*.schema.yaml、*.custom.yaml、custom_phrase.txt 及引用的配套配置',
      defaultOn: true
    },
    {
      key: 'dicts',
      name: '词库数据',
      desc: '*.dict.yaml 及 dicts/、cn_dicts/、en_dicts/ 词库文件',
      defaultOn: true
    },
    {
      key: 'opencc',
      name: 'OpenCC 繁简转换',
      desc: 'opencc/ 目录下的规则与转换词典',
      defaultOn: true
    },
    {
      key: 'skins',
      name: '皮肤与素材',
      desc: 'skins/<id>/ 完整皮肤目录（已通过清单与图片校验）',
      defaultOn: true
    },
    {
      key: 'snapshots',
      name: '用户词库快照',
      desc: '经校验的 *.userdb.txt 快照，通过 librime 增量合并，保留已有词频',
      defaultOn: true
    },
    {
      key: 'lua',
      name: 'Lua 扩展脚本',
      desc: 'rime.lua 与 lua/ 目录下的脚本及配套数据',
      defaultOn: false,
      badge: '需手动开启',
      risk: '信任提示：导入的 Lua 脚本将以当前用户权限执行，仅在完全信任来源目录时启用。'
    },
    {
      key: 'gram',
      name: '八股文语法模型',
      desc: '*.gram 语言模型文件',
      defaultOn: false,
      badge: '大体积',
      risk: '语法模型通常体积较大（数百 MiB 至数 GiB），仅用于本地导入，不会上传云端。'
    }
  ];

  const CATEGORY_LABEL = Object.fromEntries(
    CATEGORY_META.map((c) => [c.key, c.name]).concat([
      ['excluded', '排除'],
      ['invalid', '无效']
    ])
  );

  const IMPORT_TEXT = {
    import_ok: '导入已完成，配置与词库已生效。',
    import_ok_with_skipped: '导入已完成；部分冲突保留、一致或未通过校验的文件已按规则跳过。',
    import_ok_reload_pending: '导入与部署已完成，但未检测到正在运行的紫毫输入法服务；待服务启动或下次部署后生效。',
    import_cancelled: '导入已安全取消，目标目录未做任何改动。',
    import_rolled_back: '导入未能完成，已自动回滚并恢复原有配置与文件。',
    import_deploy_failed: '新配置部署校验失败，已自动回滚至导入前的可用状态。',
    partial_dictionary_import: '配置与文件已部署生效，但部分用户词库快照合并失败；请修正后仅勾选「用户词库快照」重试。',
    recovery_required: '导入中断且自动回滚未能完整收尾，需要手动核对并恢复保留的备份目录。',
    import_busy: '另一项部署、保存、云同步或导入任务正在运行，请等待完成后重试。',
    import_shared_dir: '紫毫当前与官方小狼毫共享用户目录，无法自动导入；请先切换至独立目录。',
    import_unresolved_journal: '检测到上次导入遗留的未完成恢复日志，请先处理保留的备份目录后再执行新的导入。',
    import_target_changed: '检测到紫毫用户目录配置已在外部发生变更，请关闭并重新打开设置窗口后再执行导入。',
    import_target_error: '无法解析或创建紫毫目标目录，请检查注册表配置、磁盘状态与目录权限。',
    import_volume_unsupported: '目标目录所在文件系统不支持安全的本地事务迁移，请改用本机 NTFS 目录。',
    import_source_unavailable: '所选来源目录不存在或无法访问，请重新选择目录。',
    import_source_overlap: '来源目录与紫毫目标目录相同或存在包含关系，已拦截以防数据损坏。',
    import_source_unsafe: '来源目录包含符号链接、联接点或非法路径组件，已出于安全原因拒绝。',
    import_source_limit_exceeded: '源目录条目数、目录层级或文件体积超出安全上限，请检查后重试。',
    import_space_insufficient: '目标磁盘可用空间不足（需同时容纳暂存文件与旧文件备份），请清理空间后重试。',
    import_plan_expired: '当前扫描计划已过期或目录内容已变化，请点击「重新扫描」后重试。',
    import_lua_trust_required: '包含 Lua 脚本时必须先勾选信任确认，才能开始导入。',
    import_skin_draft_dirty: '皮肤页存在未保存草稿，请先前往皮肤页保存或放弃后再导入。',
    import_config_draft_dirty: '其他设置标签页存在未保存草稿，请先保存或放弃修改后再执行数据导入。',
    import_server_unreachable: '检测到紫毫输入法服务无响应，无法安全进入维护模式；请重启输入法服务后重试。',
    import_invalid_installation: '紫毫目标目录中的 installation.yaml 无法解析，请先检查或修复该文件。',
    import_protocol_error: '界面消息校验失败，请重试当前操作。',
    import_pick_cancelled: ''
  };

  const ACTION_TEXT = {
    add: { text: '新增', cls: '' },
    replace: { text: '覆盖并备份', cls: 'is-warn' },
    merge: { text: '合并词库', cls: 'is-ok' },
    keep_skip: { text: '保留跳过', cls: '' },
    identical_skip: { text: '一致跳过', cls: '' },
    excluded: { text: '已排除', cls: '' },
    invalid: { text: '校验失败', cls: 'is-error' },
    missing_dep: { text: '缺失依赖', cls: 'is-warn' }
  };

  const REASON_TEXT = {
    compiled_build: '编译产物',
    raw_userdb: '原始 LevelDB 目录',
    machine_state: '本机状态或日志',
    dist_default: '发行版默认文件',
    temp_or_backup: '临时或备份文件',
    unsupported_type: '不支持的文件类型',
    reparse_point: '链接或重解析点',
    empty_placeholder: '空占位配置（不覆盖已有）',
    invalid_yaml: 'YAML 格式错误',
    invalid_snapshot: '词库快照格式或元数据无效',
    invalid_skin: '皮肤清单或图片无效',
    replacer_excluded: '自动生成的 replacer 快照',
    size_limit: '体积超限',
    category_unselected: '未勾选类别'
  };

  const state = {
    initialized: false,
    nextRequestId: 1,
    busy: false,
    stage: 'idle', // idle | empty | plan | progress | result
    info: {
      targetDisplay: '',
      targetOrigin: 'default',
      targetExists: false,
      sourceDisplay: '',
      sourceAvailable: false,
      shared: false,
      unresolvedJournal: false,
      unresolvedBackupDisplay: '',
      canImport: false,
      code: ''
    },
    sourceMode: 'weasel', // 'weasel' | 'folder'
    pickedToken: '',
    pickedDisplay: '',
    categories: new Set(['config', 'dicts', 'opencc', 'skins', 'snapshots']),
    conflict: 'keep',
    plan: null,
    detailsOpen: false,
    detailsPage: 1,
    detailsTotalPages: 1,
    detailsTotalItems: 0,
    detailsItems: [],
    activeOperation: '',
    progress: {
      phase: 'scanning',
      completed: 0,
      total: 0,
      cancellable: true
    },
    cancelling: false,
    result: null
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

  function postImport(verb, fields) {
    const wv = window.chrome && window.chrome.webview;
    if (!wv) return 0;
    const req = state.nextRequestId++;
    const payload = Object.assign({ request: req }, fields || {});
    wv.postMessage(encodeMsg(verb, payload));
    return req;
  }

  function formatBytes(raw) {
    const n = Number(raw) || 0;
    if (n < 1024) return n + ' B';
    if (n < 1024 * 1024) return (n / 1024).toFixed(n < 10240 ? 1 : 0) + ' KiB';
    if (n < 1024 * 1024 * 1024) return (n / (1024 * 1024)).toFixed(1) + ' MiB';
    return (n / (1024 * 1024 * 1024)).toFixed(2) + ' GiB';
  }

  function setStatus(level, codeOrText) {
    const node = el('import-status');
    if (!node) return;
    node.className = (level === 'ok' || level === 'warn' || level === 'error') ? level : '';
    if (!codeOrText) {
      node.textContent = '';
      return;
    }
    node.textContent = IMPORT_TEXT[codeOrText] !== undefined ? IMPORT_TEXT[codeOrText] : codeOrText;
  }

  function activeSourceToken() {
    if (state.sourceMode === 'folder') return state.pickedToken;
    return state.info.sourceAvailable ? 'weasel' : '';
  }

  function hasSkinDraftConflict() {
    if (!window.HareShell || !window.HareShell.hasDirtyDraft('skin')) return false;
    return state.categories.has('skins') || state.categories.has('config');
  }

  function buildStepperOnce() {
    const ol = el('import-stepper');
    if (!ol || ol.children.length > 0) return;
    for (const key of PHASE_ORDER) {
      const li = document.createElement('li');
      li.className = 'import-step';
      li.dataset.phase = key;
      li.textContent = PHASE_TEXT[key].short;
      ol.appendChild(li);
    }
  }

  function buildCategoryRowsOnce() {
    const host = el('import-category-list');
    if (!host || host.children.length > 0) return;
    for (const meta of CATEGORY_META) {
      const row = document.createElement('label');
      row.className = 'import-cat-row';
      row.dataset.cat = meta.key;

      const cb = document.createElement('input');
      cb.type = 'checkbox';
      cb.id = 'import-cat-' + meta.key;
      cb.checked = state.categories.has(meta.key);
      cb.addEventListener('change', () => {
        if (cb.checked) state.categories.add(meta.key);
        else state.categories.delete(meta.key);
        if (state.stage === 'plan' && !state.busy) {
          requestScan();
        } else {
          renderAll();
        }
      });

      const main = document.createElement('span');
      main.className = 'import-cat-main';
      const titleLine = document.createElement('span');
      titleLine.className = 'import-cat-title-line';
      const nameSpan = document.createElement('span');
      nameSpan.className = 'import-cat-name';
      nameSpan.textContent = meta.name;
      titleLine.appendChild(nameSpan);
      if (meta.badge) {
        const badge = document.createElement('span');
        badge.className = 'import-badge is-warn';
        badge.textContent = meta.badge;
        titleLine.appendChild(badge);
      }
      main.appendChild(titleLine);

      const descSpan = document.createElement('span');
      descSpan.className = 'import-cat-desc';
      descSpan.textContent = meta.desc;
      main.appendChild(descSpan);

      if (meta.risk) {
        const riskSpan = document.createElement('span');
        riskSpan.className = 'import-cat-risk';
        riskSpan.textContent = meta.risk;
        main.appendChild(riskSpan);
      }

      const countSpan = document.createElement('span');
      countSpan.id = 'import-cat-count-' + meta.key;
      countSpan.className = 'import-cat-num import-tabular';
      countSpan.textContent = '0';

      const bytesSpan = document.createElement('span');
      bytesSpan.id = 'import-cat-bytes-' + meta.key;
      bytesSpan.className = 'import-cat-num import-tabular';
      bytesSpan.textContent = '0 B';

      row.appendChild(cb);
      row.appendChild(main);
      row.appendChild(countSpan);
      row.appendChild(bytesSpan);
      host.appendChild(row);
    }
  }

  function renderOverview() {
    const info = state.info;
    el('import-unresolved-banner').hidden = !info.unresolvedJournal;
    if (info.unresolvedJournal) {
      el('import-unresolved-path').textContent = info.unresolvedBackupDisplay || '';
    }
    el('import-shared-banner').hidden = !info.shared;

    const showGenericErr = !info.canImport && !info.shared && !info.unresolvedJournal && Boolean(info.code);
    el('import-error-banner').hidden = !showGenericErr;
    if (showGenericErr) {
      el('import-error-banner-title').textContent = IMPORT_TEXT[info.code] || info.code;
      el('import-error-banner-desc').textContent = '修正目标目录配置或磁盘状态后，点击右上角「重新检测目录」。';
    }

    const tBadge = el('import-target-badge');
    if (info.shared) {
      tBadge.textContent = '与小狼毫共享';
      tBadge.className = 'import-badge is-warn';
    } else if (!info.canImport && info.code) {
      tBadge.textContent = '目录不可用';
      tBadge.className = 'import-badge is-error';
    } else if (info.targetDisplay) {
      tBadge.textContent = '独立目录';
      tBadge.className = 'import-badge is-ok';
    } else {
      tBadge.textContent = '检测中';
      tBadge.className = 'import-badge';
    }

    el('import-target-path').textContent = info.targetDisplay || '无法解析目标目录';
    el('import-target-origin').textContent = info.targetOrigin === 'explicit' ? '自定义目录' : '默认目录';
    el('import-target-state').textContent = info.targetExists ? '已存在' : '首次导入时自动创建';

    const sBadge = el('import-source-badge');
    if (state.sourceMode === 'folder' && state.pickedToken) {
      sBadge.textContent = '已选自定义目录';
      sBadge.className = 'import-badge is-ok';
    } else if (info.sourceAvailable) {
      sBadge.textContent = '已检测到小狼毫';
      sBadge.className = 'import-badge is-ok';
    } else {
      sBadge.textContent = '未检测到小狼毫';
      sBadge.className = 'import-badge is-warn';
    }

    el('import-weasel-path').textContent = info.sourceAvailable
      ? info.sourceDisplay
      : (info.sourceDisplay ? info.sourceDisplay + '（目录不存在）' : '未检测到官方小狼毫目录');
    el('import-folder-path').textContent = state.pickedDisplay || '尚未选择';
    el('import-src-weasel').checked = state.sourceMode === 'weasel';
    el('import-src-folder').checked = state.sourceMode === 'folder';
    el('import-src-weasel').disabled = state.busy || !info.sourceAvailable;
    el('import-src-folder').disabled = state.busy;
    el('import-btn-pick-inline').disabled = state.busy;
    el('import-btn-refresh').disabled = state.busy;
  }

  function renderPlan() {
    const p = state.plan;
    if (!p) return;

    el('import-metric-selected').textContent =
      p.totalCount + ' 项 · ' + formatBytes(p.totalBytes);
    el('import-metric-conflicts').textContent = p.conflicts + ' 项';
    el('import-metric-excluded').textContent = (p.excluded + p.invalid) + ' 项';
    el('import-metric-space').textContent = formatBytes(p.requiredBytes);

    const notes = [];
    if (p.missingDeps > 0) notes.push('发现 ' + p.missingDeps + ' 个未解析的配置依赖（可在明细中查看）');
    if (p.invalid > 0) notes.push(p.invalid + ' 个文件未通过格式校验，已跳过');
    if (notes.length === 0) notes.push('只读扫描已完成，确认下方选项后即可开始导入。');
    el('import-summary-note').textContent = notes.join('；');

    for (const meta of CATEGORY_META) {
      const cat = p.categories[meta.key] || { count: 0, bytes: 0 };
      const cb = el('import-cat-' + meta.key);
      const row = cb ? cb.closest('.import-cat-row') : null;
      if (cb) {
        cb.checked = state.categories.has(meta.key);
        cb.disabled = state.busy;
      }
      if (row) row.classList.toggle('is-empty', cat.count === 0 && !state.categories.has(meta.key));
      el('import-cat-count-' + meta.key).textContent = String(cat.count);
      el('import-cat-bytes-' + meta.key).textContent = formatBytes(cat.bytes);
    }

    el('import-policy-keep').checked = state.conflict === 'keep';
    el('import-policy-replace').checked = state.conflict === 'replace';
    el('import-policy-keep').disabled = state.busy;
    el('import-policy-replace').disabled = state.busy;
    document.querySelectorAll('#import-policy-section .import-radio-card').forEach((card) => {
      card.classList.toggle('is-selected', card.dataset.policy === state.conflict);
    });

    // Details drawer
    const drawer = el('import-details-drawer');
    const toggleBtn = el('import-btn-toggle-details');
    drawer.hidden = !state.detailsOpen;
    toggleBtn.setAttribute('aria-expanded', state.detailsOpen ? 'true' : 'false');
    toggleBtn.textContent = state.detailsOpen ? '收起文件明细' : '展开文件明细';

    if (state.detailsOpen) {
      const pageLabel = '第 ' + state.detailsPage + ' / ' + state.detailsTotalPages + ' 页 · 共 ' + state.detailsTotalItems + ' 项';
      el('import-details-meta').textContent = pageLabel;
      el('import-pager-text').textContent = '第 ' + state.detailsPage + ' / ' + state.detailsTotalPages + ' 页';
      el('import-btn-prev-page').disabled = state.busy || state.detailsPage <= 1;
      el('import-btn-next-page').disabled = state.busy || state.detailsPage >= state.detailsTotalPages;

      const tbody = el('import-details-tbody');
      tbody.textContent = '';
      for (const item of state.detailsItems) {
        const tr = document.createElement('tr');
        const tdCat = document.createElement('td');
        tdCat.textContent = CATEGORY_LABEL[item.cat] || item.cat;
        const tdPath = document.createElement('td');
        tdPath.className = 'col-path';
        tdPath.textContent = item.path;
        const tdSize = document.createElement('td');
        tdSize.className = 'col-size import-tabular';
        tdSize.textContent = item.size > 0 ? formatBytes(item.size) : '—';
        const tdAct = document.createElement('td');
        const actInfo = ACTION_TEXT[item.action] || { text: item.action, cls: '' };
        const badge = document.createElement('span');
        badge.className = 'import-badge' + (actInfo.cls ? ' ' + actInfo.cls : '');
        const reasonStr = item.reason ? (REASON_TEXT[item.reason] || item.reason) : '';
        badge.textContent = reasonStr ? (actInfo.text + ' · ' + reasonStr) : actInfo.text;
        tdAct.appendChild(badge);
        tr.appendChild(tdCat);
        tr.appendChild(tdPath);
        tr.appendChild(tdSize);
        tr.appendChild(tdAct);
        tbody.appendChild(tr);
      }
    }

    // Confirmation facts
    el('import-confirm-source').textContent = p.sourceDisplay || '—';
    el('import-confirm-target').textContent = p.targetDisplay || '—';
    const addCount = Math.max(0, p.selectedFiles - p.replacements) + p.selectedSnapshots;
    el('import-confirm-add').textContent =
      addCount + ' 项（含 ' + p.selectedSnapshots + ' 份词库快照）';
    el('import-confirm-replace').textContent = p.replacements + ' 项';
    el('import-confirm-space').textContent =
      formatBytes(p.requiredBytes) + '（可用 ' + formatBytes(p.availableBytes) + '）';
    el('import-confirm-backup').textContent = p.backupPreview || '—';

    const needsLua = p.requiresLuaTrust || state.categories.has('lua');
    el('import-lua-trust-box').hidden = !needsLua;
    el('import-trust-lua').disabled = state.busy;

    const skinDirty = hasSkinDraftConflict();
    el('import-skin-draft-box').hidden = !skinDirty;

    const spaceErrBox = el('import-space-error-box');
    if (!p.spaceSufficient) {
      spaceErrBox.hidden = false;
      spaceErrBox.textContent =
        '目标磁盘可用空间不足：预计需要 ' + formatBytes(p.requiredBytes) +
        '，当前仅可用 ' + formatBytes(p.availableBytes) + '。请清理磁盘空间后重新扫描。';
    } else if (p.totalCount === 0) {
      spaceErrBox.hidden = false;
      spaceErrBox.textContent = '当前勾选类别下没有可导入的文件或词库快照，请至少勾选一项有数据的类别。';
    } else {
      spaceErrBox.hidden = true;
      spaceErrBox.textContent = '';
    }
  }

  function renderProgress() {
    buildStepperOnce();
    const prog = state.progress;
    const idx = Math.max(0, PHASE_ORDER.indexOf(prog.phase));
    const meta = PHASE_TEXT[prog.phase] || PHASE_TEXT.staging;

    el('import-progress-step-badge').textContent =
      '第 ' + (idx + 1) + ' / ' + PHASE_ORDER.length + ' 阶段';
    el('import-progress-title').textContent = meta.title;
    el('import-progress-count').textContent =
      prog.total > 0 ? (prog.completed + ' / ' + prog.total + ' 项') : '';

    const pct = prog.total > 0
      ? Math.min(100, Math.round((prog.completed / prog.total) * 100))
      : 0;
    const fill = el('import-progress-fill');
    const bar = el('import-progress-bar');
    fill.classList.toggle('is-indeterminate', prog.total === 0);
    fill.style.width = prog.total > 0 ? (pct + '%') : '';
    bar.setAttribute('aria-valuenow', String(pct));

    el('import-progress-cancel-note').textContent = prog.cancellable
      ? meta.cancel
      : '已进入写入/部署阶段，为确保配置与词库一致，当前阶段不可中断。';

    document.querySelectorAll('#import-stepper .import-step').forEach((stepEl, i) => {
      stepEl.classList.toggle('is-done', i < idx);
      stepEl.classList.toggle('is-active', i === idx);
    });
  }

  function renderResult() {
    const r = state.result;
    if (!r) return;

    const card = el('import-stage-result');
    card.classList.remove('is-ok', 'is-warn', 'is-error', 'is-recovery');
    const badge = el('import-result-badge');
    badge.className = 'import-badge';

    let title = '导入已完成';
    let badgeText = '已完成';
    let cardCls = 'is-ok';
    let badgeCls = 'is-ok';

    const isRecovery = Boolean(r.recoveryRequired || r.code === 'recovery_required');
    if (isRecovery) {
      title = '需要手动恢复：导入中断且自动回滚未能完整收尾';
      badgeText = '需手动恢复';
      cardCls = 'is-error';
      badgeCls = 'is-error';
    } else if (r.code === 'partial_dictionary_import') {
      title = '配置已部署生效，部分用户词库快照合并未完成';
      badgeText = '部分成功';
      cardCls = 'is-warn';
      badgeCls = 'is-warn';
    } else if (r.code === 'import_cancelled') {
      title = '导入已安全取消';
      badgeText = '已取消';
      cardCls = 'is-warn';
      badgeCls = 'is-warn';
    } else if (!r.ok) {
      title = '导入失败并已安全回滚';
      badgeText = '已回滚';
      cardCls = 'is-error';
      badgeCls = 'is-error';
    } else if (r.reloadPending) {
      title = '导入与部署已完成（待输入法服务重载）';
      badgeText = '待重载';
      cardCls = 'is-warn';
      badgeCls = 'is-warn';
    } else if (r.skippedFiles > 0) {
      title = '导入已完成（含已跳过项）';
      badgeText = '含跳过项';
      cardCls = 'is-ok';
      badgeCls = 'is-warn';
    }

    card.classList.add(cardCls);
    if (isRecovery) card.classList.add('is-recovery');
    badge.classList.add(badgeCls);
    badge.textContent = badgeText;
    el('import-result-title').textContent = title;
    el('import-result-desc').textContent = IMPORT_TEXT[r.code] || r.code || '';

    el('import-res-files').textContent = String(r.filesPublished);
    el('import-res-backups').textContent = String(r.filesBackedUp);
    el('import-res-skipped').textContent = String(r.skippedFiles);
    el('import-res-dicts-ok').textContent = String(r.dictsRestored);
    el('import-res-dicts-fail').textContent = String(r.dictsFailed);
    el('import-res-dicts-skip').textContent = String(r.dictsUnattempted);

    const hasBackup = Boolean(r.backupDisplay);
    el('import-res-backup-wrap').hidden = !hasBackup;
    if (hasBackup) el('import-res-backup-path').textContent = r.backupDisplay;

    el('import-res-recovery-wrap').hidden = !(r.recoveryRequired || r.code === 'recovery_required');

    const affectedWrap = el('import-res-affected-wrap');
    const affectedList = el('import-res-affected-list');
    affectedList.textContent = '';
    if (r.affected && r.affected.length > 0) {
      affectedWrap.hidden = false;
      for (const p of r.affected) {
        const li = document.createElement('li');
        li.textContent = p;
        affectedList.appendChild(li);
      }
    } else {
      affectedWrap.hidden = true;
    }

    el('import-res-partial-hint').hidden = r.code !== 'partial_dictionary_import';
  }

  function renderFooter() {
    const canScan = state.info.canImport && Boolean(activeSourceToken()) && !state.busy;
    const btnPick = el('import-btn-pick');
    const btnScan = el('import-btn-scan');
    const btnRescan = el('import-btn-rescan');
    const btnCommit = el('import-btn-commit');
    const btnCancel = el('import-btn-cancel');
    const btnBack = el('import-btn-back');

    btnPick.hidden = !(state.stage === 'idle' || state.stage === 'empty');
    btnScan.hidden = state.stage !== 'idle';
    btnRescan.hidden = !(state.stage === 'plan' || state.stage === 'empty');
    btnCommit.hidden = state.stage !== 'plan';
    btnCancel.hidden = state.stage !== 'progress';
    btnBack.hidden = state.stage !== 'result';

    btnPick.disabled = state.busy;
    btnScan.disabled = !canScan;
    btnRescan.disabled = !canScan;

    if (state.stage === 'plan' && state.plan) {
      const p = state.plan;
      const needsLua = p.requiresLuaTrust || state.categories.has('lua');
      const luaOk = !needsLua || el('import-trust-lua').checked;
      const skinOk = !hasSkinDraftConflict();
      btnCommit.disabled =
        state.busy || !state.info.canImport || !p.canCommit || !p.spaceSufficient ||
        p.totalCount === 0 || !luaOk || !skinOk;
    }

    if (state.stage === 'progress') {
      btnCancel.disabled = !state.progress.cancellable || state.cancelling;
      btnCancel.textContent = state.cancelling ? '正在安全取消…' : '取消导入';
    }
    btnBack.disabled = state.busy;
  }

  function renderAll() {
    buildCategoryRowsOnce();
    renderOverview();

    el('import-stage-idle').hidden = state.stage !== 'idle' || !state.info.canImport;
    el('import-stage-empty').hidden = state.stage !== 'empty';
    el('import-stage-plan').hidden = state.stage !== 'plan';
    el('import-stage-progress').hidden = state.stage !== 'progress';
    el('import-stage-result').hidden = state.stage !== 'result';

    if (state.stage === 'empty' && state.plan) {
      const isLdb = state.plan.leveldbOnly;
      el('import-empty-title').textContent = isLdb
        ? '仅检测到原生 LevelDB 词库目录，未找到可导入的文本快照'
        : '所选来源目录中没有可导入的 Rime 配置、词库或皮肤';
      el('import-empty-desc').textContent = isLdb
        ? '所选目录中包含 *.userdb/ 文件夹，但没有 *.userdb.txt 快照。紫毫为保障跨版本兼容与数据安全，不直接拷贝原始 LevelDB 数据库。'
        : '目录为空，或其中的文件均属于机器状态、编译产物等受排除项。你可以选择其他目录或重新扫描。';
      el('import-leveldb-steps').hidden = !isLdb;
    } else if (state.stage === 'plan') {
      renderPlan();
    } else if (state.stage === 'progress') {
      renderProgress();
    } else if (state.stage === 'result') {
      renderResult();
    }
    renderFooter();
  }

  function requestInfo() {
    setStatus('', '正在检测目标与来源目录…');
    postImport('import.info', {});
  }

  function requestScan() {
    const src = activeSourceToken();
    if (!src || !state.info.canImport || state.busy) return;
    state.detailsOpen = false;
    state.detailsPage = 1;
    state.detailsItems = [];
    setStatus('', '正在只读扫描源目录…');
    postImport('import.scan', {
      source: src,
      categories: Array.from(state.categories).join(','),
      conflict: state.conflict
    });
  }

  function requestDetails(page) {
    if (!state.plan || !state.plan.plan) return;
    postImport('import.details', {
      plan: state.plan.plan,
      page: page || 1
    });
  }

  function requestCommit() {
    if (!state.plan || !state.plan.plan || state.busy) return;
    const needsLua = state.plan.requiresLuaTrust || state.categories.has('lua');
    if (needsLua && !el('import-trust-lua').checked) {
      setStatus('warn', 'import_lua_trust_required');
      return;
    }
    if (hasSkinDraftConflict()) {
      setStatus('warn', 'import_skin_draft_dirty');
      return;
    }
    state.stage = 'progress';
    state.cancelling = false;
    state.progress = { phase: 'staging', completed: 0, total: 0, cancellable: true };
    renderAll();
    postImport('import.commit', {
      plan: state.plan.plan,
      confirm: '1',
      trustLua: el('import-trust-lua').checked ? '1' : '0'
    });
  }

  // Event bindings
  el('import-btn-refresh').addEventListener('click', () => {
    state.plan = null;
    state.stage = 'idle';
    requestInfo();
  });
  el('import-btn-pick').addEventListener('click', () => postImport('import.pick', {}));
  el('import-btn-pick-inline').addEventListener('click', () => postImport('import.pick', {}));
  el('import-empty-btn-pick').addEventListener('click', () => postImport('import.pick', {}));
  el('import-btn-scan').addEventListener('click', requestScan);
  el('import-btn-rescan').addEventListener('click', requestScan);
  el('import-empty-btn-rescan').addEventListener('click', requestScan);
  el('import-btn-commit').addEventListener('click', requestCommit);
  el('import-btn-cancel').addEventListener('click', () => {
    if (!state.activeOperation || !state.progress.cancellable || state.cancelling) return;
    state.cancelling = true;
    renderFooter();
    postImport('import.cancel', { operation: state.activeOperation });
  });
  el('import-btn-back').addEventListener('click', () => {
    state.result = null;
    state.plan = null;
    state.stage = 'idle';
    requestInfo();
    renderAll();
  });

  el('import-src-weasel').addEventListener('change', () => {
    if (el('import-src-weasel').checked) {
      state.sourceMode = 'weasel';
      state.plan = null;
      state.stage = 'idle';
      renderAll();
    }
  });
  el('import-src-folder').addEventListener('change', () => {
    if (el('import-src-folder').checked) {
      state.sourceMode = 'folder';
      if (!state.pickedToken) {
        postImport('import.pick', {});
      } else {
        state.plan = null;
        state.stage = 'idle';
        renderAll();
      }
    }
  });

  el('import-policy-keep').addEventListener('change', () => {
    if (el('import-policy-keep').checked && state.conflict !== 'keep') {
      state.conflict = 'keep';
      if (state.stage === 'plan' && !state.busy) requestScan();
      else renderAll();
    }
  });
  el('import-policy-replace').addEventListener('change', () => {
    if (el('import-policy-replace').checked && state.conflict !== 'replace') {
      state.conflict = 'replace';
      if (state.stage === 'plan' && !state.busy) requestScan();
      else renderAll();
    }
  });

  el('import-btn-toggle-details').addEventListener('click', () => {
    state.detailsOpen = !state.detailsOpen;
    if (state.detailsOpen && state.detailsItems.length === 0) {
      requestDetails(1);
    }
    renderAll();
  });
  el('import-btn-prev-page').addEventListener('click', () => {
    if (state.detailsPage > 1) requestDetails(state.detailsPage - 1);
  });
  el('import-btn-next-page').addEventListener('click', () => {
    if (state.detailsPage < state.detailsTotalPages) requestDetails(state.detailsPage + 1);
  });

  el('import-trust-lua').addEventListener('change', renderFooter);
  el('import-btn-goto-skin').addEventListener('click', () => {
    if (window.HareShell) window.HareShell.switchTab('skin');
  });

  window.addEventListener('hare:dirty-change', () => {
    if (state.stage === 'plan') renderAll();
  });

  // Shell hooks
  if (window.HareShell) {
    window.HareShell.onTabActivate('import', () => {
      if (!state.initialized) {
        state.initialized = true;
        renderAll();
        requestInfo();
      } else {
        renderAll();
      }
    });
    window.HareShell.onGlobalBusy((on, op) => {
      state.busy = on;
      if (on && op && op !== 'import') {
        setStatus('', '另一项任务正在运行…');
      }
      renderAll();
    });
  }

  // Host message listener
  if (window.chrome && window.chrome.webview) {
    window.chrome.webview.addEventListener('message', (event) => {
      const { verb, values } = decodeMsg(event.data);
      if (!verb.startsWith('import.')) return;

      if (verb === 'import.info') {
        state.info = {
          targetDisplay: values.targetDisplay || '',
          targetOrigin: values.targetOrigin || 'default',
          targetExists: values.targetExists === '1',
          sourceDisplay: values.sourceDisplay || '',
          sourceAvailable: values.sourceAvailable === '1',
          shared: values.shared === '1',
          unresolvedJournal: values.unresolvedJournal === '1',
          unresolvedBackupDisplay: values.unresolvedBackupDisplay || '',
          canImport: values.canImport === '1',
          code: values.code || ''
        };
        if (!state.info.sourceAvailable && state.pickedToken) {
          state.sourceMode = 'folder';
        }
        if (state.info.shared) {
          setStatus('warn', 'import_shared_dir');
        } else if (state.info.unresolvedJournal) {
          setStatus('error', 'import_unresolved_journal');
        } else if (!state.info.canImport && state.info.code) {
          setStatus('error', state.info.code);
        } else {
          setStatus('', '就绪，等待扫描');
        }
        renderAll();
        return;
      }

      if (verb === 'import.source') {
        if (values.source) {
          state.pickedToken = values.source;
          state.pickedDisplay = values.display || '';
          state.sourceMode = 'folder';
          state.plan = null;
          state.stage = 'idle';
          setStatus('', '已选择来源目录，可点击「扫描源目录」');
        } else if (state.sourceMode === 'folder' && !state.pickedToken && state.info.sourceAvailable) {
          state.sourceMode = 'weasel';
        }
        renderAll();
        return;
      }

      if (verb === 'import.plan') {
        const cats = {};
        for (const meta of CATEGORY_META) {
          cats[meta.key] = {
            count: Number(values['cat.' + meta.key + '.count']) || 0,
            bytes: Number(values['cat.' + meta.key + '.bytes']) || 0,
            conflicts: Number(values['cat.' + meta.key + '.conflicts']) || 0
          };
        }
        state.plan = {
          plan: values.plan || '',
          source: values.source || '',
          sourceDisplay: values.sourceDisplay || '',
          targetDisplay: values.targetDisplay || '',
          conflict: values.conflict || state.conflict,
          categories: cats,
          totalCount: Number(values.totalCount) || 0,
          selectedFiles: Number(values.selectedFiles) || 0,
          selectedSnapshots: Number(values.selectedSnapshots) || 0,
          totalBytes: Number(values.totalBytes) || 0,
          conflicts: Number(values.conflicts) || 0,
          replacements: Number(values.replacements) || 0,
          excluded: Number(values.excluded) || 0,
          invalid: Number(values.invalid) || 0,
          missingDeps: Number(values.missingDeps) || 0,
          requiredBytes: Number(values.requiredBytes) || 0,
          availableBytes: Number(values.availableBytes) || 0,
          spaceSufficient: values.spaceSufficient !== '0',
          requiresLuaTrust: values.requiresLuaTrust === '1',
          leveldbOnly: values.leveldbOnly === '1',
          canCommit: values.canCommit === '1',
          backupPreview: values.backupPreview || ''
        };
        el('import-trust-lua').checked = false;

        if (state.plan.totalCount === 0 && (state.plan.leveldbOnly || state.categories.size >= 5)) {
          state.stage = 'empty';
          setStatus(state.plan.leveldbOnly ? 'warn' : '', state.plan.leveldbOnly
            ? '仅检测到原生 LevelDB 目录，请先导出文本快照'
            : '未在来源目录找到可导入的数据');
        } else {
          state.stage = 'plan';
          setStatus('', '已扫描：共 ' + state.plan.totalCount + ' 项可导入（含 ' + state.plan.conflicts + ' 项冲突）');
        }
        renderAll();
        return;
      }

      if (verb === 'import.details') {
        if (values.ok === '0') {
          setStatus('warn', values.code || 'import_plan_expired');
          return;
        }
        state.detailsPage = Number(values.page) || 1;
        state.detailsTotalPages = Number(values.totalPages) || 1;
        state.detailsTotalItems = Number(values.totalItems) || 0;
        const count = Number(values.count) || 0;
        const rows = [];
        for (let i = 0; i < count; i++) {
          rows.push({
            cat: values['cat.' + i] || '',
            path: values['path.' + i] || '',
            size: Number(values['size.' + i]) || 0,
            action: values['action.' + i] || '',
            reason: values['reason.' + i] || ''
          });
        }
        state.detailsItems = rows;
        renderAll();
        return;
      }

      if (verb === 'import.progress') {
        state.activeOperation = values.operation || state.activeOperation;
        state.progress = {
          phase: values.phase || 'staging',
          completed: Number(values.completed) || 0,
          total: Number(values.total) || 0,
          cancellable: values.cancellable === '1'
        };
        if (values.phase !== 'scanning') {
          state.stage = 'progress';
        }
        const meta = PHASE_TEXT[state.progress.phase] || PHASE_TEXT.staging;
        setStatus('', meta.title);
        renderAll();
        return;
      }

      if (verb === 'import.result') {
        state.activeOperation = '';
        state.cancelling = false;
        const code = values.code || '';
        const ok = values.ok === '1';

        // Protocol / busy / scan precondition errors stay on current screen
        const stayOnScreenCodes = new Set([
          'import_busy', 'import_protocol_error', 'import_source_unavailable',
          'import_source_overlap', 'import_source_unsafe', 'import_source_limit_exceeded',
          'import_plan_expired', 'import_lua_trust_required', 'import_skin_draft_dirty',
          'import_config_draft_dirty',
          'import_shared_dir', 'import_unresolved_journal', 'import_target_changed',
          'import_target_error',
          'import_volume_unsupported', 'import_server_unreachable',
          'import_invalid_installation', 'import_space_insufficient'
        ]);
        if (!ok && stayOnScreenCodes.has(code) && state.stage !== 'progress') {
          const lvl = (code === 'import_shared_dir' || code === 'import_source_unavailable' ||
            code === 'import_plan_expired' || code === 'import_lua_trust_required' ||
            code === 'import_skin_draft_dirty' ||
            code === 'import_config_draft_dirty') ? 'warn' : 'error';
          setStatus(lvl, code);
          renderAll();
          return;
        }

        const affectedCount = Number(values.affectedCount) || 0;
        const affected = [];
        for (let i = 0; i < affectedCount; i++) {
          if (values['affected.' + i]) affected.push(values['affected.' + i]);
        }
        state.result = {
          ok,
          code,
          failurePhase: values.failurePhase || '',
          filesPublished: Number(values.filesPublished) || 0,
          skippedFiles: Number(values.skippedFiles) || 0,
          filesBackedUp: Number(values.filesBackedUp) || 0,
          dictsRestored: Number(values.dictsRestored) || 0,
          dictsFailed: Number(values.dictsFailed) || 0,
          dictsUnattempted: Number(values.dictsUnattempted) || 0,
          backupDisplay: values.backupDisplay || '',
          journalDisplay: values.journalDisplay || '',
          recoveryRequired: values.recoveryRequired === '1',
          reloadPending: values.reloadPending === '1',
          cleanupPending: values.cleanupPending === '1',
          affected
        };
        state.stage = 'result';
        const lvl = ok ? (state.result.reloadPending ? 'warn' : 'ok')
          : (code === 'partial_dictionary_import' ? 'warn'
            : (code === 'import_cancelled' ? '' : 'error'));
        setStatus(lvl, code);
        renderAll();
      }
    });
  }
})();
