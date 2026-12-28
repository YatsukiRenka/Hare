// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka
(function () {
  'use strict';

  const US = '\u001f';
  const el = (id) => document.getElementById(id);

  const SKIN_TEXT = {
    busy_skin_list: '正在加载皮肤列表…',
    busy_skin_open: '正在读取皮肤配置…',
    busy_skin_import: '正在校验并导入文件…',
    busy_skin_save: '正在保存皮肤…',
    busy_skin_apply: '正在应用皮肤并重新部署…',
    busy_skin_clear: '正在恢复纯色样式并重新部署…',
    skin_imported: '素材已导入，请在下方指定背景或立绘后保存',
    skin_saved: '皮肤已保存（尚未应用，点击“应用此皮肤”即可生效）',
    skin_applied: '皮肤已应用并完成部署',
    skin_cleared: '已恢复纯色样式，原有皮肤文件均保留在列表中',
    skin_copied: '已复制为用户皮肤，现在可以自由修改并保存',
    skin_discarded: '已放弃未保存的修改',
    skin_saved_pending_reload: '配置已保存并部署，但输入法服务未运行；待服务启动或下次部署后生效',
    skin_preview_fallback: '所选图片暂不可用，实时预览已回退为纯色样式',
    skin_busy: '另一项部署、保存或云同步任务正在运行，请等待完成后重试',
    skin_conflict: '皮肤或配置文件已被外部修改。请返回列表刷新或重新打开后再编辑，以免覆盖外部改动',
    skin_invalid_draft: '皮肤参数未通过校验：请至少保留一张有效图片，并检查切边、留白与缩放范围',
    skin_missing_asset: '至少需要设置一张背景图或立绘图片，才能保存皮肤',
    skin_slice_invalid: '九宫格切边超出原图：左右之和须小于原图宽度，上下之和须小于原图高度',
    skin_import_invalid_archive: '无法导入：文件不是有效的 .ssf 皮肤包，或压缩结构已损坏',
    skin_import_unsafe_path: '导入已拦截：皮肤包内包含非法路径或受保留文件名',
    skin_import_limit_exceeded: '无法导入：文件大小、条目数或图片分辨率超出限制（.ssf ≤ 32 MiB，单图 ≤ 16 MiB / 4096×4096 px）',
    skin_import_unsupported_format: '无法导入：仅支持 .ssf 皮肤包以及静态 PNG、JPEG、BMP 图片（不支持动图）',
    skin_import_no_images: '导入失败：皮肤包内未找到可用的静态图片素材',
    skin_import_drop_unsupported: '当前 WebView2 运行时不支持文件拖放，请点击“导入文件…”选择文件',
    skin_save_failed: '保存失败：无法写入用户皮肤目录，请检查磁盘空间与目录权限',
    skin_yaml_unsupported: '无法安全写入 weasel.custom.yaml：存在冲突或不支持的 YAML 结构，原文件未被改动',
    skin_deploy_failed: '部署失败，已自动恢复到先前的可用配置',
    skin_rollback_required: '部署失败且自动回滚未完成。请停止重复应用，前往用户目录检查 weasel.custom.yaml 的备份文件并手动恢复',
    skin_not_found: '未找到该皮肤，可能已被移除；请返回列表刷新',
    skin_readonly_shared: '内置皮肤为只读，请先点击“复制为我的皮肤并编辑”后再保存',
    skin_preview_failed: '实时预览渲染失败，请检查所选图片或尝试重新打开编辑器',
    skin_protocol_error: '界面消息校验失败，请重试当前操作'
  };

  const INVALID_REASON_TEXT = {
    invalid_manifest: 'skin.yaml 格式错误',
    unsupported_version: '皮肤格式版本不支持',
    missing_image: '引用的图片缺失或损坏',
    missing_asset: '引用的图片缺失或损坏',
    limit_exceeded: '图片尺寸或体积超限'
  };

  const ANCHORS = [
    ['top_left', '左上'],
    ['top', '正上'],
    ['top_right', '右上'],
    ['left', '正左'],
    ['center', '居中'],
    ['right', '正右'],
    ['bottom_left', '左下'],
    ['bottom', '正下'],
    ['bottom_right', '右下']
  ];
  const ANCHOR_LABELS = Object.fromEntries(ANCHORS);

  const state = {
    activeTab: 'cloud',
    catalogLoaded: false,
    view: 'catalog',
    busy: false,
    nextRequestId: 1,
    catalog: {
      total: 0,
      page: 1,
      pageSize: 24,
      totalPages: 1,
      activeId: '',
      items: []
    },
    catalogThumbUrls: new Map(),
    draft: null,
    dirty: false,
    editVariant: 'light',
    previewTheme: 'light',
    zoom: 'fit',
    showGuides: true,
    assetUrls: new Map(),
    previewUrl: '',
    previewFrame: null,
    latestPreviewReq: 0,
    latestPreviewRev: 0,
    chunkBuffers: new Map(),
    dragThrottleTimer: null,
    pendingDragSend: false,
    dragActive: false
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

  function postSkin(verb, fields) {
    const wv = window.chrome && window.chrome.webview;
    if (!wv) return 0;
    const req = state.nextRequestId++;
    const payload = Object.assign({ request: req }, fields || {});
    wv.postMessage(encodeMsg(verb, payload));
    return req;
  }

  function postSkinWithFile(verb, fields, file) {
    const wv = window.chrome && window.chrome.webview;
    if (!wv) return 0;
    const req = state.nextRequestId++;
    const payload = Object.assign({ request: req }, fields || {});
    const msg = encodeMsg(verb, payload);
    if (typeof wv.postMessageWithAdditionalObjects === 'function' && file) {
      wv.postMessageWithAdditionalObjects(msg, [file]);
    } else {
      wv.postMessage(msg);
    }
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

  function bytesToPngBlobUrl(bytes) {
    return URL.createObjectURL(new Blob([bytes], { type: 'image/png' }));
  }

  function setStatus(level, codeOrText) {
    const node = el('skin-status');
    if (!node) return;
    node.className = (level === 'ok' || level === 'warn' || level === 'error') ? level : '';
    if (!codeOrText) {
      node.textContent = '';
      return;
    }
    node.textContent = SKIN_TEXT[codeOrText] || codeOrText;
  }

  function setBusy(on) {
    state.busy = on;
    const dz = el('skin-dropzone');
    if (dz) dz.classList.toggle('is-busy', on);
    const ids = [
      'skin-btn-new', 'skin-btn-import', 'skin-btn-clear',
      'skin-empty-import', 'skin-empty-new', 'skin-btn-refresh',
      'skin-btn-back', 'skin-btn-copy-shared', 'skin-btn-import-more',
      'skin-btn-discard', 'skin-btn-save', 'skin-btn-apply-only', 'skin-btn-save-apply'
    ];
    for (const id of ids) {
      const btn = el(id);
      if (btn) btn.disabled = on;
    }
    const clearBtn = el('skin-btn-clear');
    if (clearBtn) clearBtn.disabled = on || !state.catalog.activeId;
    if (state.view === 'editor' && state.draft) {
      syncEditorInteractivity();
    }
    if (state.view === 'catalog') {
      document.querySelectorAll('#skin-grid button').forEach((btn) => {
        if (btn.dataset.invalidBtn === '1') {
          btn.disabled = true;
        } else {
          btn.disabled = on;
        }
      });
    }
  }

  // -------------------------------------------------------------------------
  // Global Tab Navigation (Cloud Sync <-> Skin)
  // -------------------------------------------------------------------------
  function switchTab(target) {
    state.activeTab = target;
    const isSkin = target === 'skin';
    const tabCloud = el('tab-cloud');
    const tabSkin = el('tab-skin');
    tabCloud.setAttribute('aria-selected', isSkin ? 'false' : 'true');
    tabCloud.tabIndex = isSkin ? -1 : 0;
    tabSkin.setAttribute('aria-selected', isSkin ? 'true' : 'false');
    tabSkin.tabIndex = isSkin ? 0 : -1;
    el('view-cloud').hidden = isSkin;
    el('view-skin').hidden = !isSkin;
    document.title = isSkin ? '皮肤设置' : '云同步设置';

    if (isSkin && !state.catalogLoaded) {
      state.catalogLoaded = true;
      requestCatalog(1);
    }
  }

  el('tab-cloud').addEventListener('click', () => switchTab('cloud'));
  el('tab-skin').addEventListener('click', () => switchTab('skin'));
  document.querySelector('#app-nav [role="tablist"]').addEventListener('keydown', (e) => {
    const tabs = [el('tab-cloud'), el('tab-skin')];
    const cur = tabs.indexOf(document.activeElement);
    if (cur < 0) return;
    let next = -1;
    if (e.key === 'ArrowRight' || e.key === 'ArrowLeft') {
      next = (cur + 1) % tabs.length;
    } else if (e.key === 'Home') {
      next = 0;
    } else if (e.key === 'End') {
      next = tabs.length - 1;
    }
    if (next >= 0) {
      e.preventDefault();
      tabs[next].focus();
      switchTab(next === 0 ? 'cloud' : 'skin');
    }
  });

  // -------------------------------------------------------------------------
  // Window-wide File Drop Protection & Designated Drop Zones
  // -------------------------------------------------------------------------
  window.addEventListener('dragover', (e) => {
    e.preventDefault();
    if (e.dataTransfer) e.dataTransfer.dropEffect = 'none';
  });
  window.addEventListener('drop', (e) => {
    e.preventDefault();
  });

  function wireDropZone(zoneEl, modeProvider) {
    if (!zoneEl) return;
    const titleEl = zoneEl.id === 'skin-dropzone' ? el('skin-dropzone-title') : null;
    const defaultTitle = titleEl ? titleEl.textContent : '';

    const canAccept = (e) => {
      if (state.activeTab !== 'skin' || state.busy) return false;
      if (zoneEl.id === 'skin-asset-gallery' && (!state.draft || state.draft.readonly)) return false;
      const items = e.dataTransfer && e.dataTransfer.items;
      if (items && items.length > 1) return false;
      return true;
    };

    zoneEl.addEventListener('dragenter', (e) => {
      e.preventDefault();
      e.stopPropagation();
      if (!canAccept(e)) return;
      zoneEl.classList.add('is-dragover');
      if (titleEl) titleEl.textContent = '松开鼠标以导入该文件';
    });
    zoneEl.addEventListener('dragover', (e) => {
      e.preventDefault();
      e.stopPropagation();
      const ok = canAccept(e);
      if (e.dataTransfer) e.dataTransfer.dropEffect = ok ? 'copy' : 'none';
      zoneEl.classList.toggle('is-dragover', ok);
      if (titleEl) titleEl.textContent = ok ? '松开鼠标以导入该文件' : defaultTitle;
    });
    zoneEl.addEventListener('dragleave', (e) => {
      if (!zoneEl.contains(e.relatedTarget)) {
        zoneEl.classList.remove('is-dragover');
        if (titleEl) titleEl.textContent = defaultTitle;
      }
    });
    zoneEl.addEventListener('drop', (e) => {
      e.preventDefault();
      e.stopPropagation();
      zoneEl.classList.remove('is-dragover');
      if (titleEl) titleEl.textContent = defaultTitle;
      if (state.activeTab !== 'skin') return;
      if (state.busy) {
        setStatus('error', 'skin_busy');
        return;
      }
      const files = e.dataTransfer && e.dataTransfer.files;
      if (!files || files.length !== 1) {
        setStatus('error', 'skin_import_unsupported_format');
        return;
      }
      const mode = modeProvider();
      const payload = { source: 'drop', mode: mode };
      if (mode !== 'new' && state.draft) {
        payload.draft = state.draft.draftId;
        payload.revision = state.draft.revision;
        payload.variant = state.editVariant;
      }
      postSkinWithFile('skin.import', payload, files[0]);
    });
  }

  wireDropZone(el('skin-dropzone'), () => 'new');
  wireDropZone(el('skin-asset-gallery'), () => 'add');

  // -------------------------------------------------------------------------
  // Catalog View
  // -------------------------------------------------------------------------
  function clearCatalogThumbUrls() {
    for (const url of state.catalogThumbUrls.values()) {
      URL.revokeObjectURL(url);
    }
    state.catalogThumbUrls.clear();
  }

  function showCatalogView() {
    state.view = 'catalog';
    el('skin-catalog-view').hidden = false;
    el('skin-editor-view').hidden = true;
    el('skin-catalog-footer-actions').hidden = false;
    el('skin-editor-footer-actions').hidden = true;
  }

  function showEditorView() {
    state.view = 'editor';
    el('skin-catalog-view').hidden = true;
    el('skin-editor-view').hidden = false;
    el('skin-catalog-footer-actions').hidden = true;
    el('skin-editor-footer-actions').hidden = false;
  }

  function requestCatalog(page) {
    setStatus('busy', 'busy_skin_list');
    postSkin('skin.list', { page: page || 1, page_size: 24 });
  }

  function renderCatalog() {
    const grid = el('skin-grid');
    const empty = el('skin-empty-state');
    const pager = el('skin-pagination');
    grid.textContent = '';

    const items = state.catalog.items;
    empty.hidden = items.length > 0;
    grid.hidden = items.length === 0;

    for (const item of items) {
      const card = document.createElement('article');
      card.className = 'skin-card';
      if (item.active) card.classList.add('is-active');
      if (!item.valid) card.classList.add('is-invalid');
      card.dataset.skinId = item.id;

      const thumb = document.createElement('div');
      thumb.className = 'skin-card-thumb skin-checker';
      if (!item.valid) {
        const msg = document.createElement('span');
        msg.className = 'skin-card-thumb-msg';
        msg.textContent = '无法渲染预览';
        thumb.appendChild(msg);
      } else {
        const existingUrl = state.catalogThumbUrls.get(item.id);
        if (existingUrl) {
          const img = document.createElement('img');
          img.src = existingUrl;
          img.alt = item.name + ' 缩略图';
          thumb.appendChild(img);
        } else {
          const msg = document.createElement('span');
          msg.className = 'skin-card-thumb-msg';
          msg.textContent = '渲染缩略图中…';
          thumb.appendChild(msg);
        }
      }
      card.appendChild(thumb);

      const body = document.createElement('div');
      body.className = 'skin-card-body';

      const head = document.createElement('div');
      head.className = 'skin-card-head';
      const title = document.createElement('span');
      title.className = 'skin-card-name';
      title.textContent = item.name || item.id;
      head.appendChild(title);

      if (!item.valid) {
        const b = document.createElement('span');
        b.className = 'skin-badge invalid';
        b.textContent = '已损坏';
        head.appendChild(b);
      } else if (item.active) {
        const b = document.createElement('span');
        b.className = 'skin-badge active';
        b.textContent = '当前使用';
        head.appendChild(b);
      } else if (item.shared) {
        const b = document.createElement('span');
        b.className = 'skin-badge shared';
        b.textContent = '内置只读';
        head.appendChild(b);
      }
      body.appendChild(head);

      const meta = document.createElement('div');
      meta.className = 'skin-card-meta';
      if (!item.valid) {
        meta.textContent = INVALID_REASON_TEXT[item.diag] || '图片缺失或超出限制';
      } else if (item.shared) {
        meta.textContent = '作者：' + (item.author || 'Hare 内置');
      } else {
        meta.textContent = item.author ? ('作者：' + item.author) : ('ID：' + item.id);
      }
      body.appendChild(meta);

      const actions = document.createElement('div');
      actions.className = 'skin-card-actions';

      const openBtn = document.createElement('button');
      openBtn.type = 'button';
      openBtn.className = 'compact skin-card-open';
      if (!item.valid) {
        openBtn.textContent = '查看详情';
        openBtn.addEventListener('click', () => {
          setStatus('error', (item.name || item.id) + '：' + (INVALID_REASON_TEXT[item.diag] || 'skin.yaml 格式错误或图片不可用'));
        });
      } else {
        openBtn.textContent = item.shared ? '查看' : '编辑';
        openBtn.addEventListener('click', () => {
          setStatus('busy', 'busy_skin_open');
          postSkin('skin.open', { id: item.id, copy: '0' });
        });
      }
      actions.appendChild(openBtn);

      if (!item.valid) {
        const note = document.createElement('span');
        note.className = 'skin-card-state-note';
        note.textContent = '不可应用';
        actions.appendChild(note);
      } else if (item.active && !item.needsApply) {
        const note = document.createElement('span');
        note.className = 'skin-card-state-note';
        note.textContent = '当前已启用';
        actions.appendChild(note);
      } else {
        const applyBtn = document.createElement('button');
        applyBtn.type = 'button';
        applyBtn.className = 'compact';
        applyBtn.textContent = item.active ? '应用更新' : '应用';
        applyBtn.disabled = state.busy;
        applyBtn.addEventListener('click', () => {
          postSkin('skin.apply', { id: item.id, save: '0' });
        });
        actions.appendChild(applyBtn);
      }

      body.appendChild(actions);
      card.appendChild(body);
      grid.appendChild(card);
    }

    const clearBtn = el('skin-btn-clear');
    if (clearBtn) clearBtn.disabled = state.busy || !state.catalog.activeId;

    if (state.catalog.total > state.catalog.pageSize) {
      pager.hidden = false;
      el('skin-page-info').textContent =
        '共 ' + state.catalog.total + ' 套皮肤 · 第 ' + state.catalog.page + ' / ' + state.catalog.totalPages + ' 页';
      el('skin-page-prev').disabled = state.busy || state.catalog.page <= 1;
      el('skin-page-next').disabled = state.busy || state.catalog.page >= state.catalog.totalPages;
    } else {
      pager.hidden = true;
    }
  }

  // -------------------------------------------------------------------------
  // 3x3 Anchor & Pivot Matrices
  // -------------------------------------------------------------------------
  function buildMatrix(containerId, onSelect) {
    const host = el(containerId);
    host.textContent = '';
    ANCHORS.forEach(([val, label], idx) => {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'skin-matrix-cell';
      btn.setAttribute('role', 'radio');
      btn.setAttribute('aria-checked', 'false');
      btn.setAttribute('aria-label', label + ' (' + val + ')');
      btn.title = label + ' (' + val + ')';
      btn.dataset.value = val;
      btn.dataset.index = String(idx);
      btn.tabIndex = idx === 0 ? 0 : -1;
      btn.addEventListener('click', () => onSelect(val));
      btn.addEventListener('keydown', (e) => {
        const row = Math.floor(idx / 3);
        const col = idx % 3;
        let nr = row, nc = col;
        if (e.key === 'ArrowRight') nc = (col + 1) % 3;
        else if (e.key === 'ArrowLeft') nc = (col + 2) % 3;
        else if (e.key === 'ArrowDown') nr = (row + 1) % 3;
        else if (e.key === 'ArrowUp') nr = (row + 2) % 3;
        else return;
        e.preventDefault();
        const nextIdx = nr * 3 + nc;
        const nextBtn = host.children[nextIdx];
        if (nextBtn && !nextBtn.disabled) {
          nextBtn.focus();
          onSelect(ANCHORS[nextIdx][0]);
        }
      });
      host.appendChild(btn);
    });
  }

  function updateMatrixSelection(containerId, captionId, value, disabled) {
    const host = el(containerId);
    Array.from(host.children).forEach((btn) => {
      const selected = btn.dataset.value === value;
      btn.setAttribute('aria-checked', selected ? 'true' : 'false');
      btn.tabIndex = selected ? 0 : -1;
      btn.disabled = disabled;
    });
    const label = ANCHOR_LABELS[value] || value;
    el(captionId).textContent = label + ' (' + value + ')';
  }

  // -------------------------------------------------------------------------
  // Editor Draft Helpers
  // -------------------------------------------------------------------------
  function clearAssetUrls() {
    for (const url of state.assetUrls.values()) {
      URL.revokeObjectURL(url);
    }
    state.assetUrls.clear();
  }

  function clearPreviewUrl() {
    if (state.previewUrl) {
      URL.revokeObjectURL(state.previewUrl);
      state.previewUrl = '';
    }
  }

  function effectiveSpec(variant) {
    const d = state.draft;
    if (!d) return null;
    if (variant !== 'dark') return Object.assign({}, d.light);
    const dk = d.dark;
    return {
      bgAsset: dk.bgAsset !== undefined ? dk.bgAsset : d.light.bgAsset,
      bgMode: dk.bgMode !== undefined ? dk.bgMode : d.light.bgMode,
      bgSlice: dk.bgSlice !== undefined ? dk.bgSlice.slice() : d.light.bgSlice.slice(),
      bgPad: dk.bgPad !== undefined ? dk.bgPad.slice() : d.light.bgPad.slice(),
      spAsset: dk.spAsset !== undefined ? dk.spAsset : d.light.spAsset,
      spAnchor: dk.spAnchor !== undefined ? dk.spAnchor : d.light.spAnchor,
      spPivot: dk.spPivot !== undefined ? dk.spPivot : d.light.spPivot,
      spOffset: dk.spOffset !== undefined ? dk.spOffset.slice() : d.light.spOffset.slice(),
      spScale: dk.spScale !== undefined ? dk.spScale : d.light.spScale,
      spZ: dk.spZ !== undefined ? dk.spZ : d.light.spZ
    };
  }

  function findAsset(assetId) {
    if (!state.draft || !assetId) return null;
    return state.draft.assets.find((a) => a.id === assetId) || null;
  }

  function validateSliceInputs(spec) {
    if (!spec || !spec.bgAsset || spec.bgMode !== 'nine_slice') {
      el('skin-slice-error').hidden = true;
      ['skin-slice-l', 'skin-slice-t', 'skin-slice-r', 'skin-slice-b'].forEach((id) => {
        el(id).classList.remove('is-invalid');
      });
      return true;
    }
    const asset = findAsset(spec.bgAsset);
    if (!asset || !asset.w || !asset.h) return true;
    const [sl, st, sr, sb] = spec.bgSlice;
    const badH = sl < 0 || sr < 0 || (sl + sr) >= asset.w;
    const badV = st < 0 || sb < 0 || (st + sb) >= asset.h;
    el('skin-slice-l').classList.toggle('is-invalid', badH);
    el('skin-slice-r').classList.toggle('is-invalid', badH);
    el('skin-slice-t').classList.toggle('is-invalid', badV);
    el('skin-slice-b').classList.toggle('is-invalid', badV);
    el('skin-slice-error').hidden = !(badH || badV);
    return !(badH || badV);
  }

  function buildDraftWireFields() {
    const d = state.draft;
    const f = {
      draft: d.draftId,
      revision: d.revision,
      name: d.name,
      author: d.author,
      l_bg_asset: d.light.bgAsset,
      l_bg_mode: d.light.bgMode,
      l_bg_sl: d.light.bgSlice[0],
      l_bg_st: d.light.bgSlice[1],
      l_bg_sr: d.light.bgSlice[2],
      l_bg_sb: d.light.bgSlice[3],
      l_bg_pl: d.light.bgPad[0],
      l_bg_pt: d.light.bgPad[1],
      l_bg_pr: d.light.bgPad[2],
      l_bg_pb: d.light.bgPad[3],
      l_sp_asset: d.light.spAsset,
      l_sp_anchor: d.light.spAnchor,
      l_sp_pivot: d.light.spPivot,
      l_sp_ox: d.light.spOffset[0],
      l_sp_oy: d.light.spOffset[1],
      l_sp_scale: d.light.spScale,
      l_sp_z: d.light.spZ
    };
    const dk = d.dark;
    if (dk.bgAsset !== undefined) f.d_bg_asset = dk.bgAsset;
    if (dk.bgMode !== undefined) f.d_bg_mode = dk.bgMode;
    if (dk.bgSlice !== undefined) {
      f.d_bg_sl = dk.bgSlice[0];
      f.d_bg_st = dk.bgSlice[1];
      f.d_bg_sr = dk.bgSlice[2];
      f.d_bg_sb = dk.bgSlice[3];
    }
    if (dk.bgPad !== undefined) {
      f.d_bg_pl = dk.bgPad[0];
      f.d_bg_pt = dk.bgPad[1];
      f.d_bg_pr = dk.bgPad[2];
      f.d_bg_pb = dk.bgPad[3];
    }
    if (dk.spAsset !== undefined) f.d_sp_asset = dk.spAsset;
    if (dk.spAnchor !== undefined) f.d_sp_anchor = dk.spAnchor;
    if (dk.spPivot !== undefined) f.d_sp_pivot = dk.spPivot;
    if (dk.spOffset !== undefined) {
      f.d_sp_ox = dk.spOffset[0];
      f.d_sp_oy = dk.spOffset[1];
    }
    if (dk.spScale !== undefined) f.d_sp_scale = dk.spScale;
    if (dk.spZ !== undefined) f.d_sp_z = dk.spZ;
    return f;
  }

  function requestPreview(immediate) {
    if (!state.draft) return;
    const spec = effectiveSpec(state.previewTheme);
    if (!validateSliceInputs(effectiveSpec(state.editVariant))) {
      return;
    }
    const doSend = () => {
      if (!state.draft) return;
      el('skin-preview-updating').hidden = false;
      const dpi = Math.max(48, Math.min(960, Math.round((window.devicePixelRatio || 1) * 96)));
      const fields = Object.assign(buildDraftWireFields(), {
        preview_theme: state.previewTheme,
        dpi: dpi
      });
      const req = postSkin('skin.preview', fields);
      state.latestPreviewReq = req;
      state.latestPreviewRev = state.draft.revision;
    };
    if (immediate) {
      if (state.dragThrottleTimer) {
        clearTimeout(state.dragThrottleTimer);
        state.dragThrottleTimer = null;
      }
      state.pendingDragSend = false;
      doSend();
      return;
    }
    if (!state.dragThrottleTimer) {
      doSend();
      state.dragThrottleTimer = setTimeout(() => {
        state.dragThrottleTimer = null;
        if (state.pendingDragSend) {
          state.pendingDragSend = false;
          doSend();
        }
      }, 33);
    } else {
      state.pendingDragSend = true;
    }
  }

  function markDraftEdited(immediatePreview) {
    if (!state.draft || state.draft.readonly) return;
    state.draft.revision += 1;
    state.dirty = true;
    el('skin-dirty-badge').hidden = false;
    renderEditorControls();
    requestPreview(immediatePreview !== false);
  }

  function setVariantField(key, value) {
    if (!state.draft || state.draft.readonly) return;
    if (state.editVariant === 'dark') {
      state.draft.dark[key] = value;
    } else {
      state.draft.light[key] = value;
    }
  }

  function renderGallery() {
    const d = state.draft;
    const wrap = el('skin-asset-gallery');
    const strip = el('skin-gallery-strip');
    if (!d || d.assets.length <= 1 || (!d.isNew && !d.fromSsf && d.assets.length <= 2)) {
      wrap.hidden = true;
      return;
    }
    wrap.hidden = false;
    el('skin-gallery-title').textContent = d.fromSsf
      ? ('已导入素材（' + d.assets.length + ' 张）· 已自动推荐背景图，未导入搜狗坐标；请手动指定或微调')
      : ('已导入素材（' + d.assets.length + ' 张）· 请指定背景或立绘');
    const spec = effectiveSpec(state.editVariant);
    strip.textContent = '';

    for (const asset of d.assets) {
      const tile = document.createElement('div');
      tile.className = 'skin-asset-tile';

      const thumb = document.createElement('div');
      thumb.className = 'skin-asset-thumb skin-checker';
      const url = state.assetUrls.get(asset.id);
      if (url) {
        const img = document.createElement('img');
        img.src = url;
        img.alt = asset.label || asset.id;
        thumb.appendChild(img);
      }
      tile.appendChild(thumb);

      const tags = document.createElement('div');
      tags.className = 'skin-asset-tags';
      if (spec.bgAsset === asset.id) {
        const b = document.createElement('span');
        b.className = 'skin-badge active';
        b.textContent = '当前背景';
        tags.appendChild(b);
      }
      if (spec.spAsset === asset.id) {
        const b = document.createElement('span');
        b.className = 'skin-badge sprite';
        b.textContent = '当前立绘';
        tags.appendChild(b);
      }
      tile.appendChild(tags);

      const dim = document.createElement('div');
      dim.className = 'skin-asset-dim';
      dim.title = asset.label || asset.id;
      dim.textContent = asset.w + '×' + asset.h + ' px';
      tile.appendChild(dim);

      const btns = document.createElement('div');
      btns.className = 'skin-asset-btns';
      const bgBtn = document.createElement('button');
      bgBtn.type = 'button';
      bgBtn.textContent = '设为背景';
      bgBtn.disabled = d.readonly || state.busy;
      bgBtn.addEventListener('click', () => {
        setVariantField('bgAsset', asset.id);
        markDraftEdited(true);
      });
      const spBtn = document.createElement('button');
      spBtn.type = 'button';
      spBtn.textContent = '设为立绘';
      spBtn.disabled = d.readonly || state.busy;
      spBtn.addEventListener('click', () => {
        setVariantField('spAsset', asset.id);
        markDraftEdited(true);
      });
      btns.appendChild(bgBtn);
      btns.appendChild(spBtn);
      tile.appendChild(btns);
      strip.appendChild(tile);
    }
  }

  function updateSliceLines(spec) {
    const asset = spec ? findAsset(spec.bgAsset) : null;
    const show = !!(spec && spec.bgAsset && spec.bgMode === 'nine_slice' && asset && asset.w > 0 && asset.h > 0);
    el('skin-slice-inspector-wrap').hidden = !show;
    el('skin-slice-fields-wrap').hidden = !(spec && spec.bgMode === 'nine_slice');
    if (!show) return;

    const url = state.assetUrls.get(asset.id);
    const img = el('skin-slice-img');
    if (url && img.src !== url) {
      img.src = url;
    }
    const [sl, st, sr, sb] = spec.bgSlice;
    const clampPct = (v) => Math.max(0, Math.min(100, v));
    el('skin-slice-line-l').style.left = clampPct((sl / asset.w) * 100) + '%';
    el('skin-slice-line-r').style.left = clampPct(((asset.w - sr) / asset.w) * 100) + '%';
    el('skin-slice-line-t').style.top = clampPct((st / asset.h) * 100) + '%';
    el('skin-slice-line-b').style.top = clampPct(((asset.h - sb) / asset.h) * 100) + '%';
    const ro = state.draft && state.draft.readonly;
    ['skin-slice-line-l', 'skin-slice-line-r', 'skin-slice-line-t', 'skin-slice-line-b'].forEach((id) => {
      el(id).classList.toggle('is-readonly', !!ro);
    });
  }

  function syncEditorInteractivity() {
    const d = state.draft;
    if (!d) return;
    const ro = !!d.readonly || state.busy;
    const spec = effectiveSpec(state.editVariant);
    const hasBg = !!spec.bgAsset;
    const hasSp = !!spec.spAsset;

    el('skin-input-name').readOnly = ro;
    el('skin-input-author').readOnly = ro;
    el('skin-bg-pick').disabled = ro;
    el('skin-bg-clear').disabled = ro || !hasBg;
    document.querySelectorAll('input[name="skin-bg-mode"]').forEach((r) => { r.disabled = ro || !hasBg; });
    ['skin-slice-l', 'skin-slice-t', 'skin-slice-r', 'skin-slice-b'].forEach((id) => {
      el(id).disabled = ro || !hasBg || spec.bgMode !== 'nine_slice';
    });
    ['skin-pad-l', 'skin-pad-t', 'skin-pad-r', 'skin-pad-b'].forEach((id) => {
      el(id).disabled = ro || !hasBg;
    });

    el('skin-sp-pick').disabled = ro;
    el('skin-sp-clear').disabled = ro || !hasSp;
    updateMatrixSelection('skin-anchor-matrix', 'skin-anchor-caption', spec.spAnchor, ro || !hasSp);
    updateMatrixSelection('skin-pivot-matrix', 'skin-pivot-caption', spec.spPivot, ro || !hasSp);
    el('skin-sp-ox').disabled = ro || !hasSp;
    el('skin-sp-oy').disabled = ro || !hasSp;
    el('skin-sp-offset-reset').disabled = ro || !hasSp;
    el('skin-sp-scale-range').disabled = ro || !hasSp;
    el('skin-sp-scale').disabled = ro || !hasSp;
    el('skin-sp-scale-reset').disabled = ro || !hasSp;
    document.querySelectorAll('input[name="skin-sp-z"]').forEach((r) => { r.disabled = ro || !hasSp; });

    el('skin-btn-copy-shared').disabled = state.busy;
    el('skin-btn-import-more').disabled = ro;
    el('skin-btn-discard').disabled = state.busy || d.readonly;
    el('skin-btn-save').disabled = state.busy || d.readonly;
    el('skin-btn-save-apply').disabled = state.busy || d.readonly;
    // Apply remains enabled for inactive saved user skins, inactive read-only
    // shared skins, and already-active skins that have a newly saved revision
    // awaiting re-apply (needsApply).
    const applyOnly = el('skin-btn-apply-only');
    applyOnly.disabled = state.busy || d.isNew || state.dirty || (d.active && !d.needsApply);
    if (state.dirty) {
      applyOnly.title = '存在未保存修改，请点击“仅保存”或“保存并应用”';
    } else if (d.active && !d.needsApply) {
      applyOnly.title = '该皮肤已是当前使用皮肤';
    } else if (d.active && d.needsApply) {
      applyOnly.title = '已保存新版本，点击即可重新应用生效';
    } else {
      applyOnly.removeAttribute('title');
    }
  }

  function renderEditorControls() {
    const d = state.draft;
    if (!d) return;
    const isDark = state.editVariant === 'dark';
    const spec = effectiveSpec(state.editVariant);

    el('skin-editor-title').textContent = (d.isNew ? '新建皮肤：' : '编辑皮肤：') + (d.name || d.skinId);
    el('skin-dirty-badge').hidden = !state.dirty;
    el('skin-dark-banner').hidden = !isDark;
    el('skin-shared-banner').hidden = !d.readonly;
    el('skin-var-light').setAttribute('aria-pressed', isDark ? 'false' : 'true');
    el('skin-var-dark').setAttribute('aria-pressed', isDark ? 'true' : 'false');

    el('skin-input-name').value = d.name;
    el('skin-input-author').value = d.author;
    el('skin-input-id').value = d.skinId;

    // Background block
    const bgAsset = findAsset(spec.bgAsset);
    const bgThumb = el('skin-bg-thumb');
    const bgUrl = bgAsset ? state.assetUrls.get(bgAsset.id) : '';
    if (bgUrl) {
      bgThumb.src = bgUrl;
      bgThumb.hidden = false;
    } else {
      bgThumb.hidden = true;
    }
    el('skin-bg-filename').textContent = bgAsset ? (bgAsset.label || bgAsset.id) : '未选择背景图';
    el('skin-bg-dims').textContent = bgAsset ? (bgAsset.w + '×' + bgAsset.h + ' px') : '—';

    document.querySelectorAll('input[name="skin-bg-mode"]').forEach((r) => {
      r.checked = r.value === spec.bgMode;
    });
    el('skin-slice-l').value = spec.bgSlice[0];
    el('skin-slice-t').value = spec.bgSlice[1];
    el('skin-slice-r').value = spec.bgSlice[2];
    el('skin-slice-b').value = spec.bgSlice[3];
    el('skin-pad-l').value = spec.bgPad[0];
    el('skin-pad-t').value = spec.bgPad[1];
    el('skin-pad-r').value = spec.bgPad[2];
    el('skin-pad-b').value = spec.bgPad[3];
    updateSliceLines(spec);
    validateSliceInputs(spec);

    // Sprite block
    const spAsset = findAsset(spec.spAsset);
    const spThumb = el('skin-sp-thumb');
    const spUrl = spAsset ? state.assetUrls.get(spAsset.id) : '';
    if (spUrl) {
      spThumb.src = spUrl;
      spThumb.hidden = false;
    } else {
      spThumb.hidden = true;
    }
    el('skin-sp-filename').textContent = spAsset ? (spAsset.label || spAsset.id) : '未选择立绘';
    el('skin-sp-dims').textContent = spAsset ? (spAsset.w + '×' + spAsset.h + ' px') : '—';
    el('skin-sp-ox').value = spec.spOffset[0];
    el('skin-sp-oy').value = spec.spOffset[1];
    el('skin-sp-scale-range').value = spec.spScale;
    el('skin-sp-scale').value = spec.spScale;
    document.querySelectorAll('input[name="skin-sp-z"]').forEach((r) => {
      r.checked = r.value === spec.spZ;
    });
    el('skin-sp-fg-warn').hidden = !(spec.spAsset && spec.spZ === 'foreground');

    // Dark-variant inheritance indicators & per-field reset buttons
    el('skin-bg-inherit-bar').hidden = !isDark;
    el('skin-bg-inherit-label').hidden = d.dark.bgAsset !== undefined;
    el('skin-bg-reset-inherit').hidden = d.dark.bgAsset === undefined || d.readonly;
    el('skin-sp-inherit-bar').hidden = !isDark;
    el('skin-sp-inherit-label').hidden = d.dark.spAsset !== undefined;
    el('skin-sp-reset-inherit').hidden = d.dark.spAsset === undefined || d.readonly;

    const resetMap = {
      bg_mode: d.dark.bgMode !== undefined,
      bg_slice: d.dark.bgSlice !== undefined,
      bg_pad: d.dark.bgPad !== undefined,
      sp_anchor: d.dark.spAnchor !== undefined,
      sp_pivot: d.dark.spPivot !== undefined,
      sp_offset: d.dark.spOffset !== undefined,
      sp_scale: d.dark.spScale !== undefined,
      sp_z: d.dark.spZ !== undefined
    };
    document.querySelectorAll('[data-reset-dark]').forEach((btn) => {
      const k = btn.dataset.resetDark;
      btn.hidden = !(isDark && resetMap[k] && !d.readonly);
    });
    document.querySelectorAll('[data-inherit-dark]').forEach((tag) => {
      const k = tag.dataset.inheritDark;
      tag.hidden = !(isDark && !resetMap[k]);
    });

    renderGallery();
    syncEditorInteractivity();
  }

  function syncPreviewThemeButtons() {
    const isDarkPrev = state.previewTheme === 'dark';
    el('skin-prev-light').setAttribute('aria-pressed', isDarkPrev ? 'false' : 'true');
    el('skin-prev-dark').setAttribute('aria-pressed', isDarkPrev ? 'true' : 'false');
  }

  function updateSpriteLabelPlacement(spTop, spBottom, dispH) {
    const label = el('skin-sprite-handle-label');
    if (!label) return;
    label.classList.remove('is-below', 'is-inside');
    if (spTop < 22) {
      if ((dispH - spBottom) >= 24) {
        label.classList.add('is-below');
      } else {
        label.classList.add('is-inside');
      }
    }
  }

  // -------------------------------------------------------------------------
  // Real Preview Frame Display, Zoom & Interactive Sprite Overlay Dragging
  // -------------------------------------------------------------------------
  function applyPreviewZoomAndOverlay() {
    const f = state.previewFrame;
    const wrap = el('skin-preview-frame-wrap');
    const empty = el('skin-preview-empty');
    const img = el('skin-preview-img');

    if (!f || !f.hasImage || !state.previewUrl || !f.width || !f.height) {
      wrap.hidden = true;
      empty.hidden = false;
      const dpi = f && f.dpi ? f.dpi : Math.round((window.devicePixelRatio || 1) * 96);
      el('skin-preview-readout').textContent = dpi + ' DPI (' + Math.round((dpi / 96) * 100) + '%)';
      return;
    }

    empty.hidden = true;
    wrap.hidden = false;

    const stage = el('skin-preview-stage');
    const maxW = Math.max(120, stage.clientWidth - 28);
    const maxH = Math.max(100, stage.clientHeight - 40);
    let dispW = f.width;
    let dispH = f.height;
    if (state.zoom === 'fit') {
      const s = Math.min(1, maxW / f.width, maxH / f.height);
      dispW = Math.max(1, Math.round(f.width * s));
      dispH = Math.max(1, Math.round(f.height * s));
    } else {
      const pct = Number(state.zoom) / 100;
      dispW = Math.max(1, Math.round(f.width * pct));
      dispH = Math.max(1, Math.round(f.height * pct));
    }
    img.style.width = dispW + 'px';
    img.style.height = dispH + 'px';

    const pctDpi = Math.round((f.dpi / 96) * 100);
    el('skin-preview-readout').textContent = f.width + '×' + f.height + ' px · ' + f.dpi + ' DPI (' + pctDpi + '%)';
    el('skin-preview-fallback-tag').hidden = !f.fallback;

    const overlay = el('skin-preview-overlay');
    overlay.hidden = !state.showGuides;
    if (!state.showGuides) return;

    const sx = dispW / f.width;
    const sy = dispH / f.height;

    const bodyBox = el('skin-guide-body');
    bodyBox.style.left = (f.body[0] * sx) + 'px';
    bodyBox.style.top = (f.body[1] * sy) + 'px';
    bodyBox.style.width = Math.max(0, (f.body[2] - f.body[0]) * sx) + 'px';
    bodyBox.style.height = Math.max(0, (f.body[3] - f.body[1]) * sy) + 'px';

    const spBox = el('skin-guide-sprite');
    const sameVariant = state.previewTheme === state.editVariant;
    const canDrag = !!(f.hasSprite && state.draft && !state.draft.readonly && sameVariant);
    if (f.hasSprite && !f.fallback) {
      const spTop = f.sprite[1] * sy;
      const spHeight = Math.max(12, (f.sprite[3] - f.sprite[1]) * sy);
      spBox.hidden = false;
      spBox.style.left = (f.sprite[0] * sx) + 'px';
      spBox.style.top = spTop + 'px';
      spBox.style.width = Math.max(12, (f.sprite[2] - f.sprite[0]) * sx) + 'px';
      spBox.style.height = spHeight + 'px';
      spBox.style.pointerEvents = canDrag ? 'auto' : 'none';
      spBox.classList.toggle('is-preview-only', !sameVariant && !state.draft.readonly);
      spBox.tabIndex = canDrag ? 0 : -1;
      const spec = effectiveSpec(state.previewTheme);
      const prefix = canDrag ? '拖拽立绘 ' : (!sameVariant ? '仅预览 ' : '立绘 ');
      el('skin-sprite-handle-label').textContent = prefix + spec.spOffset[0] + ', ' + spec.spOffset[1];
      updateSpriteLabelPlacement(spTop, spTop + spHeight, dispH);
    } else {
      spBox.hidden = true;
    }
  }

  function finishPreviewFrame(meta, pngBytes) {
    if (!state.draft || meta.draft !== state.draft.draftId) return;
    if (meta.revision < state.latestPreviewRev || meta.request < state.latestPreviewReq) {
      return;
    }
    el('skin-preview-updating').hidden = true;

    const newUrl = (meta.hasImage && pngBytes && pngBytes.length > 0)
      ? bytesToPngBlobUrl(pngBytes) : '';
    const img = el('skin-preview-img');
    const oldUrl = state.previewUrl;
    state.previewUrl = newUrl;
    state.previewFrame = meta;
    if (newUrl) {
      img.src = newUrl;
    } else {
      img.removeAttribute('src');
    }
    if (oldUrl) URL.revokeObjectURL(oldUrl);
    if (meta.fallback) {
      setStatus('warn', 'skin_preview_fallback');
    }
    applyPreviewZoomAndOverlay();
  }

  // Sprite overlay pointer drag + keyboard Arrow nudging
  (function initSpriteDrag() {
    const spBox = el('skin-guide-sprite');
    let startX = 0, startY = 0, origOx = 0, origOy = 0;
    let startLeft = 0, startTop = 0;

    spBox.addEventListener('pointerdown', (e) => {
      if (!state.draft || state.draft.readonly || state.previewTheme !== state.editVariant ||
          !state.previewFrame || !state.previewFrame.hasSprite) return;
      e.preventDefault();
      state.dragActive = true;
      spBox.classList.add('is-dragging');
      spBox.setPointerCapture(e.pointerId);
      const spec = effectiveSpec(state.editVariant);
      startX = e.clientX;
      startY = e.clientY;
      origOx = spec.spOffset[0];
      origOy = spec.spOffset[1];
      startLeft = parseFloat(spBox.style.left) || 0;
      startTop = parseFloat(spBox.style.top) || 0;
    });

    spBox.addEventListener('pointermove', (e) => {
      if (!state.dragActive || !state.previewFrame || !state.draft) return;
      const img = el('skin-preview-img');
      const rect = img.getBoundingClientRect();
      if (rect.width <= 0 || rect.height <= 0) return;
      const dxCss = e.clientX - startX;
      const dyCss = e.clientY - startY;
      const dpiScale = (state.previewFrame.dpi || 96) / 96;
      const dxDip = Math.round(((dxCss / rect.width) * state.previewFrame.width) / dpiScale);
      const dyDip = Math.round(((dyCss / rect.height) * state.previewFrame.height) / dpiScale);
      const nx = Math.max(-4096, Math.min(4096, origOx + dxDip));
      const ny = Math.max(-4096, Math.min(4096, origOy + dyDip));

      const nextTop = startTop + dyCss;
      spBox.style.left = (startLeft + dxCss) + 'px';
      spBox.style.top = nextTop + 'px';
      el('skin-sprite-handle-label').textContent = '拖拽立绘 ' + nx + ', ' + ny;
      updateSpriteLabelPlacement(nextTop, nextTop + spBox.offsetHeight, rect.height);
      setVariantField('spOffset', [nx, ny]);
      el('skin-sp-ox').value = nx;
      el('skin-sp-oy').value = ny;
      state.draft.revision += 1;
      state.dirty = true;
      el('skin-dirty-badge').hidden = false;
      requestPreview(false);
    });

    const endDrag = (e) => {
      if (!state.dragActive) return;
      state.dragActive = false;
      spBox.classList.remove('is-dragging');
      try { spBox.releasePointerCapture(e.pointerId); } catch (_) {}
      renderEditorControls();
      requestPreview(true);
    };
    spBox.addEventListener('pointerup', endDrag);
    spBox.addEventListener('pointercancel', endDrag);

    spBox.addEventListener('keydown', (e) => {
      if (!state.draft || state.draft.readonly || state.previewTheme !== state.editVariant) return;
      const step = e.shiftKey ? 10 : 1;
      const spec = effectiveSpec(state.editVariant);
      let [ox, oy] = spec.spOffset;
      if (e.key === 'ArrowLeft') ox -= step;
      else if (e.key === 'ArrowRight') ox += step;
      else if (e.key === 'ArrowUp') oy -= step;
      else if (e.key === 'ArrowDown') oy += step;
      else return;
      e.preventDefault();
      ox = Math.max(-4096, Math.min(4096, ox));
      oy = Math.max(-4096, Math.min(4096, oy));
      setVariantField('spOffset', [ox, oy]);
      markDraftEdited(true);
    });
  })();

  // Nine-slice cut line pointer drag
  (function initSliceDrag() {
    const handles = [
      ['skin-slice-line-l', 0, 'x', false],
      ['skin-slice-line-t', 1, 'y', false],
      ['skin-slice-line-r', 2, 'x', true],
      ['skin-slice-line-b', 3, 'y', true]
    ];
    for (const [id, idx, axis, fromEnd] of handles) {
      const h = el(id);
      let active = false;
      h.addEventListener('pointerdown', (e) => {
        if (!state.draft || state.draft.readonly) return;
        e.preventDefault();
        active = true;
        h.setPointerCapture(e.pointerId);
      });
      h.addEventListener('pointermove', (e) => {
        if (!active || !state.draft) return;
        const spec = effectiveSpec(state.editVariant);
        const asset = findAsset(spec.bgAsset);
        const rect = el('skin-slice-img').getBoundingClientRect();
        if (!asset || rect.width <= 0 || rect.height <= 0) return;

        const slice = spec.bgSlice.slice();
        if (axis === 'x') {
          const ratio = Math.max(0, Math.min(1, (e.clientX - rect.left) / rect.width));
          const px = Math.round(ratio * asset.w);
          if (!fromEnd) {
            slice[0] = Math.max(0, Math.min(asset.w - slice[2] - 1, px));
          } else {
            slice[2] = Math.max(0, Math.min(asset.w - slice[0] - 1, asset.w - px));
          }
        } else {
          const ratio = Math.max(0, Math.min(1, (e.clientY - rect.top) / rect.height));
          const px = Math.round(ratio * asset.h);
          if (!fromEnd) {
            slice[1] = Math.max(0, Math.min(asset.h - slice[3] - 1, px));
          } else {
            slice[3] = Math.max(0, Math.min(asset.h - slice[1] - 1, asset.h - px));
          }
        }
        setVariantField('bgSlice', slice);
        state.draft.revision += 1;
        state.dirty = true;
        renderEditorControls();
        requestPreview(false);
      });
      const finish = (e) => {
        if (!active) return;
        active = false;
        try { h.releasePointerCapture(e.pointerId); } catch (_) {}
        requestPreview(true);
      };
      h.addEventListener('pointerup', finish);
      h.addEventListener('pointercancel', finish);
    }
  })();

  // -------------------------------------------------------------------------
  // Wire UI Control Events
  // -------------------------------------------------------------------------
  buildMatrix('skin-anchor-matrix', (val) => {
    setVariantField('spAnchor', val);
    markDraftEdited(true);
  });
  buildMatrix('skin-pivot-matrix', (val) => {
    setVariantField('spPivot', val);
    markDraftEdited(true);
  });

  el('skin-btn-new').addEventListener('click', () => postSkin('skin.open', { new: '1' }));
  el('skin-empty-new').addEventListener('click', () => postSkin('skin.open', { new: '1' }));
  el('skin-btn-import').addEventListener('click', () => postSkin('skin.import', { source: 'picker', mode: 'new' }));
  el('skin-empty-import').addEventListener('click', () => postSkin('skin.import', { source: 'picker', mode: 'new' }));
  el('skin-btn-clear').addEventListener('click', () => postSkin('skin.clear', {}));
  el('skin-btn-refresh').addEventListener('click', () => requestCatalog(state.catalog.page));
  el('skin-page-prev').addEventListener('click', () => requestCatalog(Math.max(1, state.catalog.page - 1)));
  el('skin-page-next').addEventListener('click', () => requestCatalog(Math.min(state.catalog.totalPages, state.catalog.page + 1)));

  el('skin-btn-back').addEventListener('click', () => {
    if (state.draft) {
      postSkin('skin.discard', { draft: state.draft.draftId, revision: state.draft.revision });
    }
    state.draft = null;
    state.dirty = false;
    clearAssetUrls();
    clearPreviewUrl();
    showCatalogView();
    requestCatalog(state.catalog.page);
  });

  el('skin-btn-copy-shared').addEventListener('click', () => {
    if (!state.draft) return;
    postSkin('skin.open', { id: state.draft.sourceId || state.draft.skinId, copy: '1' });
  });

  el('skin-btn-import-more').addEventListener('click', () => {
    if (!state.draft) return;
    postSkin('skin.import', {
      source: 'picker',
      mode: 'add',
      variant: state.editVariant,
      draft: state.draft.draftId,
      revision: state.draft.revision
    });
  });

  el('skin-var-light').addEventListener('click', () => {
    state.editVariant = 'light';
    state.previewTheme = 'light';
    syncPreviewThemeButtons();
    renderEditorControls();
    requestPreview(true);
  });
  el('skin-var-dark').addEventListener('click', () => {
    state.editVariant = 'dark';
    state.previewTheme = 'dark';
    syncPreviewThemeButtons();
    renderEditorControls();
    requestPreview(true);
  });

  el('skin-prev-light').addEventListener('click', () => {
    state.previewTheme = 'light';
    syncPreviewThemeButtons();
    applyPreviewZoomAndOverlay();
    requestPreview(true);
  });
  el('skin-prev-dark').addEventListener('click', () => {
    state.previewTheme = 'dark';
    syncPreviewThemeButtons();
    applyPreviewZoomAndOverlay();
    requestPreview(true);
  });

  document.querySelectorAll('[data-zoom]').forEach((btn) => {
    btn.addEventListener('click', () => {
      state.zoom = btn.dataset.zoom;
      document.querySelectorAll('[data-zoom]').forEach((b) => {
        b.setAttribute('aria-pressed', b === btn ? 'true' : 'false');
      });
      applyPreviewZoomAndOverlay();
    });
  });
  el('skin-toggle-guides').addEventListener('change', (e) => {
    state.showGuides = !!e.target.checked;
    applyPreviewZoomAndOverlay();
  });

  el('skin-input-name').addEventListener('input', (e) => {
    if (!state.draft || state.draft.readonly) return;
    state.draft.name = e.target.value;
    state.draft.revision += 1;
    state.dirty = true;
    el('skin-dirty-badge').hidden = false;
    el('skin-editor-title').textContent = (state.draft.isNew ? '新建皮肤：' : '编辑皮肤：') + (state.draft.name || state.draft.skinId);
    syncEditorInteractivity();
  });
  el('skin-input-author').addEventListener('input', (e) => {
    if (!state.draft || state.draft.readonly) return;
    state.draft.author = e.target.value;
    state.draft.revision += 1;
    state.dirty = true;
    el('skin-dirty-badge').hidden = false;
    syncEditorInteractivity();
  });

  el('skin-bg-pick').addEventListener('click', () => {
    if (!state.draft) return;
    postSkin('skin.import', {
      source: 'picker',
      mode: 'background',
      variant: state.editVariant,
      draft: state.draft.draftId,
      revision: state.draft.revision
    });
  });
  el('skin-bg-clear').addEventListener('click', () => {
    setVariantField('bgAsset', '');
    markDraftEdited(true);
  });
  el('skin-sp-pick').addEventListener('click', () => {
    if (!state.draft) return;
    postSkin('skin.import', {
      source: 'picker',
      mode: 'sprite',
      variant: state.editVariant,
      draft: state.draft.draftId,
      revision: state.draft.revision
    });
  });
  el('skin-sp-clear').addEventListener('click', () => {
    setVariantField('spAsset', '');
    markDraftEdited(true);
  });

  document.querySelectorAll('input[name="skin-bg-mode"]').forEach((r) => {
    r.addEventListener('change', () => {
      if (!r.checked) return;
      setVariantField('bgMode', r.value);
      markDraftEdited(true);
    });
  });

  const bindQuadInputs = (ids, fieldKey, minV, maxV) => {
    ids.forEach((id, idx) => {
      el(id).addEventListener('input', () => {
        const spec = effectiveSpec(state.editVariant);
        const arr = spec[fieldKey].slice();
        const n = parseInt(el(id).value, 10);
        if (Number.isNaN(n)) return;
        arr[idx] = Math.max(minV, Math.min(maxV, n));
        setVariantField(fieldKey, arr);
        if (fieldKey === 'bgSlice') {
          const nextSpec = effectiveSpec(state.editVariant);
          updateSliceLines(nextSpec);
          if (!validateSliceInputs(nextSpec)) return;
        }
        markDraftEdited(false);
      });
    });
  };
  bindQuadInputs(['skin-slice-l', 'skin-slice-t', 'skin-slice-r', 'skin-slice-b'], 'bgSlice', 0, 4096);
  bindQuadInputs(['skin-pad-l', 'skin-pad-t', 'skin-pad-r', 'skin-pad-b'], 'bgPad', 0, 256);

  ['skin-sp-ox', 'skin-sp-oy'].forEach((id, idx) => {
    el(id).addEventListener('input', () => {
      const n = parseInt(el(id).value, 10);
      if (Number.isNaN(n)) return;
      const spec = effectiveSpec(state.editVariant);
      const off = spec.spOffset.slice();
      off[idx] = Math.max(-4096, Math.min(4096, n));
      setVariantField('spOffset', off);
      markDraftEdited(false);
    });
  });
  el('skin-sp-offset-reset').addEventListener('click', () => {
    setVariantField('spOffset', [0, 0]);
    markDraftEdited(true);
  });

  const onScaleChange = (raw) => {
    const v = parseFloat(raw);
    if (!Number.isFinite(v)) return;
    const clamped = Math.max(0.05, Math.min(4.0, Math.round(v * 100) / 100));
    setVariantField('spScale', String(clamped));
    el('skin-sp-scale-range').value = clamped;
    el('skin-sp-scale').value = clamped;
    markDraftEdited(false);
  };
  el('skin-sp-scale-range').addEventListener('input', (e) => onScaleChange(e.target.value));
  el('skin-sp-scale').addEventListener('input', (e) => onScaleChange(e.target.value));
  el('skin-sp-scale-reset').addEventListener('click', () => onScaleChange('1'));

  document.querySelectorAll('input[name="skin-sp-z"]').forEach((r) => {
    r.addEventListener('change', () => {
      if (!r.checked) return;
      setVariantField('spZ', r.value);
      markDraftEdited(true);
    });
  });

  // Dark inheritance reset buttons
  el('skin-bg-reset-inherit').addEventListener('click', () => {
    if (!state.draft) return;
    delete state.draft.dark.bgAsset;
    markDraftEdited(true);
  });
  el('skin-sp-reset-inherit').addEventListener('click', () => {
    if (!state.draft) return;
    delete state.draft.dark.spAsset;
    markDraftEdited(true);
  });
  document.querySelectorAll('[data-reset-dark]').forEach((btn) => {
    btn.addEventListener('click', () => {
      if (!state.draft) return;
      const map = {
        bg_mode: 'bgMode', bg_slice: 'bgSlice', bg_pad: 'bgPad',
        sp_anchor: 'spAnchor', sp_pivot: 'spPivot', sp_offset: 'spOffset',
        sp_scale: 'spScale', sp_z: 'spZ'
      };
      delete state.draft.dark[map[btn.dataset.resetDark]];
      markDraftEdited(true);
    });
  });

  // Editor footer actions
  el('skin-btn-discard').addEventListener('click', () => {
    if (!state.draft) return;
    postSkin('skin.discard', { draft: state.draft.draftId, revision: state.draft.revision });
    state.draft = null;
    state.dirty = false;
    clearAssetUrls();
    clearPreviewUrl();
    showCatalogView();
    requestCatalog(state.catalog.page);
  });
  el('skin-btn-save').addEventListener('click', () => {
    if (!state.draft || state.draft.readonly) return;
    if (!validateSliceInputs(effectiveSpec('light')) || !validateSliceInputs(effectiveSpec('dark'))) {
      setStatus('error', 'skin_slice_invalid');
      return;
    }
    postSkin('skin.save', buildDraftWireFields());
  });
  el('skin-btn-apply-only').addEventListener('click', () => {
    if (!state.draft || state.draft.isNew) return;
    postSkin('skin.apply', {
      id: state.draft.skinId,
      save: '0',
      draft: state.draft.draftId,
      revision: state.draft.revision
    });
  });
  el('skin-btn-save-apply').addEventListener('click', () => {
    if (!state.draft || state.draft.readonly) return;
    if (!validateSliceInputs(effectiveSpec('light')) || !validateSliceInputs(effectiveSpec('dark'))) {
      setStatus('error', 'skin_slice_invalid');
      return;
    }
    postSkin('skin.apply', Object.assign({ save: '1' }, buildDraftWireFields()));
  });

  window.addEventListener('resize', () => {
    if (state.view === 'editor') applyPreviewZoomAndOverlay();
  });

  // -------------------------------------------------------------------------
  // Host -> Page Message Handler
  // -------------------------------------------------------------------------
  function handleHostMessage(rawData) {
    const { verb, values } = decodeMsg(rawData);
    if (!verb.startsWith('skin.')) return;

    if (verb === 'skin.status') {
      setBusy(values.level === 'busy');
      setStatus(values.level, values.code);
      return;
    }

    if (verb === 'skin.catalog') {
      clearCatalogThumbUrls();
      const count = parseInt(values.count || '0', 10) || 0;
      const items = [];
      for (let i = 0; i < count; i++) {
        items.push({
          id: values['id.' + i] || '',
          name: values['name.' + i] || '',
          author: values['author.' + i] || '',
          root: values['root.' + i] || 'user',
          active: values['active.' + i] === '1',
          shared: values['shared.' + i] === '1',
          editable: values['editable.' + i] === '1',
          valid: values['valid.' + i] === '1',
          state: values['state.' + i] || 'ready',
          rev: values['rev.' + i] || '0',
          appliedRev: values['applied_rev.' + i] || '0',
          needsApply: values['needs_apply.' + i] === '1',
          diag: values['diag.' + i] || ''
        });
      }
      state.catalog = {
        total: parseInt(values.total || '0', 10) || 0,
        page: parseInt(values.page || '1', 10) || 1,
        pageSize: parseInt(values.page_size || '24', 10) || 24,
        totalPages: parseInt(values.total_pages || '1', 10) || 1,
        activeId: values.active || '',
        items: items
      };
      renderCatalog();
      if (!state.busy) {
        setStatus('', items.length > 0 ? ('已加载 ' + state.catalog.total + ' 套皮肤') : '');
      }
      return;
    }

    if (verb === 'skin.draft') {
      const sameDraft = state.draft && state.draft.draftId === values.draft;
      const assets = [];
      const ac = parseInt(values.asset_count || '0', 10) || 0;
      for (let i = 0; i < ac; i++) {
        assets.push({
          id: values['asset_id.' + i] || '',
          label: values['asset_label.' + i] || '',
          w: parseInt(values['asset_w.' + i] || '0', 10) || 0,
          h: parseInt(values['asset_h.' + i] || '0', 10) || 0
        });
      }

      if (sameDraft) {
        // Merge imported assets into the existing JS draft without clobbering
        // unsaved name, author, or geometry edits, and preserve dirty state.
        const prev = state.draft;
        prev.assets = assets;
        prev.fromSsf = prev.fromSsf || (values.from_ssf === '1');
        prev.revision = Math.max(prev.revision + 1, parseInt(values.revision || '1', 10) || 1);
        const impMode = values.imported_mode || '';
        const impVar = values.imported_variant || 'light';
        const impAsset = values.imported_asset || '';
        if (impAsset) {
          if (impMode === 'background') {
            if (impVar === 'dark') prev.dark.bgAsset = impAsset;
            else prev.light.bgAsset = impAsset;
          } else if (impMode === 'sprite') {
            if (impVar === 'dark') prev.dark.spAsset = impAsset;
            else prev.light.spAsset = impAsset;
          }
        }
        state.dirty = true;
      } else {
        clearAssetUrls();
        clearPreviewUrl();
        state.previewFrame = null;
        state.latestPreviewReq = 0;
        state.latestPreviewRev = 0;
        state.chunkBuffers.clear();
        state.editVariant = 'light';
        state.previewTheme = 'light';
        el('skin-prev-light').setAttribute('aria-pressed', 'true');
        el('skin-prev-dark').setAttribute('aria-pressed', 'false');

        const num = (k, def) => {
          const v = parseInt(values[k], 10);
          return Number.isNaN(v) ? def : v;
        };
        const dark = {};
        if ('d_bg_asset' in values) dark.bgAsset = values.d_bg_asset;
        if ('d_bg_mode' in values) dark.bgMode = values.d_bg_mode;
        if ('d_bg_sl' in values) dark.bgSlice = [num('d_bg_sl', 0), num('d_bg_st', 0), num('d_bg_sr', 0), num('d_bg_sb', 0)];
        if ('d_bg_pl' in values) dark.bgPad = [num('d_bg_pl', 0), num('d_bg_pt', 0), num('d_bg_pr', 0), num('d_bg_pb', 0)];
        if ('d_sp_asset' in values) dark.spAsset = values.d_sp_asset;
        if ('d_sp_anchor' in values) dark.spAnchor = values.d_sp_anchor;
        if ('d_sp_pivot' in values) dark.spPivot = values.d_sp_pivot;
        if ('d_sp_ox' in values) dark.spOffset = [num('d_sp_ox', 0), num('d_sp_oy', 0)];
        if ('d_sp_scale' in values) dark.spScale = values.d_sp_scale;
        if ('d_sp_z' in values) dark.spZ = values.d_sp_z;

        state.draft = {
          draftId: values.draft || '',
          skinId: values.skin_id || '',
          sourceId: values.source_id || '',
          root: values.root || 'user',
          readonly: values.readonly === '1',
          isNew: values.is_new === '1',
          fromSsf: values.from_ssf === '1',
          copied: values.copied === '1',
          active: values.active === '1',
          revision: parseInt(values.revision || '1', 10) || 1,
          savedRevision: values.saved_revision || '0',
          appliedRevision: values.applied_revision || '0',
          needsApply: values.needs_apply === '1',
          name: values.name || '',
          author: values.author || '',
          light: {
            bgAsset: values.l_bg_asset || '',
            bgMode: values.l_bg_mode || 'stretch',
            bgSlice: [num('l_bg_sl', 0), num('l_bg_st', 0), num('l_bg_sr', 0), num('l_bg_sb', 0)],
            bgPad: [num('l_bg_pl', 0), num('l_bg_pt', 0), num('l_bg_pr', 0), num('l_bg_pb', 0)],
            spAsset: values.l_sp_asset || '',
            spAnchor: values.l_sp_anchor || 'top_right',
            spPivot: values.l_sp_pivot || 'bottom_left',
            spOffset: [num('l_sp_ox', 0), num('l_sp_oy', 0)],
            spScale: values.l_sp_scale || '1',
            spZ: values.l_sp_z || 'behind_text'
          },
          dark: dark,
          assets: assets
        };
        state.dirty = state.draft.isNew || values.dirty === '1';
      }
      if (!state.busy) {
        const curStatus = el('skin-status').textContent;
        if (curStatus === SKIN_TEXT.busy_skin_list || curStatus === SKIN_TEXT.busy_skin_open) {
          setStatus('', state.dirty ? '未保存修改' : '');
        }
      }
      showEditorView();
      renderEditorControls();
      requestPreview(true);
      return;
    }

    if (verb === 'skin.thumbnail') {
      if (!values.png) return;
      let bytes;
      try {
        bytes = base64UrlToBytes(values.png);
      } catch (_) {
        return;
      }
      const url = bytesToPngBlobUrl(bytes);
      if (values.kind === 'catalog') {
        const old = state.catalogThumbUrls.get(values.id);
        state.catalogThumbUrls.set(values.id, url);
        if (old) URL.revokeObjectURL(old);
        const card = document.querySelector('#skin-grid .skin-card[data-skin-id="' + CSS.escape(values.id) + '"]');
        if (card) {
          const thumb = card.querySelector('.skin-card-thumb');
          if (thumb) {
            thumb.textContent = '';
            const img = document.createElement('img');
            img.src = url;
            img.alt = values.id + ' 缩略图';
            thumb.appendChild(img);
          }
        }
      } else if (values.kind === 'asset' && state.draft && values.draft === state.draft.draftId) {
        const old = state.assetUrls.get(values.id);
        state.assetUrls.set(values.id, url);
        if (old) URL.revokeObjectURL(old);
        renderEditorControls();
      } else {
        URL.revokeObjectURL(url);
      }
      return;
    }

    if (verb === 'skin.frame') {
      const meta = {
        request: parseInt(values.request || '0', 10) || 0,
        draft: values.draft || '',
        revision: parseInt(values.revision || '0', 10) || 0,
        frameId: values.frame_id || '',
        hasImage: values.has_image === '1',
        skinApplied: values.skin_applied === '1',
        fallback: values.fallback === '1',
        width: parseInt(values.width || '0', 10) || 0,
        height: parseInt(values.height || '0', 10) || 0,
        dpi: parseInt(values.dpi || '96', 10) || 96,
        body: [
          parseInt(values.body_l || '0', 10) || 0,
          parseInt(values.body_t || '0', 10) || 0,
          parseInt(values.body_r || '0', 10) || 0,
          parseInt(values.body_b || '0', 10) || 0
        ],
        hasSprite: values.has_sprite === '1',
        sprite: [
          parseInt(values.sp_l || '0', 10) || 0,
          parseInt(values.sp_t || '0', 10) || 0,
          parseInt(values.sp_r || '0', 10) || 0,
          parseInt(values.sp_b || '0', 10) || 0
        ],
        byteLength: parseInt(values.byte_length || '0', 10) || 0,
        chunked: values.chunked === '1',
        partCount: parseInt(values.part_count || '0', 10) || 0
      };

      if (!meta.chunked) {
        const bytes = meta.hasImage && values.png ? base64UrlToBytes(values.png) : new Uint8Array(0);
        finishPreviewFrame(meta, bytes);
      } else {
        // Evict expired chunk buffers
        state.chunkBuffers.clear();
        state.chunkBuffers.set(meta.frameId, {
          meta: meta,
          parts: new Array(meta.partCount),
          received: 0
        });
      }
      return;
    }

    if (verb === 'skin.frame_part') {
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

    if (verb === 'skin.result') {
      setBusy(false);
      if (values.code === 'skin_import_cancelled') {
        return;
      }
      const level = values.level || (values.ok === '1' ? 'ok' : 'error');
      let msg = SKIN_TEXT[values.code] || values.code;
      if (values.code === 'skin_rollback_required' && values.backup_name) {
        msg += '（备份文件：' + values.backup_name + '）';
      }
      setStatus(level, msg);

      if (values.op === 'save' && values.ok === '1' && state.draft) {
        state.draft.isNew = false;
        state.draft.copied = false;
        if (values.skin_id) state.draft.skinId = values.skin_id;
        if (values.saved_revision) state.draft.savedRevision = values.saved_revision;
        if (values.applied_revision !== undefined) state.draft.appliedRevision = values.applied_revision;
        if (values.needs_apply !== undefined) {
          state.draft.needsApply = values.needs_apply === '1';
        } else if (state.draft.active) {
          state.draft.needsApply = state.draft.savedRevision !== state.draft.appliedRevision;
        }
        if (values.revision !== undefined && values.revision === String(state.draft.revision)) {
          state.dirty = false;
        }
        renderEditorControls();
      } else if (values.op === 'apply' && values.ok === '1') {
        if (state.draft) {
          state.draft.isNew = false;
          state.draft.active = true;
          if (values.needs_apply !== undefined) {
            state.draft.needsApply = values.needs_apply === '1';
          } else {
            state.draft.needsApply = false;
          }
          if (values.skin_id) state.draft.skinId = values.skin_id;
          if (values.saved_revision) state.draft.savedRevision = values.saved_revision;
          if (values.applied_revision !== undefined) state.draft.appliedRevision = values.applied_revision;
          if (values.revision === undefined || values.revision === String(state.draft.revision)) {
            state.dirty = false;
          }
          renderEditorControls();
        }
        if (state.view === 'catalog') {
          requestCatalog(state.catalog.page);
        }
      } else if (values.op === 'clear' && values.ok === '1' && state.view === 'catalog') {
        requestCatalog(state.catalog.page);
      }
    }
  }

  if (window.chrome && window.chrome.webview) {
    window.chrome.webview.addEventListener('message', (event) => {
      handleHostMessage(event.data);
    });
  }
})();
