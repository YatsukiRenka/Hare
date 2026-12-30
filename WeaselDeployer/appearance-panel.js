// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka
(function () {
  'use strict';

  const US = '\u001f';
  const el = (id) => document.getElementById(id);

  const CODE_TEXT = {
    ok: '外观设置已保存并完成部署，新样式已生效。',
    unchanged: '当前配置与已生效内容一致，无需写入或部署。',
    saved_pending_reload: '配置已保存并部署，但未检测到正在运行的紫毫输入法服务；待服务启动后生效。',
    busy: '另一项部署、保存、导入或云同步任务正在运行，请等待完成后重试。',
    conflict: 'weasel.custom.yaml 已被外部修改或被其他标签页占用。当前草稿已保留，请核对或重新载入。',
    base_file_conflict: '检测到用户目录存在旧版基础配置（default.yaml 或 weasel.yaml 的 config_version 低于共享目录），继续部署会被 Rime 移入 trash；请移除旧副本改用 *.custom.yaml 或提高其 config_version 后重试。',
    unsupported_yaml: '现有 weasel.custom.yaml 包含暂不支持自动改写的结构，原文件未改动。',
    validation_failed: '样式参数未通过校验，请修正标红项后重试。',
    backup_failed: '写入前创建备份失败，已中止操作，原配置文件未被改动。',
    maintenance_failed: '无法安全通知紫毫输入法进入维护模式（服务无响应），请重启输入法服务后重试。',
    deploy_failed_rolled_back: '部署校验失败，已自动回滚并恢复原有配置；当前编辑草稿已保留供修正。',
    deploy_failed: '部署失败，未改动任何自定义配置文件。',
    reload_failed: '新配置已部署生效，但通知输入法服务恢复失败；请手动重启紫毫输入法。',
    recovery_required: '部署或自动回滚未能完整收尾，已停止自动写入。请保留并核对下方备份目录后手动恢复。',
    preview_failed: '原生 Direct2D 预览渲染失败，请检查样式参数后重试。'
  };

  const state = {
    activeTopTab: 'cloud',
    subtab: 'style',
    loaded: false,
    busy: false,
    dirty: false,
    recoveryRequired: false,
    lockedBy: '',
    revision: '',
    draftToken: '',
    nextReqId: 1,
    pendingReqs: new Map(),
    pendingAction: null,

    // Scheme catalog (accumulated across paginated responses)
    schemes: [],
    schemesMap: new Map(),
    schemeFilter: '',

    // Current values
    values: {},
    activeSkinId: '',
    hasActiveSkin: false,
    hasSchemaOverride: false,
    schemaId: '',
    schemaName: '',
    schemaOverrideKeys: [],
    spacingAdjusted: false,
    resolvedMetrics: {},
    lightSchemeMissing: false,
    darkSchemeMissing: false,

    // Font picker
    pickerOpen: false,
    pickerTarget: 'font_face_primary',
    fontQuery: '',
    fontPage: 1,
    fontTotalPages: 1,
    fontTotalItems: 0,
    fontItems: [],
    fontDebounce: null,

    // Live Direct2D preview
    previewTheme: 'light',
    previewMode: 'plain',
    previewScope: 'base',
    previewSeq: 0,
    lastRenderedSeq: 0,
    previewTimer: null,
    previewUrl: '',
    chunkBuffers: new Map()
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

  function base64UrlToBytes(b64u) {
    if (!b64u) return new Uint8Array(0);
    let b64 = b64u.replace(/-/g, '+').replace(/_/g, '/');
    while (b64.length % 4) b64 += '=';
    const bin = atob(b64);
    const bytes = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
    return bytes;
  }

  function extractPrimaryFamily(expr) {
    if (!expr) return '';
    const first = expr.split(',')[0] || '';
    return (first.split(':')[0] || '').trim();
  }

  function setStatus(level, text) {
    const node = el('ap-status');
    if (!node) return;
    node.className = 'ap-status' + (level ? (' ' + level) : '');
    node.textContent = text || '';
  }

  function showAlert(kind, title, desc, pathText, allowReload) {
    const box = el('ap-alert');
    if (!box) return;
    box.className = 'cfg-banner' + (kind ? (' ' + kind) : '');
    el('ap-alert-title').textContent = title || '';
    el('ap-alert-desc').textContent = desc || '';
    const pbox = el('ap-alert-path');
    if (pathText) {
      pbox.textContent = pathText;
      pbox.hidden = false;
    } else {
      pbox.textContent = '';
      pbox.hidden = true;
    }
    el('ap-alert-reload').hidden = !allowReload;
    box.hidden = false;
  }

  function hideAlert() {
    const box = el('ap-alert');
    if (box) box.hidden = true;
  }

  function setFieldError(msg) {
    const node = el('ap-layout-error');
    if (!node) return;
    node.textContent = msg || '';
    node.hidden = !msg;
  }

  function syncFooterVisibility() {
    const footer = el('appearance-footer');
    if (!footer) return;
    footer.hidden = !(state.activeTopTab === 'appearance' && state.subtab === 'style');
  }

  function updateInteractivity() {
    const locked = Boolean(state.lockedBy) || state.busy || state.recoveryRequired;
    const conflictBanner = el('ap-conflict-banner');
    if (conflictBanner) conflictBanner.hidden = !state.lockedBy;

    const panel = el('appearance-subpanel-style');
    if (panel) {
      panel.querySelectorAll('input, select, button').forEach((ctrl) => {
        if (ctrl.closest('#ap-conflict-banner') || ctrl.closest('#ap-alert') ||
            ctrl.closest('.ap-preview-col')) {
          return;
        }
        ctrl.disabled = locked;
      });
    }
    const applyBtn = el('ap-apply-btn');
    const discardBtn = el('ap-discard-btn');
    if (applyBtn) applyBtn.disabled = locked || !state.dirty || !state.draftToken;
    if (discardBtn) discardBtn.disabled = locked || !state.dirty || !state.draftToken;
  }

  function notifyDirty() {
    if (window.HareShell) {
      window.HareShell.notifyDirtyChange('appearance', state.dirty);
    }
  }

  function isSkinWorkspaceDirty() {
    return Boolean(window.HareShell && window.HareShell.hasDirtyDraft('skin'));
  }

  function switchSubtab(target, opts) {
    const next = (target === 'skin') ? 'skin' : 'style';
    state.subtab = next;

    const btnStyle = el('ap-subtab-style');
    const btnSkin = el('ap-subtab-skin');
    const paneStyle = el('appearance-subpanel-style');
    const paneSkin = el('appearance-subpanel-skin');
    const root = el('appearance-root');
    if (root) root.classList.toggle('is-skin-subtab', next === 'skin');

    if (btnStyle) {
      btnStyle.setAttribute('aria-selected', next === 'style' ? 'true' : 'false');
      btnStyle.tabIndex = next === 'style' ? 0 : -1;
    }
    if (btnSkin) {
      btnSkin.setAttribute('aria-selected', next === 'skin' ? 'true' : 'false');
      btnSkin.tabIndex = next === 'skin' ? 0 : -1;
    }
    if (paneStyle) paneStyle.hidden = (next !== 'style');
    if (paneSkin) paneSkin.hidden = (next !== 'skin');

    if (opts && opts.focus) {
      const targetBtn = (next === 'skin') ? btnSkin : btnStyle;
      if (targetBtn) targetBtn.focus();
    }

    syncFooterVisibility();

    if (state.activeTopTab === 'appearance') {
      if (next === 'skin') {
        if (window.HareSkinWorkspace && typeof window.HareSkinWorkspace.activate === 'function') {
          window.HareSkinWorkspace.activate();
        }
      } else {
        if (window.HareSkinWorkspace && typeof window.HareSkinWorkspace.deactivate === 'function') {
          window.HareSkinWorkspace.deactivate();
        }
        state.lockedBy = isSkinWorkspaceDirty() ? 'skin' : '';
        updateInteractivity();
        if (!state.loaded) {
          requestRead(false);
        } else {
          schedulePreview(true);
        }
      }
    }
  }

  function requestRead(forceRefresh, opts) {
    setStatus('', '正在读取外观配置…');
    const fields = { refresh: forceRefresh ? '1' : '0' };
    if (opts && opts.reconcile) fields.reconcile = '1';
    post('appearance.read', fields, 'read');
  }

  function requestPreviewNow() {
    if (state.activeTopTab !== 'appearance' || state.subtab !== 'style' || !state.loaded) {
      return;
    }
    state.previewSeq += 1;
    const fields = {
      sequence: String(state.previewSeq),
      theme: state.previewTheme,
      mode: state.previewMode,
      scope: state.previewScope
    };
    if (state.draftToken) fields.draft = state.draftToken;
    post('appearance.preview', fields, 'preview');
  }

  function schedulePreview(immediate) {
    if (state.previewTimer) {
      clearTimeout(state.previewTimer);
      state.previewTimer = null;
    }
    if (immediate) {
      requestPreviewNow();
    } else {
      state.previewTimer = setTimeout(() => {
        state.previewTimer = null;
        requestPreviewNow();
      }, 80);
    }
  }

  function ensureDraftAndSendSet(item, value, immediatePreview) {
    if (state.lockedBy || state.busy || state.recoveryRequired) return;
    if (!state.draftToken) {
      state.pendingAction = { item, value, immediatePreview };
      post('appearance.begin', { revision: state.revision }, 'begin');
      return;
    }
    post('appearance.set', {
      draft: state.draftToken,
      item: item,
      value: String(value)
    }, immediatePreview ? 'set_immediate' : 'set_debounced');
  }

  function renderSchemeSelects() {
    const filter = state.schemeFilter.trim().toLowerCase();
    const lightSel = el('ap-color-scheme');
    const darkSel = el('ap-color-scheme-dark');
    if (!lightSel || !darkSel) return;

    const curLight = state.values.color_scheme || '';
    const curDark = state.values.color_scheme_dark || '';

    const filtered = state.schemes.filter((s) => {
      if (!filter) return true;
      return (s.name + ' ' + s.id + ' ' + s.author).toLowerCase().includes(filter);
    });

    lightSel.textContent = '';
    let hasLight = false;
    for (const s of filtered) {
      const opt = document.createElement('option');
      opt.value = s.id;
      opt.textContent = s.name + ' (' + s.id + ')';
      if (s.id === curLight) hasLight = true;
      lightSel.appendChild(opt);
    }
    if (curLight && !hasLight) {
      const known = state.schemesMap.get(curLight);
      const opt = document.createElement('option');
      opt.value = curLight;
      opt.textContent = known ? (known.name + ' (' + known.id + ')') : (curLight + '（未在预设中找到）');
      lightSel.insertBefore(opt, lightSel.firstChild);
    }
    lightSel.value = curLight;

    darkSel.textContent = '';
    const inheritOpt = document.createElement('option');
    inheritOpt.value = '__inherit__';
    inheritOpt.textContent = '跟随亮色方案';
    darkSel.appendChild(inheritOpt);

    let hasDark = !curDark;
    for (const s of filtered) {
      const opt = document.createElement('option');
      opt.value = s.id;
      opt.textContent = s.name + ' (' + s.id + ')';
      if (s.id === curDark) hasDark = true;
      darkSel.appendChild(opt);
    }
    if (curDark && !hasDark) {
      const known = state.schemesMap.get(curDark);
      const opt = document.createElement('option');
      opt.value = curDark;
      opt.textContent = known ? (known.name + ' (' + known.id + ')') : (curDark + '（未在预设中找到）');
      darkSel.appendChild(opt);
    }
    darkSel.value = curDark || '__inherit__';

    const lInfo = state.schemesMap.get(curLight);
    el('ap-light-scheme-meta').textContent = lInfo && lInfo.author ? ('作者：' + lInfo.author) : '';
    const dInfo = curDark ? state.schemesMap.get(curDark) : null;
    el('ap-dark-scheme-meta').textContent = curDark
      ? (dInfo && dInfo.author ? ('作者：' + dInfo.author) : '')
      : '暗色模式下自动沿用亮色配色';

    const warn = el('ap-scheme-missing-warn');
    if (state.lightSchemeMissing || state.darkSchemeMissing) {
      const parts = [];
      if (state.lightSchemeMissing) parts.push('亮色方案「' + curLight + '」');
      if (state.darkSchemeMissing) parts.push('暗色方案「' + curDark + '」');
      warn.textContent = '当前配置的 ' + parts.join('、') + ' 未在预设配色中找到，已原样保留。';
      warn.hidden = false;
    } else {
      warn.hidden = true;
    }

    el('ap-scheme-count').textContent = state.schemes.length + ' 套';
  }

  function renderFormValues() {
    const v = state.values;
    renderSchemeSelects();

    el('ap-font-face-summary').textContent = extractPrimaryFamily(v.font_face) || v.font_face || 'Microsoft YaHei';
    el('ap-font-point').value = v.font_point || '14';
    el('ap-label-font-summary').textContent = v.label_font_face ? extractPrimaryFamily(v.label_font_face) : '继承候选字体';
    el('ap-label-font-point').value = v.label_font_point !== undefined ? v.label_font_point : '';
    el('ap-comment-font-summary').textContent = v.comment_font_face ? extractPrimaryFamily(v.comment_font_face) : '继承候选字体';
    el('ap-comment-font-point').value = v.comment_font_point !== undefined ? v.comment_font_point : '';

    el('ap-font-face-raw').value = v.font_face || '';
    el('ap-label-font-raw').value = v.label_font_face || '';
    el('ap-comment-font-raw').value = v.comment_font_face || '';

    el('ap-layout-type').value = v.layout_type || 'vertical';
    el('ap-align-type').value = v.align_type || 'center';
    el('ap-preedit-type').value = v.preedit_type || 'composition';
    el('ap-inline-preedit').checked = v.inline_preedit === '1' || v.inline_preedit === 'true';
    el('ap-vertical-auto-reverse').checked = v.vertical_auto_reverse === '1' || v.vertical_auto_reverse === 'true';

    const numMap = [
      ['ap-corner-radius', 'corner_radius'],
      ['ap-hilited-corner-radius', 'hilited_corner_radius'],
      ['ap-border', 'border'],
      ['ap-margin-x', 'margin_x'],
      ['ap-margin-y', 'margin_y'],
      ['ap-candidate-spacing', 'candidate_spacing'],
      ['ap-spacing', 'spacing'],
      ['ap-hilite-spacing', 'hilite_spacing'],
      ['ap-shadow-radius', 'shadow_radius'],
      ['ap-hilite-padding-x', 'hilite_padding_x'],
      ['ap-hilite-padding-y', 'hilite_padding_y'],
      ['ap-shadow-offset-x', 'shadow_offset_x'],
      ['ap-shadow-offset-y', 'shadow_offset_y'],
      ['ap-min-width', 'min_width'],
      ['ap-max-width', 'max_width'],
      ['ap-min-height', 'min_height'],
      ['ap-max-height', 'max_height']
    ];
    for (const [id, key] of numMap) {
      const inp = el(id);
      if (inp && v[key] !== undefined) inp.value = v[key];
    }
    el('ap-label-format').value = v.label_format !== undefined ? v.label_format : '%s.';
    el('ap-mark-text').value = v.mark_text || '';

    const rNote = el('ap-resolved-note');
    if (state.spacingAdjusted) {
      rNote.textContent = '原生渲染器已按高亮内边距自动放宽间距：编码间距 ' +
        state.resolvedMetrics.spacing + '，候选间距 ' + state.resolvedMetrics.candidate_spacing +
        '，边距 (' + state.resolvedMetrics.margin_x + ', ' + state.resolvedMetrics.margin_y + ')。';
      rNote.hidden = false;
    } else {
      rNote.hidden = true;
    }

    // Skin notice & preview mode button states
    const skinBtn = el('ap-prev-skin');
    const plainBtn = el('ap-prev-plain');
    const skinNotice = el('ap-skin-notice');
    if (state.hasActiveSkin) {
      skinBtn.disabled = false;
      skinNotice.hidden = false;
      el('ap-skin-notice-text').textContent =
        '当前启用图片皮肤「' + state.activeSkinId + '」；修改基础配色不会清除皮肤。上方“纯色对比”仅作临时预览，点击“使用纯色”才会清除已启用皮肤。';
    } else {
      skinBtn.disabled = true;
      state.previewMode = 'plain';
      skinNotice.hidden = true;
    }
    skinBtn.setAttribute('aria-pressed', state.previewMode === 'activeSkin' ? 'true' : 'false');
    plainBtn.setAttribute('aria-pressed', state.previewMode === 'plain' ? 'true' : 'false');

    // Schema override box
    const sBox = el('ap-schema-override-box');
    if (state.hasSchemaOverride) {
      sBox.hidden = false;
      el('ap-schema-override-text').textContent =
        '当前方案「' + (state.schemaName || state.schemaId) + '」单独覆盖了样式项（' +
        state.schemaOverrideKeys.slice(0, 4).join('、') + '）。';
    } else {
      sBox.hidden = true;
      state.previewScope = 'base';
    }
    el('ap-scope-base').setAttribute('aria-pressed', state.previewScope === 'base' ? 'true' : 'false');
    el('ap-scope-schema').setAttribute('aria-pressed', state.previewScope === 'schema' ? 'true' : 'false');

    updateInteractivity();
  }

  function renderFontPicker() {
    const box = el('ap-font-picker');
    if (!box) return;
    box.hidden = !state.pickerOpen;
    if (!state.pickerOpen) return;

    const targetLabel = state.pickerTarget === 'label_font_face_primary'
      ? '序号字体'
      : (state.pickerTarget === 'comment_font_face_primary' ? '注释字体' : '候选字体');
    el('ap-picker-title').textContent = '选择系统字体（' + targetLabel + '）';
    el('ap-font-inherit-face').hidden = (state.pickerTarget === 'font_face_primary');

    const curKey = state.pickerTarget === 'label_font_face_primary'
      ? 'label_font_face'
      : (state.pickerTarget === 'comment_font_face_primary' ? 'comment_font_face' : 'font_face');
    const curPrimary = extractPrimaryFamily(state.values[curKey] || '').toLowerCase();

    const list = el('ap-font-list');
    list.textContent = '';
    for (const item of state.fontItems) {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'ap-font-item';
      btn.setAttribute('role', 'option');
      const selected = curPrimary && item.name.toLowerCase() === curPrimary;
      btn.setAttribute('aria-selected', selected ? 'true' : 'false');
      const span = document.createElement('span');
      span.textContent = item.name;
      btn.appendChild(span);
      if (selected) {
        const tag = document.createElement('span');
        tag.className = 'cfg-badge';
        tag.textContent = '当前';
        btn.appendChild(tag);
      }
      btn.addEventListener('click', () => {
        ensureDraftAndSendSet(state.pickerTarget, item.name, true);
      });
      list.appendChild(btn);
    }

    el('ap-font-empty').hidden = state.fontItems.length > 0;
    const pager = el('ap-font-pager');
    pager.hidden = state.fontTotalPages <= 1;
    el('ap-font-pager-info').textContent =
      '共 ' + state.fontTotalItems + ' 种字体 · 第 ' + state.fontPage + ' / ' + state.fontTotalPages + ' 页';
    el('ap-font-prev').disabled = state.fontPage <= 1;
    el('ap-font-next').disabled = state.fontPage >= state.fontTotalPages;
  }

  function openFontPicker(target) {
    state.pickerTarget = target;
    state.pickerOpen = true;
    renderFontPicker();
    post('appearance.fonts', { page: String(state.fontPage), query: state.fontQuery }, 'fonts');
    const search = el('ap-font-search');
    if (search) search.focus();
  }

  function finishPreviewFrame(meta, pngBytes) {
    if (meta.sequence < state.lastRenderedSeq) return;
    state.lastRenderedSeq = meta.sequence;

    const img = el('ap-preview-img');
    const ph = el('ap-preview-placeholder');
    const dpiEl = el('ap-prev-dpi');
    const badge = el('ap-prev-scheme-badge');
    const fbBadge = el('ap-prev-fallback-badge');

    const pct = Math.round((meta.dpi / 96) * 100);
    if (dpiEl) dpiEl.textContent = meta.dpi + ' DPI (' + pct + '%)';

    const scopeText = meta.scope === 'schema' ? '方案生效' : '基础样式';
    const modeText = meta.mode === 'activeSkin' && meta.skinApplied ? ('皮肤：' + meta.skinId) : '纯色';
    const themeText = meta.theme === 'dark'
      ? (meta.darkFallback ? '暗色(跟随亮色)' : '暗色')
      : '亮色';
    if (badge) badge.textContent = scopeText + ' · ' + themeText + ' · ' + modeText;
    if (fbBadge) fbBadge.hidden = !meta.fallback;

    if (pngBytes && pngBytes.length > 0) {
      const nextUrl = URL.createObjectURL(new Blob([pngBytes], { type: 'image/png' }));
      const oldUrl = state.previewUrl;
      state.previewUrl = nextUrl;
      if (img) {
        img.src = nextUrl;
        img.hidden = false;
      }
      if (ph) ph.hidden = true;
      if (oldUrl) URL.revokeObjectURL(oldUrl);
    } else {
      if (img) img.hidden = true;
      if (ph) {
        ph.textContent = '原生预览未返回图像数据';
        ph.hidden = false;
      }
    }
  }

  function handleHostMessage(raw) {
    const { verb, values } = decodeMsg(raw);
    const reqKey = values.request || '';
    const tag = reqKey ? state.pendingReqs.get(reqKey) : null;

    if (verb === 'config.invalidated') {
      const targets = values.targets || '';
      if (targets === '*' || targets.includes('weasel.custom.yaml')) {
        if (!state.dirty) {
          state.loaded = false;
          if (state.activeTopTab === 'appearance' && state.subtab === 'style') {
            requestRead(true);
          }
        }
      }
      return;
    }

    if (verb === 'skin.result' && (values.op === 'apply' || values.op === 'clear') && values.ok === '1') {
      if (!state.dirty) {
        state.loaded = false;
      }
      return;
    }

    if (verb === 'appearance.state') {
      if (tag) state.pendingReqs.delete(reqKey);
      if (values.ok !== '1') {
        setStatus('error', CODE_TEXT[values.code] || '读取外观设置失败。');
        return;
      }
      state.loaded = true;
      state.recoveryRequired = false;
      state.revision = values.revision || '';
      state.dirty = values.dirty === '1';
      state.lockedBy = values.lockedBy || (isSkinWorkspaceDirty() ? 'skin' : '');
      state.values = Object.assign({}, values);
      state.activeSkinId = values.activeSkinId || '';
      state.hasActiveSkin = values.hasActiveSkin === '1';
      if (state.hasActiveSkin && !state.dirty && state.previewSeq === 0) {
        state.previewMode = 'activeSkin';
      }
      state.hasSchemaOverride = values.hasSchemaOverride === '1';
      state.schemaId = values.schemaId || '';
      state.schemaName = values.schemaName || '';
      state.schemaOverrideKeys = values.schemaOverrideKeys ? values.schemaOverrideKeys.split('|').filter(Boolean) : [];
      state.spacingAdjusted = values.spacingAdjusted === '1';
      state.resolvedMetrics = {
        spacing: values.res_spacing || '',
        candidate_spacing: values.res_candidate_spacing || '',
        hilite_spacing: values.res_hilite_spacing || '',
        margin_x: values.res_margin_x || '',
        margin_y: values.res_margin_y || ''
      };
      state.lightSchemeMissing = values.lightSchemeMissing === '1';
      state.darkSchemeMissing = values.darkSchemeMissing === '1';

      if (values.unsupportedYaml === '1') {
        showAlert('is-warn', 'weasel.custom.yaml 暂不支持自动改写', CODE_TEXT.unsupported_yaml, '', false);
      }

      renderFormValues();
      notifyDirty();
      setStatus('', state.dirty ? '预览已更新（weasel.custom.yaml，未保存）' : '已读取外观设置');
      schedulePreview(true);
      return;
    }

    if (verb === 'appearance.schemes') {
      if (values.ok !== '1') return;
      const page = parseInt(values.page || '1', 10) || 1;
      const totalPages = parseInt(values.totalPages || '1', 10) || 1;
      const count = parseInt(values.count || '0', 10) || 0;
      if (page === 1) {
        state.schemes = [];
        state.schemesMap.clear();
      }
      for (let i = 0; i < count; i++) {
        const pfx = 'item' + i + '_';
        const item = {
          id: values[pfx + 'id'] || '',
          name: values[pfx + 'name'] || '',
          author: values[pfx + 'author'] || '',
          sw: values[pfx + 'sw'] || ''
        };
        if (item.id && !state.schemesMap.has(item.id)) {
          state.schemes.push(item);
          state.schemesMap.set(item.id, item);
        }
      }
      renderSchemeSelects();
      if (page < totalPages && state.revision) {
        post('appearance.schemes', { revision: state.revision, page: String(page + 1) }, 'schemes');
      }
      return;
    }

    if (verb === 'appearance.fonts') {
      if (tag) state.pendingReqs.delete(reqKey);
      if (values.ok !== '1') {
        setStatus('error', '无法枚举系统 DirectWrite 字体。');
        return;
      }
      state.fontPage = parseInt(values.page || '1', 10) || 1;
      state.fontTotalPages = parseInt(values.totalPages || '1', 10) || 1;
      state.fontTotalItems = parseInt(values.totalItems || '0', 10) || 0;
      const count = parseInt(values.count || '0', 10) || 0;
      const items = [];
      for (let i = 0; i < count; i++) {
        items.push({
          token: values['item' + i + '_token'] || '',
          name: values['item' + i + '_name'] || ''
        });
      }
      state.fontItems = items;
      renderFontPicker();
      return;
    }

    if (verb === 'config.draft' && (tag === 'begin' || tag === 'discard')) {
      if (values.workspace && values.workspace !== 'appearance') return;
      state.pendingReqs.delete(reqKey);
      if (tag === 'begin') {
        if (values.ok !== '1') {
          state.pendingAction = null;
          if (values.code === 'recovery_required' || values.recoveryRequired === '1') {
            state.recoveryRequired = true;
            showAlert('is-recovery', '需要手动核对并恢复配置', CODE_TEXT.recovery_required, values.backupDisplay || '', true);
            updateInteractivity();
          } else if (values.code === 'draft_conflict') {
            state.lockedBy = values.conflictOwner || 'skin';
            updateInteractivity();
          } else {
            showAlert('is-warn', '配置版本已变化', CODE_TEXT.conflict, '', true);
          }
          return;
        }
        state.draftToken = values.draft || '';
        const pending = state.pendingAction;
        state.pendingAction = null;
        if (pending) {
          ensureDraftAndSendSet(pending.item, pending.value, pending.immediatePreview);
        }
      } else if (tag === 'discard') {
        state.draftToken = '';
        state.dirty = false;
        setFieldError('');
        notifyDirty();
        updateInteractivity();
        setStatus('', '已还原更改');
        schedulePreview(true);
      }
      return;
    }

    if (verb === 'config.updated' && (tag === 'set_immediate' || tag === 'set_debounced')) {
      if (values.workspace && values.workspace !== 'appearance') return;
      state.pendingReqs.delete(reqKey);
      if (values.ok !== '1') {
        setFieldError(values.diagnostic || CODE_TEXT.validation_failed);
        setStatus('error', CODE_TEXT.validation_failed);
        return;
      }
      setFieldError('');
      const item = values.item || '';
      const val = values.value || '';
      if (item) {
        state.values[item] = (val === '__inherit__') ? '' : val;
      }
      state.dirty = values.dirty === '1';
      renderFormValues();
      if (state.pickerOpen) renderFontPicker();
      notifyDirty();
      setStatus('', '预览已更新（weasel.custom.yaml，未保存）');
      schedulePreview(tag === 'set_immediate');
      return;
    }

    if (verb === 'appearance.frame') {
      if (values.ok === '0') {
        const ph = el('ap-preview-placeholder');
        const img = el('ap-preview-img');
        if (img) img.hidden = true;
        if (ph) {
          ph.textContent = CODE_TEXT.preview_failed;
          ph.hidden = false;
        }
        return;
      }
      const meta = {
        sequence: parseInt(values.sequence || '0', 10) || 0,
        frameId: values.frame_id || '',
        theme: values.theme || 'light',
        mode: values.mode || 'plain',
        scope: values.scope || 'base',
        scheme: values.scheme || '',
        darkFallback: values.dark_fallback === '1',
        skinApplied: values.skin_applied === '1',
        fallback: values.fallback === '1',
        skinId: values.skin_id || '',
        dpi: parseInt(values.dpi || '96', 10) || 96,
        byteLength: parseInt(values.byte_length || '0', 10) || 0,
        chunked: values.chunked === '1',
        partCount: parseInt(values.part_count || '0', 10) || 0
      };
      if (!meta.chunked) {
        const bytes = values.png ? base64UrlToBytes(values.png) : new Uint8Array(0);
        finishPreviewFrame(meta, bytes);
      } else {
        state.chunkBuffers.clear();
        state.chunkBuffers.set(meta.frameId, {
          meta: meta,
          parts: new Array(meta.partCount),
          received: 0
        });
      }
      return;
    }

    if (verb === 'appearance.frame_part') {
      const entry = state.chunkBuffers.get(values.frame_id || '');
      if (!entry) return;
      const idx = parseInt(values.index || '-1', 10);
      const cnt = parseInt(values.count || '0', 10);
      if (idx < 0 || idx >= entry.meta.partCount || cnt !== entry.meta.partCount) return;
      if (!entry.parts[idx]) {
        entry.parts[idx] = base64UrlToBytes(values.data || '');
        entry.received += 1;
      }
      if (entry.received === entry.meta.partCount) {
        state.chunkBuffers.delete(entry.meta.frameId);
        const total = entry.parts.reduce((acc, p) => acc + p.length, 0);
        if (total !== entry.meta.byteLength) return;
        const merged = new Uint8Array(total);
        let offset = 0;
        for (const p of entry.parts) {
          merged.set(p, offset);
          offset += p.length;
        }
        finishPreviewFrame(entry.meta, merged);
      }
      return;
    }

    if (verb === 'config.result' && (values.operation === 'appearance.apply' || tag === 'apply')) {
      if (tag) state.pendingReqs.delete(reqKey);
      state.busy = false;
      const ok = values.ok === '1';
      const code = values.code || (ok ? 'ok' : 'deploy_failed_rolled_back');
      const isRecovery = (values.recoveryRequired === '1' || code === 'recovery_required');
      const isPostPublishConflict = (values.postPublishConflict === '1');
      const text = CODE_TEXT[code] || values.diagnostic || code;

      // H2: NEVER advance revision on external conflict, post-publish conflict, or recovery_required!
      if (ok && !isPostPublishConflict && values.revision) {
        state.revision = values.revision;
      } else if (!ok && code !== 'conflict' && !isRecovery && values.revision) {
        state.revision = values.revision;
      }
      if (ok && isPostPublishConflict) {
        state.draftToken = '';
        state.dirty = false;
        state.revision = '';
        state.recoveryRequired = false;
        notifyDirty();
        const warnMsg = '部署已完成，但目标文件随后被外部修改，请先重新载入磁盘状态后再继续编辑。';
        setStatus('warn', warnMsg);
        showAlert('is-warn', '部署后检测到外部修改', warnMsg, '', true);
      } else if (ok) {
        state.draftToken = '';
        state.dirty = false;
        state.recoveryRequired = false;
        notifyDirty();
        const lvl = (code === 'saved_pending_reload' || code === 'reload_failed') ? 'warn' : (code === 'unchanged' ? '' : 'ok');
        setStatus(lvl, text);
        if (code === 'reload_failed') {
          showAlert('is-warn', '输入法服务恢复失败', text, '', false);
        } else {
          hideAlert();
        }
      } else {
        setStatus('error', text);
        if (isRecovery) {
          state.recoveryRequired = true;
          state.draftToken = '';
          state.dirty = false;
          state.revision = '';
          notifyDirty();
          showAlert('is-recovery', '需要手动核对并恢复配置', text, values.backupDisplay || '', true);
        } else if (code === 'conflict') {
          showAlert('is-warn', '外部修改冲突', text, '', true);
        } else {
          showAlert('is-error', '保存或部署未成功', text, values.backupDisplay || '', false);
        }
      }
      updateInteractivity();
    }
  }

  // Event bindings
  const subnav = document.querySelector('#appearance-root .cfg-subnav');
  if (subnav) {
    subnav.addEventListener('click', (e) => {
      const btn = e.target.closest('[role="tab"][data-subtab]');
      if (btn) switchSubtab(btn.dataset.subtab);
    });
    subnav.addEventListener('keydown', (e) => {
      const tabs = [el('ap-subtab-style'), el('ap-subtab-skin')].filter(Boolean);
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

  el('ap-scheme-filter').addEventListener('input', (e) => {
    state.schemeFilter = e.target.value || '';
    renderSchemeSelects();
  });
  el('ap-color-scheme').addEventListener('change', (e) => {
    ensureDraftAndSendSet('color_scheme', e.target.value, true);
  });
  el('ap-color-scheme-dark').addEventListener('change', (e) => {
    ensureDraftAndSendSet('color_scheme_dark', e.target.value, true);
  });

  el('ap-font-picker-toggle').addEventListener('click', () => {
    if (state.pickerOpen) {
      state.pickerOpen = false;
      renderFontPicker();
    } else {
      openFontPicker('font_face_primary');
    }
  });
  el('ap-font-picker-close').addEventListener('click', () => {
    state.pickerOpen = false;
    renderFontPicker();
  });
  el('ap-font-refresh').addEventListener('click', () => {
    post('appearance.fonts', { page: '1', query: state.fontQuery, refresh: '1' }, 'fonts');
  });
  el('ap-font-inherit-face').addEventListener('click', () => {
    const item = state.pickerTarget === 'label_font_face_primary' ? 'label_font_face' : 'comment_font_face';
    ensureDraftAndSendSet(item, '__inherit__', true);
  });
  el('ap-font-search').addEventListener('input', (e) => {
    state.fontQuery = e.target.value || '';
    state.fontPage = 1;
    if (state.fontDebounce) clearTimeout(state.fontDebounce);
    state.fontDebounce = setTimeout(() => {
      post('appearance.fonts', { page: '1', query: state.fontQuery }, 'fonts');
    }, 100);
  });
  el('ap-font-prev').addEventListener('click', () => {
    if (state.fontPage > 1) {
      post('appearance.fonts', { page: String(state.fontPage - 1), query: state.fontQuery }, 'fonts');
    }
  });
  el('ap-font-next').addEventListener('click', () => {
    if (state.fontPage < state.fontTotalPages) {
      post('appearance.fonts', { page: String(state.fontPage + 1), query: state.fontQuery }, 'fonts');
    }
  });

  for (const btn of document.querySelectorAll('#appearance-root .ap-font-pick-btn')) {
    btn.addEventListener('click', () => openFontPicker(btn.dataset.fontTarget));
  }

  el('ap-font-point').addEventListener('change', (e) => {
    ensureDraftAndSendSet('font_point', e.target.value.trim(), true);
  });
  el('ap-label-font-point').addEventListener('change', (e) => {
    const val = e.target.value.trim();
    ensureDraftAndSendSet('label_font_point', val === '' ? '__inherit__' : val, true);
  });
  el('ap-comment-font-point').addEventListener('change', (e) => {
    const val = e.target.value.trim();
    ensureDraftAndSendSet('comment_font_point', val === '' ? '__inherit__' : val, true);
  });
  el('ap-label-pt-inherit').addEventListener('click', () => {
    ensureDraftAndSendSet('label_font_point', '__inherit__', true);
  });
  el('ap-comment-pt-inherit').addEventListener('click', () => {
    ensureDraftAndSendSet('comment_font_point', '__inherit__', true);
  });

  el('ap-font-face-raw').addEventListener('change', (e) => {
    ensureDraftAndSendSet('font_face', e.target.value.trim(), false);
  });
  el('ap-label-font-raw').addEventListener('change', (e) => {
    const val = e.target.value.trim();
    ensureDraftAndSendSet('label_font_face', val === '' ? '__inherit__' : val, false);
  });
  el('ap-comment-font-raw').addEventListener('change', (e) => {
    const val = e.target.value.trim();
    ensureDraftAndSendSet('comment_font_face', val === '' ? '__inherit__' : val, false);
  });

  el('ap-layout-type').addEventListener('change', (e) => {
    ensureDraftAndSendSet('layout_type', e.target.value, true);
  });
  el('ap-align-type').addEventListener('change', (e) => {
    ensureDraftAndSendSet('align_type', e.target.value, true);
  });
  el('ap-preedit-type').addEventListener('change', (e) => {
    ensureDraftAndSendSet('preedit_type', e.target.value, true);
  });
  el('ap-inline-preedit').addEventListener('change', (e) => {
    ensureDraftAndSendSet('inline_preedit', e.target.checked ? 'true' : 'false', true);
  });
  el('ap-vertical-auto-reverse').addEventListener('change', (e) => {
    ensureDraftAndSendSet('vertical_auto_reverse', e.target.checked ? 'true' : 'false', true);
  });

  const debouncedInputs = [
    ['ap-corner-radius', 'corner_radius'],
    ['ap-hilited-corner-radius', 'hilited_corner_radius'],
    ['ap-border', 'border'],
    ['ap-margin-x', 'margin_x'],
    ['ap-margin-y', 'margin_y'],
    ['ap-candidate-spacing', 'candidate_spacing'],
    ['ap-spacing', 'spacing'],
    ['ap-hilite-spacing', 'hilite_spacing'],
    ['ap-shadow-radius', 'shadow_radius'],
    ['ap-hilite-padding-x', 'hilite_padding_x'],
    ['ap-hilite-padding-y', 'hilite_padding_y'],
    ['ap-shadow-offset-x', 'shadow_offset_x'],
    ['ap-shadow-offset-y', 'shadow_offset_y'],
    ['ap-min-width', 'min_width'],
    ['ap-max-width', 'max_width'],
    ['ap-min-height', 'min_height'],
    ['ap-max-height', 'max_height'],
    ['ap-label-format', 'label_format'],
    ['ap-mark-text', 'mark_text']
  ];
  for (const [id, item] of debouncedInputs) {
    const node = el(id);
    if (node) {
      node.addEventListener('change', () => ensureDraftAndSendSet(item, node.value.trim(), false));
    }
  }

  // Preview toggles
  el('ap-prev-light').addEventListener('click', () => {
    state.previewTheme = 'light';
    el('ap-prev-light').setAttribute('aria-pressed', 'true');
    el('ap-prev-dark').setAttribute('aria-pressed', 'false');
    schedulePreview(true);
  });
  el('ap-prev-dark').addEventListener('click', () => {
    state.previewTheme = 'dark';
    el('ap-prev-light').setAttribute('aria-pressed', 'false');
    el('ap-prev-dark').setAttribute('aria-pressed', 'true');
    schedulePreview(true);
  });
  el('ap-prev-skin').addEventListener('click', () => {
    if (!state.hasActiveSkin) return;
    state.previewMode = 'activeSkin';
    el('ap-prev-skin').setAttribute('aria-pressed', 'true');
    el('ap-prev-plain').setAttribute('aria-pressed', 'false');
    schedulePreview(true);
  });
  el('ap-prev-plain').addEventListener('click', () => {
    state.previewMode = 'plain';
    el('ap-prev-skin').setAttribute('aria-pressed', 'false');
    el('ap-prev-plain').setAttribute('aria-pressed', 'true');
    schedulePreview(true);
  });
  el('ap-scope-base').addEventListener('click', () => {
    state.previewScope = 'base';
    el('ap-scope-base').setAttribute('aria-pressed', 'true');
    el('ap-scope-schema').setAttribute('aria-pressed', 'false');
    schedulePreview(true);
  });
  el('ap-scope-schema').addEventListener('click', () => {
    if (!state.hasSchemaOverride) return;
    state.previewScope = 'schema';
    el('ap-scope-base').setAttribute('aria-pressed', 'false');
    el('ap-scope-schema').setAttribute('aria-pressed', 'true');
    schedulePreview(true);
  });

  el('ap-use-plain-btn').addEventListener('click', () => {
    switchSubtab('skin');
    if (window.HareSkinWorkspace && typeof window.HareSkinWorkspace.triggerClear === 'function') {
      window.HareSkinWorkspace.triggerClear();
    }
  });
  el('ap-edit-skin-btn').addEventListener('click', () => switchSubtab('skin'));
  el('ap-conflict-goto-skin').addEventListener('click', () => switchSubtab('skin'));
  el('ap-conflict-refresh').addEventListener('click', () => {
    state.lockedBy = isSkinWorkspaceDirty() ? 'skin' : '';
    updateInteractivity();
    if (!state.lockedBy) requestRead(true);
  });

  el('ap-alert-reload').addEventListener('click', () => {
    hideAlert();
    state.draftToken = '';
    state.dirty = false;
    notifyDirty();
    requestRead(true, { reconcile: true });
  });
  el('ap-alert-dismiss').addEventListener('click', hideAlert);

  el('ap-discard-btn').addEventListener('click', () => {
    if (!state.draftToken || state.busy) return;
    hideAlert();
    post('appearance.discard', { draft: state.draftToken }, 'discard');
  });
  el('ap-apply-btn').addEventListener('click', () => {
    if (!state.draftToken || !state.revision || state.busy) return;
    hideAlert();
    state.busy = true;
    updateInteractivity();
    setStatus('', '正在校验并部署 weasel.custom.yaml…');
    post('appearance.apply', {
      draft: state.draftToken,
      revision: state.revision,
      confirm: '1'
    }, 'apply');
  });

  window.addEventListener('hare:dirty-change', (e) => {
    if (e.detail && e.detail.tab === 'skin') {
      state.lockedBy = e.detail.dirty ? 'skin' : '';
      updateInteractivity();
    }
  });

  // Expose nested workspace switch helper for HareShell.switchTab('skin')
  window.HareAppearanceWorkspace = {
    switchSubtab,
    activeSubtab() { return state.subtab; }
  };

  if (window.HareShell) {
    window.HareShell.onTabActivate('__any__', (tab) => {
      state.activeTopTab = tab;
      syncFooterVisibility();
      if (tab !== 'appearance' && window.HareSkinWorkspace &&
          typeof window.HareSkinWorkspace.deactivate === 'function') {
        window.HareSkinWorkspace.deactivate();
      }
    });
    window.HareShell.onTabActivate('appearance', () => {
      state.activeTopTab = 'appearance';
      syncFooterVisibility();
      if (state.subtab === 'skin') {
        if (window.HareSkinWorkspace && typeof window.HareSkinWorkspace.activate === 'function') {
          window.HareSkinWorkspace.activate();
        }
      } else {
        state.lockedBy = isSkinWorkspaceDirty() ? 'skin' : '';
        updateInteractivity();
        if (!state.loaded) {
          requestRead(false);
        } else {
          schedulePreview(true);
        }
      }
    });
    window.HareShell.registerDirtyGuard('appearance', () => state.dirty);
    window.HareShell.onGlobalBusy((on) => {
      state.busy = Boolean(on);
      updateInteractivity();
    });
  }

  if (window.chrome && window.chrome.webview) {
    window.chrome.webview.addEventListener('message', (event) => {
      handleHostMessage(event.data);
    });
  }
})();
