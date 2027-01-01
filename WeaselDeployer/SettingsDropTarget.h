// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <windows.h>
#include <ole2.h>

#include <atomic>
#include <filesystem>
#include <functional>

namespace hare {

struct SettingsDropCallbacks {
  // Optional gate evaluated in DragEnter/DragOver/Drop. Returning false rejects
  // drops with DROPEFFECT_NONE and clears any hover state.
  std::function<bool()> is_drop_eligible;
  // Called with (true, file_path) while hovering a valid single existing file,
  // or (false, {}) on DragLeave, Drop completion, or invalid payload hover.
  std::function<void(bool active, const std::filesystem::path& preview_path)>
      on_drag_state_changed;
  std::function<void(const std::filesystem::path& dropped_path)>
      on_file_dropped;
};

// Pure Win32/OLE IDropTarget accepting a single existing regular filesystem
// file via CF_HDROP. Rejects directories and multi-file drops with
// DROPEFFECT_NONE.
class SettingsDropTarget final : public IDropTarget {
 public:
  explicit SettingsDropTarget(SettingsDropCallbacks callbacks = {});

  // Validates whether data_obj carries exactly one existing non-directory file
  // via CF_HDROP.
  static bool ExtractSingleExistingFile(IDataObject* data_obj,
                                        std::filesystem::path* out_path);

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override;
  ULONG STDMETHODCALLTYPE AddRef() override;
  ULONG STDMETHODCALLTYPE Release() override;

  HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data_obj,
                                      DWORD key_state,
                                      POINTL pt,
                                      DWORD* effect) override;
  HRESULT STDMETHODCALLTYPE DragOver(DWORD key_state,
                                     POINTL pt,
                                     DWORD* effect) override;
  HRESULT STDMETHODCALLTYPE DragLeave() override;
  HRESULT STDMETHODCALLTYPE Drop(IDataObject* data_obj,
                                 DWORD key_state,
                                 POINTL pt,
                                 DWORD* effect) override;

 private:
  ~SettingsDropTarget() = default;

  void NotifyDragState(bool active, const std::filesystem::path& path);

  SettingsDropCallbacks callbacks_;
  std::atomic<LONG> ref_count_{1};
  bool payload_valid_ = false;
  bool hover_active_ = false;
  std::filesystem::path payload_path_;
};

}  // namespace hare
