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
    conflict: 'default.custom.yaml 或方案目录已被外部修改。当前草稿已保留，请核对或重新载入后再保存。',
    draft_conflict: 'default.custom.yaml 当前正被其他工作区的未保存草稿占用。',
    base_file_conflict: '检测到用户目录存在旧版基础配置（default.yaml 或 weasel.yaml 的 config_version 低于共享目录），继续部署会被 Rime 移入 trash；请移除旧副本改用 *.custom.yaml 或提高其 config_version 后重试。',
    unsupported_yaml: '现有 default.custom.yaml 包含暂不支持自动改写的结构（如别名、合并键或重叠路径），原文件未改动。',
    validation_failed: '配置未通过校验（如方案列表为空或包含无效项），请修正后重试。',
    invalid_key: '快捷键格式不受支持。请使用如 Control+grave、Control+Shift+grave、F4 等合法 Rime 快捷键。',
    key_conflict: '快捷键与已启用方案的“符号候选展开键”冲突，请更换其他组合键。',
    backup_failed: '写入前创建备份失败，已中止操作，原文件未被改动。',
    maintenance_failed: '无法安全通知紫毫输入法进入维护模式（服务无响应），请重启输入法服务后重试。',
    deploy_failed_rolled_back: '部署校验失败，已自动回滚并恢复原有配置；当前编辑草稿已保留供修正。',
    deploy_failed: '重新部署失败，未改动任何自定义配置文件。',
    reload_failed: '配置已部署生效，但通知输入法服务恢复失败；请手动重启紫毫输入法。',
    recovery_required: '部署或自动回滚未能完整收尾，已停止自动写入。请保留并核对下方备份路径后手动恢复。',
    read_failed: '无法生成安全的会话校验令牌，请刷新状态后重试。',
    schema_list_failed: '读取输入方案目录失败，请确认用户目录可访问后重试。',
    tool_confirm_required: '该外部工具指向的目录与紫毫不同或尚未确认，请先确认提示后再启动。',
    tool_changed: '检测到目标外部工具可执行文件已变更或不再匹配，已中止启动；请刷新检测。',
    tool_stale_token: '工具启动令牌已过期，请刷新外部工具列表后重试。',
    tool_launch_failed: '无法启动该外部工具，请检查文件权限或路径是否存在。',
    dict_handoff_failed: '无法切换到用户词典管理，请关闭其他部署窗口后重试。',
    open_dir_failed: '无法打开目标文件夹，请检查目录是否存在或访问权限。'
  };

  const RELATION_TEXT = {
    same: '已确认同一目录',
    different: '指向不同目录',
    unknown: '目标目录未确认'
  };

  const EVIDENCE_TEXT = {
    verified: '配置已核实',
    documented_default: '按文档默认路径推断',
    unknown: '无法核实目标目录'
  };

  const state = {
    nextReq: 50000,
    pendingReqs: new Map(),
    initialized: false,
    loading: false,
    busy: false,
    globalBusy: false,
    revision: '',
    draftToken: '',
    dirty: false,
    recoveryRequired: false,
    unsupportedYaml: false,
    userDir: '',
    fixOrder: false,
    enabledIds: [],
    enabledNames: [],
    enabledAvail: [],
    hotkeys: [],
    defaultHotkeys: ['Control+grave', 'Control+Shift+grave', 'F4'],
    pageSize: 5,
    savedPageSize: 5,
    syncPageSizeSchemas: [],
    userTouchedSyncSchemas: new Set(),
    schemaPageOverrides: [],
    stage8Keys: [],
    availItems: [],
    availPage: 1,
    availTotalPages: 1,
    availTotalItems: 0,
    searchQuery: '',
    searchTimer: null,
    toolsLoaded: false,
    tools: [],
    confirmToolToken: '',
    pendingAction: null
  };

  function post(verb, fields, kind) {
    const reqId = (window.HareShell && typeof window.HareShell.nextRequestId === 'function')
      ? window.HareShell.nextRequestId()
      : (++state.nextReq);
    state.pendingReqs.set(String(reqId), kind || verb);
    const parts = [verb, 'request=' + encodeURIComponent(String(reqId))];
    if (fields) {
      for (const [k, v] of Object.entries(fields)) {
        if (v !== undefined && v !== null) {
          parts.push(k + '=' + encodeURIComponent(String(v)));
        }
      }
    }
    window.chrome.webview.postMessage(parts.join(US));
    return reqId;
  }

  function splitPipe(raw) {
    if (!raw) return [];
    return raw.split('|').filter((x) => x.length > 0);
  }

  function parsePageSizeOverrides(raw) {
    if (!raw) return [];
    const out = [];
    for (const line of raw.split('\n')) {
      if (!line) continue;
      const parts = line.split('\t');
      if (parts.length < 5) continue;
      const ps = parseInt(parts[1], 10);
      if (!parts[0] || !Number.isFinite(ps) || ps <= 0) continue;
      out.push({
        schemaId: parts[0],
        effectivePageSize: ps,
        directCustomPatch: parts[2] === '1',
        sourceDefined: parts[3] === '1',
        schemaName: parts.slice(4).join('\t') || parts[0]
      });
    }
    return out;
  }

  function overrideSourceLabel(ov) {
    if (ov.directCustomPatch && ov.sourceDefined) return '来自方案自定义配置及方案基础定义';
    if (ov.directCustomPatch) return '来自方案自定义配置';
    if (ov.sourceDefined) return '来自方案基础定义';
    return '来自方案有效配置';
  }

  function setStatus(level, text) {
    const node = el('sc-status');
    if (!node) return;
    node.className = 'sc-status' + (level ? ' ' + level : '');
    node.textContent = text || '';
  }

  function showAlert(kind, title, desc, pathText, showReload) {
    const box = el('sc-alert');
    if (!box) return;
    box.className = kind === 'recovery'
      ? 'cfg-banner is-recovery'
      : (kind === 'error' ? 'cfg-banner is-error' : 'cfg-conflict-banner');
    el('sc-alert-title').textContent = title || '';
    el('sc-alert-desc').textContent = desc || '';
    const p = el('sc-alert-path');
    if (pathText) {
      p.textContent = pathText;
      p.hidden = false;
    } else {
      p.textContent = '';
      p.hidden = true;
    }
    el('sc-alert-reload-btn').hidden = !showReload;
    box.hidden = false;
  }

  function hideAlert() {
    const box = el('sc-alert');
    if (box) box.hidden = true;
  }

  function setDirty(on) {
    state.dirty = Boolean(on);
    if (window.HareShell) {
      window.HareShell.notifyDirtyChange('schemas', state.dirty);
    }
    updateFooterButtons();
  }

  function isLocked() {
    return state.loading || state.busy || state.globalBusy;
  }

  function updateFooterButtons() {
    const locked = isLocked();
    const ro = state.unsupportedYaml || state.recoveryRequired;
    if (el('sc-apply-btn')) el('sc-apply-btn').disabled = locked || ro || !state.dirty || !state.draftToken;
    if (el('sc-discard-btn')) el('sc-discard-btn').disabled = locked || !state.draftToken;
    if (el('sc-refresh-btn')) el('sc-refresh-btn').disabled = locked;
    if (el('sc-redeploy-btn')) el('sc-redeploy-btn').disabled = locked;
    if (el('sc-dict-btn')) el('sc-dict-btn').disabled = locked;
    if (el('sc-tools-refresh-btn')) el('sc-tools-refresh-btn').disabled = locked;
    if (el('sc-hk-add-btn')) el('sc-hk-add-btn').disabled = locked || ro;
    if (el('sc-hk-reset-btn')) el('sc-hk-reset-btn').disabled = locked || ro;
    if (el('sc-hk-input')) el('sc-hk-input').disabled = locked || ro;
    if (el('sc-page-size')) el('sc-page-size').disabled = locked || ro;
    if (el('sc-ps-dec')) el('sc-ps-dec').disabled = locked || ro || state.pageSize <= 1;
    if (el('sc-ps-inc')) el('sc-ps-inc').disabled = locked || ro || state.pageSize >= 10;
    document.querySelectorAll('#schemas-root .sc-preset-btn').forEach((b) => {
      b.disabled = locked || ro;
    });
  }

  function ensureDraft(thenFn) {
    if (state.unsupportedYaml || state.recoveryRequired || !state.revision) return;
    if (state.draftToken) {
      thenFn(state.draftToken);
      return;
    }
    state.pendingAction = thenFn;
    post('schemas.begin', { revision: state.revision }, 'begin');
  }

  function renderEnabledList() {
    const list = el('sc-enabled-list');
    const empty = el('sc-enabled-empty');
    if (!list) return;
    list.textContent = '';

    const count = state.enabledIds.length;
    el('sc-enabled-count').textContent = count + ' 项';
    el('sc-fix-order-note').hidden = !state.fixOrder;

    if (count === 0) {
      empty.hidden = false;
      return;
    }
    empty.hidden = true;

    const locked = isLocked() || state.unsupportedYaml;
    for (let i = 0; i < count; i++) {
      const id = state.enabledIds[i];
      const name = state.enabledNames[i] || id;
      const avail = state.enabledAvail[i] !== '0';

      const row = document.createElement('div');
      row.className = 'sc-row';
      row.setAttribute('role', 'listitem');
      row.tabIndex = 0;
      row.dataset.schemaId = id;
      row.addEventListener('keydown', (e) => {
        if (locked) return;
        if (e.altKey && e.key === 'ArrowUp' && i > 0) {
          e.preventDefault();
          moveSchema(id, i - 1);
        } else if (e.altKey && e.key === 'ArrowDown' && i + 1 < count) {
          e.preventDefault();
          moveSchema(id, i + 1);
        }
      });

      const main = document.createElement('div');
      main.className = 'sc-row-main';

      const num = document.createElement('span');
      num.className = 'sc-order-num cfg-tabular';
      num.textContent = String(i + 1) + '.';
      main.appendChild(num);

      const info = document.createElement('div');
      info.className = 'sc-row-info';

      const titleLine = document.createElement('div');
      titleLine.className = 'sc-row-title-line';
      const titleSpan = document.createElement('span');
      titleSpan.className = 'sc-row-name';
      titleSpan.textContent = name;
      titleLine.appendChild(titleSpan);
      if (!avail) {
        const badge = document.createElement('span');
        badge.className = 'cfg-badge is-warn';
        badge.textContent = '源方案缺失';
        titleLine.appendChild(badge);
      }
      info.appendChild(titleLine);

      const sub = document.createElement('div');
      sub.className = 'sc-row-sub sc-mono';
      sub.textContent = id;
      info.appendChild(sub);

      main.appendChild(info);
      row.appendChild(main);

      const actions = document.createElement('div');
      actions.className = 'sc-row-actions';

      const upBtn = document.createElement('button');
      upBtn.type = 'button';
      upBtn.className = 'sc-btn-icon';
      upBtn.textContent = '↑';
      upBtn.title = '上移（Alt+↑）';
      upBtn.setAttribute('aria-label', '上移 ' + name);
      upBtn.disabled = locked || i === 0;
      upBtn.addEventListener('click', () => moveSchema(id, i - 1));
      actions.appendChild(upBtn);

      const downBtn = document.createElement('button');
      downBtn.type = 'button';
      downBtn.className = 'sc-btn-icon';
      downBtn.textContent = '↓';
      downBtn.title = '下移（Alt+↓）';
      downBtn.setAttribute('aria-label', '下移 ' + name);
      downBtn.disabled = locked || i + 1 >= count;
      downBtn.addEventListener('click', () => moveSchema(id, i + 1));
      actions.appendChild(downBtn);

      const rmBtn = document.createElement('button');
      rmBtn.type = 'button';
      rmBtn.className = 'sc-btn-sm';
      rmBtn.textContent = avail ? '停用' : '移除';
      rmBtn.disabled = locked || count <= 1;
      if (count <= 1) {
        rmBtn.title = '至少需保留一个启用中的输入方案';
      }
      rmBtn.addEventListener('click', () => toggleSchema(id, false));
      actions.appendChild(rmBtn);

      row.appendChild(actions);
      list.appendChild(row);
    }
  }

  function renderAvailList() {
    const list = el('sc-avail-list');
    const empty = el('sc-avail-empty');
    if (!list) return;
    list.textContent = '';

    el('sc-avail-count').textContent = state.availTotalItems + ' 项';

    if (state.availItems.length === 0) {
      empty.hidden = false;
    } else {
      empty.hidden = true;
    }

    const enabledSet = new Set(state.enabledIds);
    const locked = isLocked() || state.unsupportedYaml;

    for (const item of state.availItems) {
      const isEnabled = enabledSet.has(item.id);
      const row = document.createElement('div');
      row.className = 'sc-row';
      row.setAttribute('role', 'listitem');

      const info = document.createElement('div');
      info.className = 'sc-row-info';

      const titleLine = document.createElement('div');
      titleLine.className = 'sc-row-title-line';
      const nameSpan = document.createElement('span');
      nameSpan.className = 'sc-row-name';
      nameSpan.textContent = item.name || item.id;
      titleLine.appendChild(nameSpan);
      if (item.ver) {
        const verBadge = document.createElement('span');
        verBadge.className = 'cfg-badge';
        verBadge.textContent = item.ver;
        titleLine.appendChild(verBadge);
      }
      info.appendChild(titleLine);

      const sub = document.createElement('div');
      sub.className = 'sc-row-sub';
      sub.textContent = item.id + (item.desc ? ' · ' + item.desc : '');
      info.appendChild(sub);

      row.appendChild(info);

      const actions = document.createElement('div');
      actions.className = 'sc-row-actions';

      const detBtn = document.createElement('button');
      detBtn.type = 'button';
      detBtn.className = 'sc-btn-sm';
      detBtn.textContent = '详情';
      detBtn.disabled = isLocked() || !state.revision;
      detBtn.addEventListener('click', () => {
        post('schemas.detail', { revision: state.revision, item: item.id }, 'detail');
      });
      actions.appendChild(detBtn);

      if (isEnabled) {
        const badge = document.createElement('span');
        badge.className = 'cfg-badge is-ok';
        badge.textContent = '已启用';
        actions.appendChild(badge);
      } else {
        const addBtn = document.createElement('button');
        addBtn.type = 'button';
        addBtn.className = 'sc-btn-sm';
        addBtn.textContent = '启用';
        addBtn.disabled = locked;
        addBtn.addEventListener('click', () => toggleSchema(item.id, true));
        actions.appendChild(addBtn);
      }

      row.appendChild(actions);
      list.appendChild(row);
    }

    const pager = el('sc-pager');
    if (state.availTotalPages > 1) {
      pager.hidden = false;
      el('sc-pager-info').textContent =
        '第 ' + state.availPage + ' / ' + state.availTotalPages + ' 页（共 ' + state.availTotalItems + ' 项）';
      el('sc-prev-page').disabled = isLocked() || state.availPage <= 1;
      el('sc-next-page').disabled = isLocked() || state.availPage >= state.availTotalPages;
    } else {
      pager.hidden = true;
    }
  }

  function renderHotkeysAndPageSize() {
    const pills = el('sc-hk-pills');
    if (pills) {
      pills.textContent = '';
      const locked = isLocked() || state.unsupportedYaml;
      state.hotkeys.forEach((hk, idx) => {
        const pill = document.createElement('span');
        pill.className = 'sc-pill';
        pill.setAttribute('role', 'listitem');

        const code = document.createElement('span');
        code.textContent = hk;
        pill.appendChild(code);

        const del = document.createElement('button');
        del.type = 'button';
        del.className = 'sc-pill-del';
        del.textContent = '×';
        del.setAttribute('aria-label', '移除快捷键 ' + hk);
        del.disabled = locked || state.hotkeys.length <= 1;
        del.addEventListener('click', () => {
          const next = state.hotkeys.filter((_, i) => i !== idx);
          commitHotkeys(next);
        });
        pill.appendChild(del);
        pills.appendChild(pill);
      });
    }

    const s8Hint = el('sc-stage8-hint');
    if (s8Hint) {
      const activeSet = new Set(state.enabledIds);
      const relevant = state.stage8Keys.filter((pair) => {
        const eq = pair.indexOf('=');
        return eq > 0 && activeSet.has(pair.slice(eq + 1));
      });
      if (relevant.length > 0) {
        s8Hint.textContent = '当前已启用方案占用的符号候选展开键：' +
          relevant.map((p) => p.replace('=', '（') + '）').join('、') + '；切换快捷键不可与其冲突。';
        s8Hint.hidden = false;
      } else {
        s8Hint.hidden = true;
      }
    }

    const psInput = el('sc-page-size');
    if (psInput) psInput.value = String(state.pageSize);

    const wxHint = el('sc-ps-wanxiang-hint');
    if (wxHint) {
      const hasWanxiang = state.enabledIds.some((id) =>
        id.toLowerCase().startsWith('wanxiang'));
      if (state.pageSize > 6 && hasWanxiang) {
        wxHint.textContent = '提示：万象方案默认将数字键 7–0 预留给声调辅助筛选，建议将候选数保持在 6 以内。';
        wxHint.hidden = false;
      } else {
        wxHint.hidden = true;
      }
    }

    const ovBox = el('sc-ps-override-box');
    const ovSummary = el('sc-ps-override-summary');
    const ovList = el('sc-ps-override-list');
    if (ovBox && ovSummary && ovList) {
      if (state.schemaPageOverrides.length > 0) {
        const locked = isLocked() || state.unsupportedYaml || state.recoveryRequired;
        const summaryParts = state.schemaPageOverrides.map((ov) =>
          '「' + ov.schemaName + '」当前单独设为 ' + ov.effectivePageSize + '（' + overrideSourceLabel(ov) + '）');
        ovSummary.textContent = '默认 ' + state.pageSize + ' · ' + summaryParts.join('；');

        ovList.textContent = '';
        const selectedSet = new Set(state.syncPageSizeSchemas);
        for (const ov of state.schemaPageOverrides) {
          if (!ov.directCustomPatch && !ov.sourceDefined) continue;
          const row = document.createElement('label');
          row.className = 'sc-override-item';

          const cb = document.createElement('input');
          cb.type = 'checkbox';
          cb.className = 'sc-override-checkbox';
          cb.checked = selectedSet.has(ov.schemaId);
          cb.disabled = locked;
          cb.addEventListener('change', () => {
            state.userTouchedSyncSchemas.add(ov.schemaId);
            const next = new Set(state.syncPageSizeSchemas);
            if (cb.checked) next.add(ov.schemaId);
            else next.delete(ov.schemaId);
            commitSyncPageSizeSchemas(Array.from(next));
          });
          row.appendChild(cb);

          const text = document.createElement('span');
          if (ov.sourceDefined) {
            text.textContent = '保存时将「' + ov.schemaName + '」的单独候选数同步设为 ' + state.pageSize;
          } else {
            text.textContent = '保存时清除「' + ov.schemaName + '」的单独候选数覆盖（改用全局值 ' + state.pageSize + '）';
          }
          row.appendChild(text);
          ovList.appendChild(row);
        }
        ovBox.hidden = false;
      } else {
        ovSummary.textContent = '';
        ovList.textContent = '';
        ovBox.hidden = true;
      }
    }
    updateFooterButtons();
  }

  function renderTools() {
    el('sc-hare-dir').textContent = state.userDir || '—';
    const list = el('sc-tools-list');
    const empty = el('sc-tools-empty');
    if (!list) return;
    list.textContent = '';

    if (state.tools.length === 0) {
      empty.hidden = false;
      return;
    }
    empty.hidden = true;

    for (const tool of state.tools) {
      const row = document.createElement('div');
      row.className = 'sc-tool-row';
      row.setAttribute('role', 'listitem');

      const top = document.createElement('div');
      top.className = 'sc-tool-top';

      const left = document.createElement('div');
      left.className = 'sc-row-title-line';
      const label = document.createElement('span');
      label.className = 'sc-row-name';
      label.textContent = tool.label;
      left.appendChild(label);

      const relBadge = document.createElement('span');
      relBadge.className = 'cfg-badge ' +
        (tool.relation === 'same' ? 'is-ok' : 'is-warn');
      relBadge.textContent = RELATION_TEXT[tool.relation] || tool.relation;
      left.appendChild(relBadge);

      const evBadge = document.createElement('span');
      evBadge.className = 'cfg-badge';
      evBadge.textContent = EVIDENCE_TEXT[tool.evidence] || tool.evidence;
      left.appendChild(evBadge);

      top.appendChild(left);

      const launchBtn = document.createElement('button');
      launchBtn.type = 'button';
      launchBtn.className = 'sc-btn-sm';
      launchBtn.textContent = '启动';
      launchBtn.disabled = isLocked();
      launchBtn.addEventListener('click', () => {
        if (tool.warn) {
          state.confirmToolToken = (state.confirmToolToken === tool.token) ? '' : tool.token;
          renderTools();
        } else {
          post('maintenance.launch', { tool: tool.token, confirm: '1' }, 'tool_launch');
        }
      });
      top.appendChild(launchBtn);
      row.appendChild(top);

      const paths = document.createElement('div');
      paths.className = 'sc-tool-paths sc-mono';
      const exeLine = document.createElement('div');
      exeLine.textContent = '程序：' + tool.exe;
      paths.appendChild(exeLine);
      const targetLine = document.createElement('div');
      targetLine.textContent = '目标目录：' + (tool.target || '未知（工具未声明公开的目录配置）');
      paths.appendChild(targetLine);
      row.appendChild(paths);

      if (tool.warn && state.confirmToolToken === tool.token) {
        const warnBox = document.createElement('div');
        warnBox.className = 'sc-warn-box';
        const p = document.createElement('p');
        p.className = 'sc-warn-text';
        p.textContent = tool.relation === 'different'
          ? '该外部工具的目标目录与紫毫当前用户目录不同，在该工具中的改动不会自动作用于紫毫。确认继续启动？'
          : '无法确认该外部工具操作的用户目录是否与紫毫一致。确认继续启动？';
        warnBox.appendChild(p);

        const acts = document.createElement('div');
        acts.className = 'sc-row-actions sc-mt-8';
        const okBtn = document.createElement('button');
        okBtn.type = 'button';
        okBtn.className = 'sc-btn-sm';
        okBtn.textContent = '已知晓差异，继续启动';
        okBtn.disabled = isLocked();
        okBtn.addEventListener('click', () => {
          state.confirmToolToken = '';
          post('maintenance.launch', { tool: tool.token, confirm: '1' }, 'tool_launch');
          renderTools();
        });
        const cancelBtn = document.createElement('button');
        cancelBtn.type = 'button';
        cancelBtn.className = 'sc-btn-sm';
        cancelBtn.textContent = '取消';
        cancelBtn.addEventListener('click', () => {
          state.confirmToolToken = '';
          renderTools();
        });
        acts.appendChild(okBtn);
        acts.appendChild(cancelBtn);
        warnBox.appendChild(acts);
        row.appendChild(warnBox);
      }

      list.appendChild(row);
    }
  }

  function showHkError(msg) {
    const node = el('sc-hk-error');
    if (!node) return;
    if (msg) {
      node.textContent = msg;
      node.hidden = false;
    } else {
      node.textContent = '';
      node.hidden = true;
    }
  }

  function toggleSchema(schemaId, enabled) {
    showHkError('');
    ensureDraft((draft) => {
      post('schemas.toggle', {
        draft: draft,
        item: schemaId,
        enabled: enabled ? '1' : '0'
      }, 'toggle');
    });
  }

  function moveSchema(schemaId, pos) {
    ensureDraft((draft) => {
      post('schemas.move', {
        draft: draft,
        item: schemaId,
        position: String(pos)
      }, 'move');
    });
  }

  function commitHotkeys(nextList) {
    showHkError('');
    if (nextList.length === 0) {
      showHkError('至少需要保留一个全局切换快捷键。');
      return;
    }
    if (nextList.length > 8) {
      showHkError('最多支持配置 8 个切换快捷键。');
      return;
    }
    ensureDraft((draft) => {
      const fields = { draft: draft, hotkeyCount: String(nextList.length) };
      nextList.forEach((hk, i) => { fields['hotkey' + i] = hk; });
      post('schemas.options', fields, 'options');
    });
  }

  function commitSyncPageSizeSchemas(nextList) {
    ensureDraft((draft) => {
      post('schemas.options', {
        draft: draft,
        syncPageSizeSchemas: nextList.join('|')
      }, 'options');
    });
  }

  function commitPageSize(val) {
    const n = parseInt(String(val), 10);
    if (!Number.isFinite(n) || n < 1 || n > 10) {
      setStatus('error', '候选数量必须在 1 到 10 之间。');
      el('sc-page-size').value = String(state.pageSize);
      return;
    }
    const nextSync = new Set(state.syncPageSizeSchemas);
    for (const ov of state.schemaPageOverrides) {
      if (!ov.directCustomPatch && !ov.sourceDefined) continue;
      if (state.userTouchedSyncSchemas.has(ov.schemaId)) continue;
      if (n !== state.savedPageSize && ov.effectivePageSize === state.savedPageSize) {
        nextSync.add(ov.schemaId);
      } else {
        nextSync.delete(ov.schemaId);
      }
    }
    ensureDraft((draft) => {
      post('schemas.options', {
        draft: draft,
        pageSize: String(n),
        syncPageSizeSchemas: Array.from(nextSync).join('|')
      }, 'options');
    });
  }

  function keyEventToRimeHotkey(e) {
    const mods = [];
    if (e.ctrlKey) mods.push('Control');
    if (e.altKey) mods.push('Alt');
    if (e.shiftKey) mods.push('Shift');

    const code = e.code || '';
    const key = e.key || '';
    if (key === 'Control' || key === 'Shift' || key === 'Alt' || key === 'Meta') {
      return null;
    }

    let name = '';
    if (code === 'Backquote') name = 'grave';
    else if (code === 'Space') name = 'space';
    else if (code === 'Tab') name = 'Tab';
    else if (code === 'Escape') name = 'Escape';
    else if (code === 'Enter') name = 'Return';
    else if (code === 'Backspace') name = 'BackSpace';
    else if (code === 'Minus') name = 'minus';
    else if (code === 'Equal') name = 'equal';
    else if (code === 'BracketLeft') name = 'bracketleft';
    else if (code === 'BracketRight') name = 'bracketright';
    else if (code === 'Backslash') name = 'backslash';
    else if (code === 'Semicolon') name = 'semicolon';
    else if (code === 'Quote') name = 'apostrophe';
    else if (code === 'Comma') name = 'comma';
    else if (code === 'Period') name = 'period';
    else if (code === 'Slash') name = 'slash';
    else if (/^F([1-9]|1[0-2])$/.test(key)) name = key;
    else if (/^Key([A-Z])$/.test(code)) name = code.slice(3).toLowerCase();
    else if (/^Digit([0-9])$/.test(code)) name = code.slice(5);
    else return null;

    if (mods.length === 0 && !/^F([1-9]|1[0-2])$/.test(name)) {
      return null;
    }
    return mods.length ? mods.join('+') + '+' + name : name;
  }

  function loadCatalog(forceRefresh, page, opts) {
    state.loading = true;
    updateFooterButtons();
    setStatus('', '正在读取方案与配置…');
    const fields = {
      page: String(page || state.availPage || 1),
      query: state.searchQuery,
      refresh: forceRefresh ? '1' : '0'
    };
    if (opts && opts.reconcile) fields.reconcile = '1';
    post('schemas.list', fields, 'list');
  }

  function loadTools() {
    post('maintenance.tools', { page: '1' }, 'tools');
  }

  function hasAnyUnsavedDraft() {
    if (state.dirty) return true;
    if (!window.HareShell) return false;
    for (const key of ['skin', 'appearance', 'plugins', 'symbols', 'schemas', 'general']) {
      if (window.HareShell.hasDirtyDraft(key)) return true;
    }
    return false;
  }

  function triggerApply() {
    if (!state.draftToken || !state.revision) return;
    hideAlert();
    el('sc-redeploy-guard').hidden = true;
    state.busy = true;
    updateFooterButtons();
    setStatus('', '正在校验并部署 default.custom.yaml…');
    post('schemas.apply', {
      draft: state.draftToken,
      revision: state.revision,
      confirm: '1'
    }, 'apply');
  }

  function triggerRedeployOnly() {
    hideAlert();
    el('sc-redeploy-guard').hidden = true;
    state.busy = true;
    updateFooterButtons();
    setStatus('', '正在执行工作区重新部署（不修改源文件）…');
    post('schemas.deploy', {
      revision: state.revision || '',
      confirm: '1'
    }, 'deploy');
  }

  // Wire static UI controls
  if (el('sc-search')) {
    el('sc-search').addEventListener('input', (e) => {
      state.searchQuery = e.target.value.trim();
      state.availPage = 1;
      clearTimeout(state.searchTimer);
      state.searchTimer = setTimeout(() => {
        post('schemas.list', { page: '1', query: state.searchQuery, refresh: '0' }, 'list');
      }, 150);
    });
  }

  if (el('sc-prev-page')) {
    el('sc-prev-page').addEventListener('click', () => {
      if (state.availPage > 1) {
        post('schemas.list', { page: String(state.availPage - 1), query: state.searchQuery, refresh: '0' }, 'list');
      }
    });
  }
  if (el('sc-next-page')) {
    el('sc-next-page').addEventListener('click', () => {
      if (state.availPage < state.availTotalPages) {
        post('schemas.list', { page: String(state.availPage + 1), query: state.searchQuery, refresh: '0' }, 'list');
      }
    });
  }
  if (el('sc-detail-close')) {
    el('sc-detail-close').addEventListener('click', () => {
      el('sc-detail-box').hidden = true;
    });
  }

  if (el('sc-hk-input')) {
    el('sc-hk-input').addEventListener('keydown', (e) => {
      if (e.key === 'Enter') {
        e.preventDefault();
        el('sc-hk-add-btn').click();
        return;
      }
      const captured = keyEventToRimeHotkey(e);
      if (captured) {
        e.preventDefault();
        el('sc-hk-input').value = captured;
        showHkError('');
      }
    });
  }
  if (el('sc-hk-add-btn')) {
    el('sc-hk-add-btn').addEventListener('click', () => {
      const val = el('sc-hk-input').value.trim();
      if (!val) return;
      if (state.hotkeys.includes(val)) {
        showHkError('该快捷键已在列表中。');
        return;
      }
      el('sc-hk-input').value = '';
      commitHotkeys(state.hotkeys.concat([val]));
    });
  }
  if (el('sc-hk-reset-btn')) {
    el('sc-hk-reset-btn').addEventListener('click', () => {
      commitHotkeys(state.defaultHotkeys.slice());
    });
  }
  document.querySelectorAll('#schemas-root .sc-preset-btn').forEach((btn) => {
    btn.addEventListener('click', () => {
      const hk = btn.dataset.hk || '';
      if (!hk) return;
      if (state.hotkeys.includes(hk)) {
        showHkError('该快捷键已在列表中。');
        return;
      }
      commitHotkeys(state.hotkeys.concat([hk]));
    });
  });

  if (el('sc-page-size')) {
    el('sc-page-size').addEventListener('change', (e) => commitPageSize(e.target.value));
  }
  if (el('sc-ps-dec')) {
    el('sc-ps-dec').addEventListener('click', () => {
      if (state.pageSize > 1) commitPageSize(state.pageSize - 1);
    });
  }
  if (el('sc-ps-inc')) {
    el('sc-ps-inc').addEventListener('click', () => {
      if (state.pageSize < 10) commitPageSize(state.pageSize + 1);
    });
  }

  if (el('sc-redeploy-btn')) {
    el('sc-redeploy-btn').addEventListener('click', () => {
      if (hasAnyUnsavedDraft()) {
        const saveBtn = el('sc-redeploy-save-btn');
        if (saveBtn) saveBtn.hidden = !state.dirty;
        el('sc-redeploy-guard').hidden = false;
      } else {
        triggerRedeployOnly();
      }
    });
  }
  if (el('sc-redeploy-save-btn')) {
    el('sc-redeploy-save-btn').addEventListener('click', triggerApply);
  }
  if (el('sc-redeploy-only-btn')) {
    el('sc-redeploy-only-btn').addEventListener('click', triggerRedeployOnly);
  }
  if (el('sc-redeploy-cancel-btn')) {
    el('sc-redeploy-cancel-btn').addEventListener('click', () => {
      el('sc-redeploy-guard').hidden = true;
    });
  }

  if (el('sc-dict-btn')) {
    el('sc-dict-btn').addEventListener('click', () => {
      if (hasAnyUnsavedDraft()) {
        el('sc-dict-guard').hidden = false;
      } else {
        post('maintenance.dict', { confirm: '1' }, 'dict');
      }
    });
  }
  if (el('sc-dict-confirm-btn')) {
    el('sc-dict-confirm-btn').addEventListener('click', () => {
      el('sc-dict-guard').hidden = true;
      post('maintenance.dict', { confirm: '1' }, 'dict');
    });
  }
  if (el('sc-dict-cancel-btn')) {
    el('sc-dict-cancel-btn').addEventListener('click', () => {
      el('sc-dict-guard').hidden = true;
    });
  }

  document.querySelectorAll('#schemas-root .sc-open-dir-btn').forEach((btn) => {
    btn.addEventListener('click', () => {
      const dir = btn.dataset.dir || '';
      if (dir !== 'user' && dir !== 'install' && dir !== 'log') return;
      post('maintenance.open_dir', { dir: dir }, 'open_dir');
    });
  });

  if (el('sc-tools-refresh-btn')) {
    el('sc-tools-refresh-btn').addEventListener('click', () => {
      state.confirmToolToken = '';
      loadTools();
    });
  }
  if (el('sc-refresh-btn')) {
    el('sc-refresh-btn').addEventListener('click', () => {
      hideAlert();
      el('sc-redeploy-guard').hidden = true;
      state.draftToken = '';
      state.syncPageSizeSchemas = [];
      state.userTouchedSyncSchemas.clear();
      setDirty(false);
      loadCatalog(true, 1, { reconcile: true });
      loadTools();
    });
  }
  if (el('sc-discard-btn')) {
    el('sc-discard-btn').addEventListener('click', () => {
      if (!state.draftToken) return;
      el('sc-redeploy-guard').hidden = true;
      state.userTouchedSyncSchemas.clear();
      post('config.discard', { draft: state.draftToken }, 'discard');
    });
  }
  if (el('sc-apply-btn')) {
    el('sc-apply-btn').addEventListener('click', triggerApply);
  }
  if (el('sc-alert-reload-btn')) {
    el('sc-alert-reload-btn').addEventListener('click', () => {
      hideAlert();
      state.draftToken = '';
      state.syncPageSizeSchemas = [];
      state.userTouchedSyncSchemas.clear();
      setDirty(false);
      loadCatalog(true, 1, { reconcile: true });
    });
  }
  if (el('sc-alert-dismiss-btn')) {
    el('sc-alert-dismiss-btn').addEventListener('click', hideAlert);
  }

  // Host message dispatcher
  window.chrome.webview.addEventListener('message', (event) => {
    const parts = String(event.data).split(US);
    const verb = parts.shift();
    const values = {};
    for (const part of parts) {
      const idx = part.indexOf('=');
      if (idx > 0) values[part.slice(0, idx)] = decodeURIComponent(part.slice(idx + 1));
    }

    const reqId = values.request || '';
    const isOurs = reqId && state.pendingReqs.has(reqId);

    if (verb === 'schemas.state') {
      state.recoveryRequired = false;
      state.revision = values.revision || state.revision;
      state.userDir = values.userDir || state.userDir;
      state.enabledIds = splitPipe(values.enabledIds);
      state.enabledNames = splitPipe(values.enabledNames);
      state.enabledAvail = splitPipe(values.enabledAvail);
      state.hotkeys = splitPipe(values.hotkeys);
      const defs = splitPipe(values.defaultHotkeys);
      if (defs.length > 0) state.defaultHotkeys = defs;
      const ps = parseInt(values.pageSize || '5', 10);
      if (Number.isFinite(ps) && ps >= 1 && ps <= 10) state.pageSize = ps;
      const savedPs = parseInt(values.savedPageSize || values.pageSize || '5', 10);
      if (Number.isFinite(savedPs) && savedPs >= 1 && savedPs <= 10) state.savedPageSize = savedPs;
      state.syncPageSizeSchemas = splitPipe(values.syncPageSizeSchemas);
      state.fixOrder = values.fixOrder === '1';
      state.unsupportedYaml = values.unsupportedYaml === '1';
      state.schemaPageOverrides = parsePageSizeOverrides(values.schemaPageOverrides);
      state.stage8Keys = splitPipe(values.stage8Keys);
      setDirty(values.dirty === '1');

      if (state.unsupportedYaml) {
        showAlert('warn', 'default.custom.yaml 为只读状态', STATUS_TEXT.unsupported_yaml, '', false);
      }
      renderEnabledList();
      renderAvailList();
      renderHotkeysAndPageSize();
      if (el('sc-hare-dir') && state.userDir) {
        el('sc-hare-dir').textContent = state.userDir;
      }
      return;
    }

    if (verb === 'schemas.list') {
      if (isOurs) state.pendingReqs.delete(reqId);
      state.loading = false;
      if (values.ok !== '1') {
        const msg = STATUS_TEXT[values.code] || STATUS_TEXT.schema_list_failed;
        setStatus('error', msg);
        showAlert('error', '无法加载输入方案', msg, '', true);
        updateFooterButtons();
        return;
      }
      state.revision = values.revision || state.revision;
      state.availPage = parseInt(values.page || '1', 10) || 1;
      state.availTotalPages = parseInt(values.totalPages || '1', 10) || 1;
      state.availTotalItems = parseInt(values.totalItems || '0', 10) || 0;
      const count = parseInt(values.count || '0', 10) || 0;
      const items = [];
      for (let i = 0; i < count; i++) {
        const p = 'item' + i + '_';
        items.push({
          id: values[p + 'id'] || '',
          name: values[p + 'name'] || '',
          ver: values[p + 'ver'] || '',
          desc: values[p + 'desc'] || '',
          enabled: values[p + 'enabled'] === '1'
        });
      }
      state.availItems = items;
      renderEnabledList();
      renderAvailList();
      renderHotkeysAndPageSize();
      setStatus('', '');
      updateFooterButtons();
      return;
    }

    if (verb === 'schemas.detail') {
      if (isOurs) state.pendingReqs.delete(reqId);
      if (values.ok === '1') {
        el('sc-detail-name').textContent = (values.name || values.item) + ' (' + values.item + ')';
        const metaParts = [];
        if (values.version) metaParts.push('版本 ' + values.version);
        if (values.author) metaParts.push('作者 ' + values.author);
        if (values.effectivePageSize) metaParts.push('方案覆盖候选数：' + values.effectivePageSize);
        el('sc-detail-meta').textContent = metaParts.join(' · ') || '无附加元数据';
        el('sc-detail-desc').textContent = values.description || '该方案未提供说明文字。';
        el('sc-detail-box').hidden = false;
      }
      return;
    }

    if (verb === 'maintenance.tools') {
      if (isOurs) state.pendingReqs.delete(reqId);
      state.toolsLoaded = true;
      if (values.hareDir) state.userDir = values.hareDir;
      const count = parseInt(values.count || '0', 10) || 0;
      const items = [];
      for (let i = 0; i < count; i++) {
        const p = 'item' + i + '_';
        items.push({
          token: values[p + 'token'] || '',
          label: values[p + 'label'] || '',
          exe: values[p + 'exe'] || '',
          target: values[p + 'target'] || '',
          evidence: values[p + 'evidence'] || 'unknown',
          relation: values[p + 'relation'] || 'unknown',
          warn: values[p + 'warn'] === '1'
        });
      }
      state.tools = items;
      renderTools();
      return;
    }

    if (verb === 'config.draft' && isOurs) {
      if (values.workspace && values.workspace !== 'schemas') return;
      const kind = state.pendingReqs.get(reqId);
      state.pendingReqs.delete(reqId);
      if (kind === 'discard') {
        state.draftToken = '';
        state.syncPageSizeSchemas = [];
        state.userTouchedSyncSchemas.clear();
        setDirty(false);
        showHkError('');
        setStatus('', '已放弃未保存修改。');
        return;
      }
      if (values.ok === '1') {
        state.draftToken = values.draft || '';
        setDirty(values.dirty === '1');
        const cb = state.pendingAction;
        state.pendingAction = null;
        if (typeof cb === 'function') cb(state.draftToken);
      } else {
        state.pendingAction = null;
        if (values.code === 'recovery_required' || values.recoveryRequired === '1') {
          state.recoveryRequired = true;
          updateFooterButtons();
          showAlert('recovery', '需要手动核对并恢复', STATUS_TEXT.recovery_required, values.backupDisplay || '', true);
        } else {
          const msg = STATUS_TEXT[values.code] || STATUS_TEXT.conflict;
          setStatus('error', msg);
          showAlert('warn', '无法开始编辑', msg, '', true);
        }
      }
      return;
    }

    if (verb === 'config.updated' && isOurs) {
      if (values.workspace && values.workspace !== 'schemas') return;
      const kind = state.pendingReqs.get(reqId);
      state.pendingReqs.delete(reqId);
      if (values.ok === '1') {
        setDirty(values.dirty === '1');
        showHkError('');
        setStatus('', state.dirty ? '草稿已更新，点击“保存并部署”后生效。' : '');
      } else {
        const msg = STATUS_TEXT[values.code] || values.diagnostic || STATUS_TEXT.validation_failed;
        if (kind === 'options') {
          showHkError(msg);
        }
        setStatus('error', msg);
      }
      return;
    }

    if (verb === 'config.result') {
      const op = values.operation || '';
      if (!isOurs && op !== 'schemas.apply' && op !== 'schemas.deploy' &&
          op !== 'maintenance.launch' && op !== 'maintenance.dict' &&
          op !== 'maintenance.open_dir') {
        return;
      }
      if (isOurs) state.pendingReqs.delete(reqId);
      state.busy = false;
      updateFooterButtons();

      const ok = values.ok === '1';
      const code = values.code || '';
      const msg = STATUS_TEXT[code] || values.diagnostic || (ok ? STATUS_TEXT.ok : STATUS_TEXT.deploy_failed);

      if (op === 'schemas.apply') {
        const isRecovery = values.recoveryRequired === '1' || code === 'recovery_required';
        const isPostPublishConflict = values.postPublishConflict === '1';
        if (ok && !isPostPublishConflict && values.revision) state.revision = values.revision;
        if (isRecovery) {
          state.recoveryRequired = true;
          state.draftToken = '';
          state.revision = '';
          setDirty(false);
          renderEnabledList();
          renderAvailList();
          updateFooterButtons();
          setStatus('error', STATUS_TEXT.recovery_required);
          showAlert('recovery', '需要手动核对并恢复', STATUS_TEXT.recovery_required, values.backupDisplay || values.backup || '', true);
        } else if (ok && isPostPublishConflict) {
          state.recoveryRequired = false;
          state.draftToken = '';
          state.revision = '';
          setDirty(false);
          const warnMsg = '部署已完成，但 default.custom.yaml 随后被外部修改，请先重新载入磁盘状态后再继续编辑。';
          setStatus('warn', warnMsg);
          showAlert('warn', '部署后检测到外部修改', warnMsg, '', true);
        } else if (ok) {
          state.recoveryRequired = false;
          if (code !== 'unchanged') {
            state.draftToken = '';
            state.syncPageSizeSchemas = [];
            state.userTouchedSyncSchemas.clear();
            setDirty(false);
          }
          if (values.reloadFailed === '1') {
            setStatus('warn', STATUS_TEXT.reload_failed);
            showAlert('warn', '部署完成，服务恢复失败', STATUS_TEXT.reload_failed, '', false);
          } else {
            const remainingDiff = state.schemaPageOverrides.filter(
              (ov) => ov.effectivePageSize !== state.savedPageSize);
            if (code !== 'unchanged' && remainingDiff.length > 0) {
              const desc = remainingDiff
                .map((ov) => '「' + ov.schemaName + '」仍单独设为 ' + ov.effectivePageSize)
                .join('、');
              setStatus('warn', '全局默认候选数已设为 ' + state.savedPageSize + '，但' + desc + '；如需生效请勾选清除方案覆盖后保存。');
            } else {
              setStatus('ok', msg);
            }
          }
        } else {
          setStatus('error', msg);
          showAlert(code === 'conflict' ? 'warn' : 'error',
            code === 'conflict' ? '检测到外部变更' : '保存与部署未完成',
            msg, values.backupDisplay || values.backup || '', code === 'conflict');
        }
      } else if (op === 'schemas.deploy') {
        if (ok) {
          if (values.reloadFailed === '1') {
            setStatus('warn', STATUS_TEXT.reload_failed);
            showAlert('warn', '工作区已重新部署，服务恢复失败', STATUS_TEXT.reload_failed, '', false);
          } else {
            setStatus('ok', code === 'saved_pending_reload' ? STATUS_TEXT.saved_pending_reload : '工作区重新部署完成。');
          }
        } else {
          setStatus('error', msg);
          showAlert('error', '重新部署失败', msg, '', false);
        }
      } else if (op === 'maintenance.launch') {
        if (ok) {
          setStatus('ok', '已启动外部工具。');
        } else {
          setStatus('error', code === 'conflict'
            ? STATUS_TEXT.tool_changed
            : (code === 'validation_failed' ? STATUS_TEXT.tool_confirm_required : msg));
          if (code === 'conflict' || code === 'tool_changed' || code === 'tool_stale_token') {
            loadTools();
          }
        }
      } else if (op === 'maintenance.dict') {
        if (!ok) {
          setStatus('error', msg);
        } else {
          setStatus('', '正在关闭设置窗口并启动用户词典管理…');
        }
      } else if (op === 'maintenance.open_dir') {
        if (ok) {
          setStatus('ok', '已打开目标文件夹。');
        } else {
          setStatus('error', STATUS_TEXT[code] || values.diagnostic || STATUS_TEXT.open_dir_failed);
        }
      }
      return;
    }

    if (verb === 'config.invalidated') {
      const targets = values.targets || '';
      if (!state.initialized) return;
      if (targets === '*' || targets.includes('default.custom.yaml')) {
        if (state.dirty) {
          showAlert('warn', '检测到配置在其他标签页中发生变更',
            '当前存在未保存修改。请先核对并重新载入方案与部署状态。', '', true);
        } else {
          loadCatalog(true, state.availPage);
        }
      }
    }
  });

  if (window.HareShell) {
    window.HareShell.registerDirtyGuard('schemas', () => state.dirty);
    window.HareShell.onGlobalBusy((on) => {
      state.globalBusy = Boolean(on);
      renderEnabledList();
      renderAvailList();
      renderHotkeysAndPageSize();
      renderTools();
      updateFooterButtons();
    });
    window.HareShell.onTabActivate('schemas', () => {
      if (!state.initialized) {
        state.initialized = true;
        loadCatalog(true, 1);
        loadTools();
      }
    });
  }
})();
