// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SettingsDropTarget.h"

#include <shellapi.h>

#include <vector>

namespace hare {

namespace {

bool AllowsCopyEffect(const DWORD* effect) {
  return effect != nullptr && ((*effect & DROPEFFECT_COPY) != 0u);
}

}  // namespace

SettingsDropTarget::SettingsDropTarget(SettingsDropCallbacks callbacks)
    : callbacks_(std::move(callbacks)) {}

bool SettingsDropTarget::ExtractSingleExistingFile(
    IDataObject* data_obj,
    std::filesystem::path* out_path) {
  if (out_path)
    out_path->clear();
  if (!data_obj)
    return false;

  FORMATETC fmt = {};
  fmt.cfFormat = CF_HDROP;
  fmt.ptd = nullptr;
  fmt.dwAspect = DVASPECT_CONTENT;
  fmt.lindex = -1;
  fmt.tymed = TYMED_HGLOBAL;

  STGMEDIUM stg = {};
  if (FAILED(data_obj->GetData(&fmt, &stg)))
    return false;

  bool valid = false;
  std::filesystem::path candidate;
  if (stg.tymed == TYMED_HGLOBAL && stg.hGlobal != nullptr) {
    HDROP hdrop = static_cast<HDROP>(::GlobalLock(stg.hGlobal));
    if (hdrop) {
      const UINT count = ::DragQueryFileW(hdrop, 0xFFFFFFFFu, nullptr, 0);
      if (count == 1u) {
        const UINT len = ::DragQueryFileW(hdrop, 0u, nullptr, 0);
        if (len > 0u) {
          std::vector<wchar_t> buf(static_cast<size_t>(len) + 1u, L'\0');
          const UINT copied = ::DragQueryFileW(hdrop, 0u, buf.data(), len + 1u);
          if (copied == len) {
            const DWORD attrs = ::GetFileAttributesW(buf.data());
            if (attrs != INVALID_FILE_ATTRIBUTES &&
                (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u) {
              candidate.assign(buf.data(), buf.data() + copied);
              valid = true;
            }
          }
        }
      }
      ::GlobalUnlock(stg.hGlobal);
    }
  }
  ::ReleaseStgMedium(&stg);

  if (valid && out_path) {
    *out_path = std::move(candidate);
  }
  return valid;
}

HRESULT STDMETHODCALLTYPE SettingsDropTarget::QueryInterface(REFIID riid,
                                                             void** ppv) {
  if (!ppv)
    return E_POINTER;
  if (riid == IID_IUnknown || riid == IID_IDropTarget) {
    *ppv = static_cast<IDropTarget*>(this);
    AddRef();
    return S_OK;
  }
  *ppv = nullptr;
  return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE SettingsDropTarget::AddRef() {
  return static_cast<ULONG>(ref_count_.fetch_add(1) + 1);
}

ULONG STDMETHODCALLTYPE SettingsDropTarget::Release() {
  const ULONG next = static_cast<ULONG>(ref_count_.fetch_sub(1) - 1);
  if (next == 0)
    delete this;
  return next;
}

HRESULT STDMETHODCALLTYPE SettingsDropTarget::DragEnter(IDataObject* data_obj,
                                                        DWORD /*key_state*/,
                                                        POINTL /*pt*/,
                                                        DWORD* effect) {
  const bool eligible =
      !callbacks_.is_drop_eligible || callbacks_.is_drop_eligible();
  const bool copy_allowed = AllowsCopyEffect(effect);
  std::filesystem::path candidate;
  payload_valid_ = ExtractSingleExistingFile(data_obj, &candidate);
  payload_path_ = payload_valid_ ? std::move(candidate) : std::filesystem::path{};
  const bool accept = eligible && copy_allowed && payload_valid_;
  if (effect) {
    *effect = accept ? DROPEFFECT_COPY : DROPEFFECT_NONE;
  }
  if (accept != hover_active_) {
    hover_active_ = accept;
    NotifyDragState(hover_active_,
                    hover_active_ ? payload_path_ : std::filesystem::path{});
  } else if (hover_active_) {
    NotifyDragState(true, payload_path_);
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE SettingsDropTarget::DragOver(DWORD /*key_state*/,
                                                       POINTL /*pt*/,
                                                       DWORD* effect) {
  const bool eligible =
      !callbacks_.is_drop_eligible || callbacks_.is_drop_eligible();
  const bool copy_allowed = AllowsCopyEffect(effect);
  const bool accept = eligible && copy_allowed && payload_valid_;
  if (effect) {
    *effect = accept ? DROPEFFECT_COPY : DROPEFFECT_NONE;
  }
  if (accept != hover_active_) {
    hover_active_ = accept;
    NotifyDragState(hover_active_,
                    hover_active_ ? payload_path_ : std::filesystem::path{});
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE SettingsDropTarget::DragLeave() {
  const bool was_active = hover_active_;
  payload_valid_ = false;
  hover_active_ = false;
  payload_path_.clear();
  if (was_active) {
    NotifyDragState(false, {});
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE SettingsDropTarget::Drop(IDataObject* data_obj,
                                                   DWORD /*key_state*/,
                                                   POINTL /*pt*/,
                                                   DWORD* effect) {
  const bool eligible =
      !callbacks_.is_drop_eligible || callbacks_.is_drop_eligible();
  const bool copy_allowed = AllowsCopyEffect(effect);
  std::filesystem::path dropped;
  const bool valid =
      eligible && copy_allowed && ExtractSingleExistingFile(data_obj, &dropped);
  const bool was_active = hover_active_;
  payload_valid_ = false;
  hover_active_ = false;
  payload_path_.clear();
  if (was_active) {
    NotifyDragState(false, {});
  }
  if (!valid) {
    if (effect)
      *effect = DROPEFFECT_NONE;
    return S_OK;
  }
  if (effect)
    *effect = DROPEFFECT_COPY;
  if (callbacks_.on_file_dropped) {
    callbacks_.on_file_dropped(dropped);
  }
  return S_OK;
}

void SettingsDropTarget::NotifyDragState(bool active,
                                         const std::filesystem::path& path) {
  if (callbacks_.on_drag_state_changed) {
    callbacks_.on_drag_state_changed(active, path);
  }
}

}  // namespace hare
