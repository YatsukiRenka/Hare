// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "SkinsSettingsController.h"

#include "SettingsDeployment.h"
#include "SkinStore.h"
#include "../RimeWithWeasel/SkinConfig.h"

#include <WeaselUI.h>
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cwctype>
#include <limits>
#include <utility>

namespace hare {

namespace {

constexpr const char* kSkinsOwner = "skins";

ConfigTarget WeaselConfigTarget() {
  return ConfigTarget{ConfigTargetKind::kWeasel, ""};
}

bool IsSsfExtension(const std::filesystem::path& path) {
  std::wstring ext = path.extension().wstring();
  for (wchar_t& ch : ext) {
    ch = static_cast<wchar_t>(std::towlower(ch));
  }
  return ext == L".ssf";
}

std::string SkinDeployCode(weasel::SkinDeployStatus status, bool is_clear) {
  const wchar_t* level = nullptr;
  const wchar_t* code = MapSkinDeployStatusCode(status, is_clear, &level);
  std::string out;
  if (code) {
    for (const wchar_t* p = code; *p; ++p) {
      out.push_back(static_cast<char>(*p));
    }
  }
  return out;
}

std::wstring SkinIdToWide(const std::string& id) {
  std::wstring out;
  out.reserve(id.size());
  for (char ch : id) {
    out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::wstring FilenameStemDisplay(const std::filesystem::path& path) {
  std::wstring stem = path.stem().wstring();
  if (stem.empty())
    return L"Imported Skin";
  if (stem.size() > weasel::kSkinMetadataMaxChars)
    stem.resize(weasel::kSkinMetadataMaxChars);
  return stem;
}

const weasel::SkinDraftAsset* FindAssetById(const weasel::SkinDraft& draft,
                                            const std::string& asset_id) {
  if (asset_id.empty())
    return nullptr;
  for (const auto& a : draft.assets) {
    if (a.asset_id == asset_id)
      return &a;
  }
  return nullptr;
}

const weasel::SkinDraftAsset* FindAssetByFilename(
    const weasel::SkinDraft& draft,
    const std::wstring& filename) {
  if (filename.empty())
    return nullptr;
  for (const auto& a : draft.assets) {
    if (a.filename == filename)
      return &a;
  }
  return nullptr;
}

bool SkinLayoutEqualExcludingRows(const weasel::SkinLayoutOverrides& a,
                                  const weasel::SkinLayoutOverrides& b) {
  weasel::SkinLayoutOverrides la = a;
  weasel::SkinLayoutOverrides lb = b;
  la.rows = weasel::SkinRowLayout{};
  lb.rows = weasel::SkinRowLayout{};
  return la == lb;
}

bool SkinColorsEqual(const weasel::SkinColorOverrides& a,
                     const weasel::SkinColorOverrides& b) {
  return a == b;
}

std::string MakeUniqueDraftAssetId(const weasel::SkinDraft& draft) {
  size_t next = draft.assets.size() + 1u;
  for (;;) {
    std::string candidate = "a" + std::to_string(next);
    if (!FindAssetById(draft, candidate))
      return candidate;
    ++next;
  }
}

weasel::UIStyle MakeDefaultBaseStyle(bool dark_mode) {
  weasel::UIStyle style;
  style.font_face = L"Segoe UI, Microsoft YaHei UI";
  style.label_font_face = L"Segoe UI, Microsoft YaHei UI";
  style.comment_font_face = L"Segoe UI, Microsoft YaHei UI";
  style.font_point = 16;
  style.label_font_point = 13;
  style.comment_font_point = 13;
  style.layout_type = weasel::UIStyle::LAYOUT_HORIZONTAL;
  style.align_type = weasel::UIStyle::ALIGN_CENTER;
  style.border = 1;
  style.margin_x = 12;
  style.margin_y = 10;
  style.spacing = 10;
  style.candidate_spacing = 10;
  style.hilite_spacing = 4;
  style.hilite_padding_x = 8;
  style.hilite_padding_y = 4;
  style.round_corner = 6;
  style.round_corner_ex = 8;
  style.shadow_radius = 4;
  style.shadow_offset_x = 0;
  style.shadow_offset_y = 2;
  style.label_text_format = L"%s.";
  style.client_caps |= weasel::INLINE_PREEDIT_CAPABLE;
  if (dark_mode) {
    style.back_color = 0xFF282123;
    style.border_color = 0xFF5C4A4F;
    style.text_color = 0xFFEEE4E8;
    style.hilited_text_color = 0xFFEEE4E8;
    style.hilited_back_color = 0xFF452B33;
    style.candidate_text_color = 0xFFEEE4E8;
    style.label_text_color = 0xFFAF9DA2;
    style.comment_text_color = 0xFFAF9DA2;
    style.hilited_candidate_back_color = 0xFFE8A2B9;
    style.hilited_candidate_text_color = 0xFF3A1A24;
    style.hilited_label_text_color = 0xFF3A1A24;
    style.hilited_comment_text_color = 0xFF3A1A24;
    style.shadow_color = 0x66000000;
  } else {
    style.back_color = 0xFFFFFFFF;
    style.border_color = 0xFFE3D9DC;
    style.text_color = 0xFF1F1B1C;
    style.hilited_text_color = 0xFF1F1B1C;
    style.hilited_back_color = 0xFFF6E7EC;
    style.candidate_text_color = 0xFF1F1B1C;
    style.label_text_color = 0xFF665B5F;
    style.comment_text_color = 0xFF665B5F;
    style.hilited_candidate_back_color = 0xFFA84E6B;
    style.hilited_candidate_text_color = 0xFFFFFFFF;
    style.hilited_label_text_color = 0xFFE8DDF7;
    style.hilited_comment_text_color = 0xFFE8DDF7;
    style.shadow_color = 0x24000000;
  }
  return style;
}

class DiskSkinAssetProvider final : public weasel::ISkinAssetProvider {
 public:
  DiskSkinAssetProvider(std::filesystem::path user_dir,
                        std::filesystem::path shared_dir)
      : user_dir_(std::move(user_dir)), shared_dir_(std::move(shared_dir)) {}

  bool LoadAssetBytes(const weasel::SkinAssetRef& asset,
                      std::vector<uint8_t>* out_bytes,
                      std::string* error_detail) override {
    if (!out_bytes)
      return false;
    out_bytes->clear();
    const std::filesystem::path& root =
        (asset.root == weasel::SkinRootKind::Shared) ? shared_dir_ : user_dir_;
    if (root.empty())
      return false;
    weasel::SafeFileMetadata meta;
    std::string raw;
    if (!weasel::ReadSafeSkinFile(root, asset.skin_id, asset.filename,
                                  weasel::kSkinImageMaxFileBytes, &meta, &raw,
                                  error_detail)) {
      return false;
    }
    out_bytes->assign(raw.begin(), raw.end());
    return !out_bytes->empty();
  }

 private:
  std::filesystem::path user_dir_;
  std::filesystem::path shared_dir_;
};

std::string MakeLocalDraftId() {
  static std::atomic<uint64_t> counter{1};
  return "draft-" + std::to_string(counter.fetch_add(1));
}

bool ValidateSliceForVariant(const weasel::SkinDraft& draft,
                             const weasel::SkinVariantSpec& spec,
                             std::string* out_code,
                             std::string* out_detail) {
  if (spec.background_image.empty() ||
      spec.background_mode != weasel::SkinBgMode::NineSlice) {
    return true;
  }
  const auto* bg = FindAssetByFilename(draft, spec.background_image);
  if (!bg || bg->width == 0 || bg->height == 0)
    return true;
  const int64_t lr = static_cast<int64_t>(spec.background_slice.left) +
                     spec.background_slice.right;
  const int64_t tb = static_cast<int64_t>(spec.background_slice.top) +
                     spec.background_slice.bottom;
  if (lr >= static_cast<int64_t>(bg->width)) {
    if (out_code)
      *out_code = "slice_horizontal_overflow";
    if (out_detail) {
      *out_detail = std::to_string(spec.background_slice.left) + " + " +
                    std::to_string(spec.background_slice.right) + " >= " +
                    std::to_string(bg->width);
    }
    return false;
  }
  if (tb >= static_cast<int64_t>(bg->height)) {
    if (out_code)
      *out_code = "slice_vertical_overflow";
    if (out_detail) {
      *out_detail = std::to_string(spec.background_slice.top) + " + " +
                    std::to_string(spec.background_slice.bottom) + " >= " +
                    std::to_string(bg->height);
    }
    return false;
  }
  return true;
}

std::string MapImportErrorToCode(const std::string& raw) {
  if (raw == "file_too_large" || raw == "archive_too_large")
    return "skin_import_too_large";
  if (raw == "reparse_point")
    return "skin_import_unsafe_path";
  if (raw == "invalid_image" || raw == "decode_failed")
    return "skin_import_invalid_image";
  if (!raw.empty())
    return raw;
  return "skin_import_failed";
}

bool CheckCatalogEntryHasApng(const std::filesystem::path& user_dir,
                              const std::filesystem::path& shared_dir,
                              const weasel::SkinCatalogEntry& entry) {
  weasel::SkinDraft tmp;
  std::string err;
  if (!weasel::OpenSkinDraft(user_dir, shared_dir, entry.skin_id, entry.shared,
                             &tmp, &err)) {
    return false;
  }
  for (const auto& a : tmp.assets) {
    if (a.is_animated && a.frame_count > 1u)
      return true;
  }
  return false;
}

}  // namespace

// ============================================================================
// ApngPlaybackController
// ============================================================================

void ApngPlaybackController::Configure(
    const std::vector<uint32_t>& frame_delays_ms) {
  frame_delays_ms_.clear();
  cumulative_starts_ms_.clear();
  total_duration_ms_ = 0;

  if (frame_delays_ms.size() <= 1u) {
    current_index_ = 0;
    playing_ = false;
    return;
  }

  frame_delays_ms_.reserve(frame_delays_ms.size());
  cumulative_starts_ms_.reserve(frame_delays_ms.size());
  for (uint32_t d : frame_delays_ms) {
    const uint32_t clamped =
        std::clamp(d, weasel::kSkinApngMinDelayMs, weasel::kSkinApngMaxDelayMs);
    cumulative_starts_ms_.push_back(total_duration_ms_);
    frame_delays_ms_.push_back(clamped);
    total_duration_ms_ += clamped;
  }
  if (current_index_ >= frame_delays_ms_.size()) {
    current_index_ = 0;
  }
  anchor_anim_ms_ = cumulative_starts_ms_[current_index_];
}

void ApngPlaybackController::Reset() {
  frame_delays_ms_.clear();
  cumulative_starts_ms_.clear();
  total_duration_ms_ = 0;
  current_index_ = 0;
  playing_ = false;
  anchor_now_ms_ = 0;
  anchor_anim_ms_ = 0;
}

void ApngPlaybackController::Play(uint64_t now_ms) {
  if (!IsAnimated()) {
    playing_ = false;
    return;
  }
  playing_ = true;
  anchor_now_ms_ = now_ms;
  anchor_anim_ms_ =
      cumulative_starts_ms_[current_index_ % frame_delays_ms_.size()];
}

void ApngPlaybackController::Pause() {
  playing_ = false;
}

void ApngPlaybackController::SeekFrame(uint32_t index) {
  playing_ = false;
  if (!IsAnimated()) {
    current_index_ = 0;
    anchor_anim_ms_ = 0;
    return;
  }
  current_index_ = index % static_cast<uint32_t>(frame_delays_ms_.size());
  anchor_anim_ms_ = cumulative_starts_ms_[current_index_];
}

void ApngPlaybackController::StepFrame(int delta) {
  playing_ = false;
  if (!IsAnimated()) {
    current_index_ = 0;
    anchor_anim_ms_ = 0;
    return;
  }
  const int64_t count = static_cast<int64_t>(frame_delays_ms_.size());
  int64_t next = (static_cast<int64_t>(current_index_) + delta) % count;
  if (next < 0)
    next += count;
  current_index_ = static_cast<uint32_t>(next);
  anchor_anim_ms_ = cumulative_starts_ms_[current_index_];
}

bool ApngPlaybackController::Advance(uint64_t now_ms,
                                     uint32_t* out_next_delay_ms) {
  if (out_next_delay_ms)
    *out_next_delay_ms = 0;
  if (!playing_ || !IsAnimated() || total_duration_ms_ == 0)
    return false;

  const uint64_t elapsed =
      (now_ms >= anchor_now_ms_) ? (now_ms - anchor_now_ms_) : 0ULL;
  const uint64_t anim_pos = (anchor_anim_ms_ + elapsed) % total_duration_ms_;

  uint32_t next_index = 0;
  for (size_t i = 0; i < frame_delays_ms_.size(); ++i) {
    const uint64_t start = cumulative_starts_ms_[i];
    const uint64_t end = start + frame_delays_ms_[i];
    if (anim_pos >= start && anim_pos < end) {
      next_index = static_cast<uint32_t>(i);
      if (out_next_delay_ms) {
        const uint64_t rem = end - anim_pos;
        *out_next_delay_ms = static_cast<uint32_t>(
            std::clamp<uint64_t>(rem, 1ULL, weasel::kSkinApngMaxDelayMs));
      }
      break;
    }
  }

  const bool changed = (next_index != current_index_);
  current_index_ = next_index;
  return changed;
}

uint32_t ApngPlaybackController::CurrentFrameDelayMs() const {
  if (frame_delays_ms_.empty())
    return 0;
  return frame_delays_ms_[current_index_ % frame_delays_ms_.size()];
}

uint64_t ApngPlaybackController::CurrentAnimationTimeMs() const {
  if (cumulative_starts_ms_.empty())
    return 0;
  return cumulative_starts_ms_[current_index_ % cumulative_starts_ms_.size()];
}

// ============================================================================
// DarkOverrideMask helpers
// ============================================================================

bool DarkOverrideMask::Any() const {
  return bg_asset || bg_mode || bg_repeat || bg_slice || bg_pad || preedit_bg ||
         sp_asset || sp_anchor || sp_pivot || sp_offset || sp_scale || sp_z ||
         sprites || layout || rows || colors;
}

DarkOverrideMask RecomputeDarkOverrideMask(const weasel::SkinDraft& draft) {
  DarkOverrideMask m;
  if (!draft.has_dark_override)
    return m;
  m.bg_asset = draft.dark.background_image != draft.light.background_image;
  m.bg_mode = draft.dark.background_mode != draft.light.background_mode;
  m.bg_repeat =
      draft.dark.background_repeat_x != draft.light.background_repeat_x ||
      draft.dark.background_repeat_y != draft.light.background_repeat_y;
  m.bg_slice = draft.dark.background_slice != draft.light.background_slice;
  m.bg_pad = draft.dark.background_padding != draft.light.background_padding;
  m.preedit_bg = draft.dark.preedit_background != draft.light.preedit_background;
  m.sprites = draft.dark.sprites != draft.light.sprites;
  const weasel::SkinSpriteSpec light_sp =
      draft.light.sprites.empty() ? weasel::SkinSpriteSpec{}
                                  : draft.light.sprites[0];
  const weasel::SkinSpriteSpec dark_sp =
      draft.dark.sprites.empty() ? weasel::SkinSpriteSpec{}
                                 : draft.dark.sprites[0];
  m.sp_asset = dark_sp.image != light_sp.image;
  m.sp_anchor = dark_sp.anchor != light_sp.anchor;
  m.sp_pivot = dark_sp.pivot != light_sp.pivot;
  m.sp_offset =
      dark_sp.offset_x != light_sp.offset_x || dark_sp.offset_y != light_sp.offset_y;
  m.sp_scale = dark_sp.scale_thousandths != light_sp.scale_thousandths;
  m.sp_z = dark_sp.z_order != light_sp.z_order;
  m.layout =
      !SkinLayoutEqualExcludingRows(draft.dark.layout, draft.light.layout);
  m.rows = draft.dark.layout.rows != draft.light.layout.rows;
  m.colors = !SkinColorsEqual(draft.dark.colors, draft.light.colors);
  return m;
}

void SyncInheritedDarkFields(weasel::SkinDraft* draft,
                             const DarkOverrideMask& mask) {
  if (!draft)
    return;
  if (!mask.bg_asset)
    draft->dark.background_image = draft->light.background_image;
  if (!mask.bg_mode)
    draft->dark.background_mode = draft->light.background_mode;
  if (!mask.bg_repeat) {
    draft->dark.background_repeat_x = draft->light.background_repeat_x;
    draft->dark.background_repeat_y = draft->light.background_repeat_y;
  }
  if (!mask.bg_slice)
    draft->dark.background_slice = draft->light.background_slice;
  if (!mask.bg_pad)
    draft->dark.background_padding = draft->light.background_padding;
  if (!mask.preedit_bg)
    draft->dark.preedit_background = draft->light.preedit_background;
  if (!mask.sprites && !mask.sp_asset && !mask.sp_anchor && !mask.sp_pivot &&
      !mask.sp_offset && !mask.sp_scale && !mask.sp_z) {
    draft->dark.sprites = draft->light.sprites;
  }
  if (!mask.layout) {
    const weasel::SkinRowLayout saved_rows = draft->dark.layout.rows;
    draft->dark.layout = draft->light.layout;
    if (mask.rows)
      draft->dark.layout.rows = saved_rows;
  } else if (!mask.rows) {
    draft->dark.layout.rows = draft->light.layout.rows;
  }
  if (!mask.colors)
    draft->dark.colors = draft->light.colors;
  draft->has_dark_override = mask.Any();
}

// ============================================================================
// Recycle Bin deletion (STRICTLY recoverable, never permanent delete)
// ============================================================================

bool IsUserDirDriftedOnWorker(
    const std::function<UserDirectoryResolution()>& resolve_live_user_dir,
    const UserDirectoryResolution& bound_user_dir) {
  if (!resolve_live_user_dir)
    return false;
  const UserDirectoryResolution live = resolve_live_user_dir();
  return !bound_user_dir.ok() || !live.ok() ||
         !PathsEqualOrdinal(live.path, bound_user_dir.path);
}

bool CheckDirExistsNoReparse(const std::filesystem::path& p,
                             const char* missing_err,
                             std::string* out_error) {
  const DWORD attrs = ::GetFileAttributesW(p.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES ||
      (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u) {
    if (out_error)
      *out_error = missing_err;
    return false;
  }
  if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) {
    if (out_error)
      *out_error = "unsafe_reparse_point";
    return false;
  }
  return true;
}

class RecycleOnlyProgressSink final : public IFileOperationProgressSink {
 public:
  std::atomic<LONG> refs{1};
  RecycleSkinDirDiagnostics diag;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv)
      return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IFileOperationProgressSink) {
      *ppv = static_cast<IFileOperationProgressSink*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG r = --refs;
    if (r == 0)
      delete this;
    return r;
  }

  HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
  HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD,
                                           IShellItem*,
                                           LPCWSTR,
                                           HRESULT,
                                           IShellItem*) override {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD,
                                        IShellItem*,
                                        IShellItem*,
                                        LPCWSTR) override {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD,
                                         IShellItem*,
                                         IShellItem*,
                                         LPCWSTR,
                                         HRESULT,
                                         IShellItem*) override {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD,
                                        IShellItem*,
                                        IShellItem*,
                                        LPCWSTR) override {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD,
                                         IShellItem*,
                                         IShellItem*,
                                         LPCWSTR,
                                         HRESULT,
                                         IShellItem*) override {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD dwFlags, IShellItem*) override {
    if ((dwFlags & TSF_DELETE_RECYCLE_IF_POSSIBLE) == 0u) {
      diag.refused_permanent_delete = true;
      diag.sink_flags = dwFlags;
      return E_ABORT;
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD dwFlags,
                                           IShellItem*,
                                           HRESULT hrDelete,
                                           IShellItem* psiNewlyCreated) override {
    diag.seen_post_delete = true;
    diag.sink_flags = dwFlags;
    diag.delete_hr = hrDelete;
    diag.recycle_item_created = (psiNewlyCreated != nullptr);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PostNewItem(DWORD,
                                        IShellItem*,
                                        LPCWSTR,
                                        LPCWSTR,
                                        DWORD,
                                        HRESULT,
                                        IShellItem*) override {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE UpdateProgress(UINT, UINT) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
  HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
  HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }
};

bool MoveUserSkinDirToRecycleBinEx(const std::filesystem::path& user_dir,
                                   const std::string& skin_id,
                                   std::string* out_error,
                                   RecycleSkinDirDiagnostics* out_diag) {
  if (out_error)
    out_error->clear();
  if (out_diag)
    *out_diag = RecycleSkinDirDiagnostics{};
  if (user_dir.empty() || !weasel::IsValidSkinId(skin_id)) {
    if (out_error)
      *out_error = "invalid_skin_id";
    return false;
  }

  const std::filesystem::path skins_root = user_dir / L"skins";
  const std::filesystem::path target_dir = skins_root / SkinIdToWide(skin_id);

  if (!CheckDirExistsNoReparse(user_dir, "skins_root_missing", out_error) ||
      !CheckDirExistsNoReparse(skins_root, "skins_root_missing", out_error) ||
      !CheckDirExistsNoReparse(target_dir, "skin_not_found", out_error)) {
    return false;
  }

  std::error_code ec;
  const std::filesystem::path canon_root =
      std::filesystem::weakly_canonical(skins_root, ec);
  if (ec) {
    if (out_error)
      *out_error = "canonical_root_failed";
    return false;
  }
  const std::filesystem::path canon_target =
      std::filesystem::weakly_canonical(target_dir, ec);
  if (ec || !PathsEqualOrdinal(canon_target.parent_path(), canon_root)) {
    if (out_error)
      *out_error = "skin_path_escape";
    return false;
  }

  const HRESULT co_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  struct CoGuard {
    bool initialized = false;
    ~CoGuard() {
      if (initialized)
        ::CoUninitialize();
    }
  } co_guard{SUCCEEDED(co_hr)};
  if (FAILED(co_hr) && co_hr != RPC_E_CHANGED_MODE) {
    if (out_error)
      *out_error = "recycle_com_init_failed";
    return false;
  }

  using Microsoft::WRL::ComPtr;
  ComPtr<IFileOperation> file_op;
  HRESULT hr = ::CoCreateInstance(CLSID_FileOperation, nullptr,
                                  CLSCTX_ALL, IID_PPV_ARGS(&file_op));
  if (FAILED(hr) || !file_op) {
    if (out_error)
      *out_error = "recycle_bin_unavailable";
    return false;
  }

  const DWORD flags = FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE |
                      FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT |
                      FOF_WANTNUKEWARNING;
  hr = file_op->SetOperationFlags(flags);
  if (FAILED(hr)) {
    if (out_error)
      *out_error = "recycle_bin_unavailable";
    return false;
  }

  ComPtr<IShellItem> item;
  hr = ::SHCreateItemFromParsingName(canon_target.c_str(), nullptr,
                                     IID_PPV_ARGS(&item));
  if (FAILED(hr) || !item) {
    if (out_error)
      *out_error = "skin_not_found";
    return false;
  }

  ComPtr<RecycleOnlyProgressSink> sink;
  sink.Attach(new RecycleOnlyProgressSink());
  DWORD cookie = 0;
  hr = file_op->Advise(sink.Get(), &cookie);
  if (FAILED(hr)) {
    if (out_error)
      *out_error = "recycle_bin_unavailable";
    return false;
  }

  const HRESULT del_hr = file_op->DeleteItem(item.Get(), nullptr);
  HRESULT perform_hr = E_FAIL;
  if (SUCCEEDED(del_hr)) {
    perform_hr = file_op->PerformOperations();
  }
  file_op->Unadvise(cookie);

  BOOL aborted = FALSE;
  file_op->GetAnyOperationsAborted(&aborted);
  sink->diag.aborted = (aborted != FALSE);
  if (out_diag) {
    *out_diag = sink->diag;
  }

  if (sink->diag.refused_permanent_delete) {
    if (out_error)
      *out_error = "recycle_bin_unavailable";
    return false;
  }
  if (sink->diag.aborted || perform_hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
    if (out_error)
      *out_error = "recycle_aborted";
    return false;
  }
  if (FAILED(del_hr) || FAILED(perform_hr) || !sink->diag.seen_post_delete ||
      FAILED(sink->diag.delete_hr) ||
      (sink->diag.sink_flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) == 0u ||
      !sink->diag.recycle_item_created) {
    if (out_error) {
      *out_error = (sink->diag.seen_post_delete &&
                    SUCCEEDED(sink->diag.delete_hr) &&
                    !sink->diag.recycle_item_created)
                       ? "recycle_not_confirmed"
                       : "recycle_bin_unavailable";
    }
    return false;
  }
  return true;
}

bool MoveUserSkinDirToRecycleBin(const std::filesystem::path& user_dir,
                                 const std::string& skin_id,
                                 std::string* out_error) {
  return MoveUserSkinDirToRecycleBinEx(user_dir, skin_id, out_error, nullptr);
}

// ============================================================================
// PersistentDraftAssetProvider
// ============================================================================

class SkinsSettingsController::PersistentDraftAssetProvider final
    : public weasel::ISkinAssetProvider {
 public:
  void Bind(const weasel::SkinDraft* draft, bool bump_epoch) {
    draft_ = draft;
    if (bump_epoch)
      ++epoch_;
  }

  bool LoadAssetBytes(const weasel::SkinAssetRef& asset,
                      std::vector<uint8_t>* out_bytes,
                      std::string* error_detail) override {
    if (!out_bytes || !draft_)
      return false;
    for (const auto& item : draft_->assets) {
      if (item.filename == asset.filename) {
        if (item.png_bytes.empty()) {
          if (error_detail)
            *error_detail = "Draft asset has empty bytes";
          return false;
        }
        *out_bytes = item.png_bytes;
        return true;
      }
    }
    if (error_detail)
      *error_detail = "Draft asset not found";
    return false;
  }

  uint64_t CacheEpoch() const override { return epoch_; }

 private:
  const weasel::SkinDraft* draft_ = nullptr;
  uint64_t epoch_ = 1;
};

// ============================================================================
// SkinsSettingsController
// ============================================================================

SkinsSettingsController::SkinsSettingsController(
    SkinsControllerCallbacks callbacks)
    : callbacks_(std::move(callbacks)),
      alive_(std::make_shared<std::atomic<bool>>(true)),
      draft_asset_provider_(std::make_unique<PersistentDraftAssetProvider>()) {
  if (!callbacks_.recycle_skin_dir) {
    callbacks_.recycle_skin_dir = MoveUserSkinDirToRecycleBin;
  }
  if (callbacks_.get_window_dpi) {
    const UINT dpi = callbacks_.get_window_dpi();
    if (dpi >= 48 && dpi <= 960)
      state_.preview_dpi = dpi;
  }
  if (callbacks_.coordinator) {
    std::weak_ptr<std::atomic<bool>> weak_alive = alive_;
    callbacks_.coordinator->RegisterExternalDirtyChecker(
        kSkinsOwner, [this, weak_alive](const ConfigTarget& target) {
          auto a = weak_alive.lock();
          return a && a->load() && target.kind == ConfigTargetKind::kWeasel &&
                 state_.dirty;
        });
  }
}

SkinsSettingsController::~SkinsSettingsController() {
  Shutdown();
}

void SkinsSettingsController::Shutdown() {
  apng_.Pause();
  state_.apng_playing = false;
  state_.apng_next_delay_ms = 0;
  pending_open_skin_id_.clear();
  close_after_save_ = false;
  pending_post_drain_refresh_ = false;
  preserve_status_on_next_refresh_ = false;
  if (alive_)
    alive_->store(false);
  draft_asset_provider_->Bind(nullptr, true);
  preview_renderer_.reset();
}

bool SkinsSettingsController::IsBusyNow() const {
  return state_.busy || state_.loading ||
         (callbacks_.is_external_busy && callbacks_.is_external_busy());
}

void SkinsSettingsController::ClearPendingDelete() {
  state_.pending_delete_skin_id.clear();
  state_.pending_delete_skin_name.clear();
  state_.pending_delete_is_active = false;
}

void SkinsSettingsController::SetEditorRouteActive(bool active) {
  if (state_.in_editor == active)
    return;
  state_.in_editor = active;
  if (!active) {
    PauseApng();
  }
  // Keep state_.draft & dirty intact when navigating across tabs (P1-3).
  EmitState();
}

bool SkinsSettingsController::EnsurePreviewRenderer() {
  if (callbacks_.disable_preview_renderer_for_test)
    return false;
  if (!preview_renderer_) {
    preview_renderer_ = std::make_unique<weasel::PreviewRenderer>();
  }
  return true;
}

void SkinsSettingsController::EmitState() {
  if (callbacks_.on_state_changed) {
    callbacks_.on_state_changed(state_);
  }
}

void SkinsSettingsController::EmitBusy(bool busy, const char* op) {
  state_.busy = busy;
  if (callbacks_.on_busy_changed) {
    callbacks_.on_busy_changed(busy, op);
  }
}

void SkinsSettingsController::SetStatus(const std::string& level,
                                        const std::string& code,
                                        const std::string& diagnostic,
                                        bool ok) {
  state_.last_ok = ok;
  state_.status_level = level;
  state_.status_code = code;
  state_.diagnostic = diagnostic;
}

bool SkinsSettingsController::CheckUserDirDrift() {
  if (!callbacks_.resolve_live_user_dir)
    return false;
  const UserDirectoryResolution live = callbacks_.resolve_live_user_dir();
  const bool drifted = !callbacks_.bound_user_dir.ok() || !live.ok() ||
                       !PathsEqualOrdinal(live.path,
                                          callbacks_.bound_user_dir.path);
  state_.drift_locked = drifted;
  return drifted;
}

void SkinsSettingsController::SyncLockFlags() {
  const ConfigTarget target = WeaselConfigTarget();
  if (callbacks_.coordinator) {
    std::wstring backup_display;
    const bool recovery =
        callbacks_.coordinator->IsRecoveryRequired(target, &backup_display);
    state_.recovery_locked = recovery;
    state_.recovery_backup_path = recovery ? backup_display : std::wstring{};
    std::string owner;
    const bool locked_by_other =
        callbacks_.coordinator->IsTargetLockedByOtherWorkspace(
            target, kSkinsOwner, &owner);
    state_.conflict_locked = locked_by_other;
    state_.conflict_owner = locked_by_other ? owner : std::string{};
  } else {
    state_.recovery_locked = false;
    state_.recovery_backup_path.clear();
    state_.conflict_locked = false;
    state_.conflict_owner.clear();
  }
  CheckUserDirDrift();
  if (state_.recovery_locked || state_.conflict_reload_required ||
      state_.drift_locked) {
    if (apng_.IsPlaying()) {
      apng_.Pause();
      SyncApngStateFields();
    }
  }
}

void SkinsSettingsController::RefreshLockFlags() {
  SyncLockFlags();
  EmitState();
}

void SkinsSettingsController::FlushDeferredWork() {
  if (!pending_post_drain_refresh_ || !alive_ || !alive_->load() || IsBusyNow())
    return;
  pending_post_drain_refresh_ = false;
  Refresh(/*reconcile_recovery=*/false);
}

void SkinsSettingsController::SyncDirtyFlag(bool emit_callback) {
  const bool next_dirty =
      state_.draft.has_value() && !state_.shared_readonly &&
      (state_.draft->draft_revision != clean_draft_revision_ ||
       clean_draft_revision_ == 0);
  const bool changed = (state_.dirty != next_dirty);
  state_.dirty = next_dirty;
  if (emit_callback && changed && callbacks_.on_dirty_changed) {
    callbacks_.on_dirty_changed(next_dirty);
  }
}

void SkinsSettingsController::UpdateNeedsApplyFlag() {
  if (!state_.draft.has_value()) {
    state_.needs_apply = false;
    return;
  }
  const auto& d = *state_.draft;
  const bool is_active =
      (!d.is_new_skin && !d.skin_id.empty() &&
       d.skin_id == state_.active_skin_id);
  state_.needs_apply =
      (!is_active || state_.applied_skin_revision == 0 ||
       d.expected_saved_revision != state_.applied_skin_revision);
}

bool SkinsSettingsController::CanTouchWeaselTarget() {
  SyncLockFlags();
  if (state_.busy)
    return false;
  if (state_.drift_locked) {
    SetStatus("error", "user_dir_changed", "", false);
    EmitState();
    return false;
  }
  if (state_.recovery_locked) {
    SetStatus("recovery", "recovery_required", "", false);
    EmitState();
    return false;
  }
  if (state_.conflict_reload_required) {
    SetStatus("warn", "conflict_reload_required", "", false);
    EmitState();
    return false;
  }
  if (state_.conflict_locked) {
    SetStatus("warn", "cross_workspace_conflict", state_.conflict_owner, false);
    EmitState();
    return false;
  }
  return true;
}

bool SkinsSettingsController::CanMutateEditor() {
  if (!state_.in_editor || !state_.draft.has_value())
    return false;
  if (state_.shared_readonly) {
    SetStatus("warn", "skin_readonly_shared", "", false);
    EmitState();
    return false;
  }
  return true;
}

bool SkinsSettingsController::EnsureCoordinatorDraft() {
  if (!callbacks_.coordinator)
    return true;
  if (!active_draft_token_.empty()) {
    return callbacks_.coordinator->MarkDraftDirty(active_draft_token_, true);
  }
  if (last_weasel_revision_.empty()) {
    // Allow local skin file edits even before weasel.custom.yaml revision is
    // loaded; SaveAndApply / Apply will re-check coordinator ownership.
    return true;
  }
  std::string token;
  std::string err;
  if (!callbacks_.coordinator->BeginDraft(
          kSkinsOwner, WeaselConfigTarget(), last_weasel_revision_,
          &token, &err)) {
    SyncLockFlags();
    return false;
  }
  active_draft_token_ = std::move(token);
  return callbacks_.coordinator->MarkDraftDirty(active_draft_token_, true);
}

void SkinsSettingsController::ReleaseCoordinatorDraft() {
  if (callbacks_.coordinator && !active_draft_token_.empty()) {
    callbacks_.coordinator->DiscardDraft(active_draft_token_);
  }
  active_draft_token_.clear();
}

weasel::SkinVariantSpec& SkinsSettingsController::ActiveVariant() {
  if (state_.editing_dark)
    return state_.draft->dark;
  return state_.draft->light;
}

const weasel::SkinVariantSpec& SkinsSettingsController::ActiveVariant() const {
  if (state_.editing_dark)
    return state_.draft->dark;
  return state_.draft->light;
}

void SkinsSettingsController::ValidateDraftSlice() {
  state_.slice_invalid = false;
  state_.slice_error_code.clear();
  if (!state_.draft.has_value())
    return;
  std::string code;
  std::string detail;
  if (!ValidateSliceForVariant(*state_.draft, state_.draft->light, &code,
                               &detail)) {
    state_.slice_invalid = true;
    state_.slice_error_code = code;
    state_.editor_error_code = code;
    state_.editor_error_detail = detail;
    return;
  }
  if (state_.draft->has_dark_override &&
      !ValidateSliceForVariant(*state_.draft, state_.draft->dark, &code,
                               &detail)) {
    state_.slice_invalid = true;
    state_.slice_error_code = code;
    state_.editor_error_code = code;
    state_.editor_error_detail = detail;
    return;
  }
  state_.editor_error_code.clear();
  state_.editor_error_detail.clear();
}

bool SkinsSettingsController::ValidateDraftForSave(
    std::string* out_code,
    std::string* out_detail) const {
  if (!state_.draft.has_value()) {
    if (out_code)
      *out_code = "skin_not_found";
    return false;
  }
  const auto& d = *state_.draft;
  if (!d.light.has_any_image() &&
      (!d.has_dark_override || !d.dark.has_any_image())) {
    if (out_code)
      *out_code = "skin_missing_asset";
    return false;
  }
  if (!ValidateSliceForVariant(d, d.light, out_code, out_detail))
    return false;
  if (d.has_dark_override &&
      !ValidateSliceForVariant(d, d.dark, out_code, out_detail))
    return false;
  return true;
}

void SkinsSettingsController::MarkDraftMutated(bool bump_asset_epoch) {
  if (!state_.draft.has_value())
    return;
  if (state_.editing_dark) {
    state_.draft->has_dark_override = state_.dark_overrides.Any();
  } else {
    SyncInheritedDarkFields(&(*state_.draft), state_.dark_overrides);
  }
  state_.draft->BumpRevision();
  draft_asset_provider_->Bind(&(*state_.draft), bump_asset_epoch);
  ValidateDraftSlice();
  if (!state_.conflict_locked) {
    EnsureCoordinatorDraft();
  }
  SyncDirtyFlag();
  UpdateNeedsApplyFlag();
  ConfigureApngFromDraft();
  RenderEditorPreviewNow();
  EmitState();
}

void SkinsSettingsController::ConfigureApngFromDraft() {
  if (!state_.draft.has_value()) {
    apng_.Reset();
    SyncApngStateFields();
    return;
  }
  const weasel::SkinVariantSpec& spec =
      (state_.preview_dark && state_.draft->has_dark_override)
          ? state_.draft->dark
          : state_.draft->light;
  const weasel::SkinDraftAsset* anim_asset = nullptr;
  auto try_pick = [&](const std::wstring& fname) {
    if (anim_asset || fname.empty())
      return;
    const auto* a = FindAssetByFilename(*state_.draft, fname);
    if (a && a->is_animated && a->frame_count > 1u &&
        a->frame_delays_ms.size() == a->frame_count) {
      anim_asset = a;
    }
  };
  try_pick(spec.background_image);
  try_pick(spec.preedit_background.image);
  for (const auto& sp : spec.sprites) {
    try_pick(sp.image);
  }
  if (anim_asset) {
    apng_.Configure(anim_asset->frame_delays_ms);
  } else {
    apng_.Reset();
  }
  SyncApngStateFields();
}

void SkinsSettingsController::SyncApngStateFields() {
  state_.apng_animated = apng_.IsAnimated();
  state_.apng_playing = apng_.IsPlaying();
  state_.apng_frame_index = apng_.CurrentFrameIndex();
  state_.apng_frame_count = apng_.FrameCount();
  state_.apng_frame_delay_ms = apng_.CurrentFrameDelayMs();
  if (!state_.apng_playing) {
    state_.apng_next_delay_ms = 0;
  }
  state_.apng_animation_time_ms = apng_.CurrentAnimationTimeMs();
}

weasel::UIStyle SkinsSettingsController::MakePreviewBaseStyle(
    bool dark_theme) const {
  if (dark_theme && cached_dark_base_style_)
    return *cached_dark_base_style_;
  if (!dark_theme && cached_light_base_style_)
    return *cached_light_base_style_;
  return MakeDefaultBaseStyle(dark_theme);
}

weasel::SkinStylePtr SkinsSettingsController::BuildDraftSkinStyle(
    const weasel::SkinDraft& draft,
    bool dark_variant,
    bool* out_has_image) const {
  if (out_has_image)
    *out_has_image = false;
  const weasel::SkinVariantSpec& spec =
      (dark_variant && draft.has_dark_override) ? draft.dark : draft.light;
  if (!spec.has_any_image())
    return nullptr;
  if (out_has_image)
    *out_has_image = true;

  auto style = std::make_shared<weasel::SkinStyle>();
  style->version = weasel::kSkinFormatVersion;
  style->root = state_.shared_readonly ? weasel::SkinRootKind::Shared
                                       : weasel::SkinRootKind::User;
  style->skin_id = draft.skin_id;
  style->variant =
      dark_variant ? weasel::SkinVariant::Dark : weasel::SkinVariant::Light;
  style->revision = draft.draft_revision;
  style->color_mask = spec.colors.mask;
  style->colors = spec.colors.colors;

  auto asset_rev = [](const weasel::SkinDraftAsset* a) -> uint64_t {
    if (!a)
      return 1;
    if (a->content_revision != 0)
      return a->content_revision;
    const uint64_t h = weasel::ComputeAssetContentRevision(a->png_bytes);
    return h == 0 ? 1 : h;
  };

  if (spec.has_background()) {
    const auto* bg = FindAssetByFilename(draft, spec.background_image);
    style->has_background = true;
    style->background.asset.root = style->root;
    style->background.asset.skin_id = style->skin_id;
    style->background.asset.filename = spec.background_image;
    if (bg) {
      style->background.asset.width = bg->width;
      style->background.asset.height = bg->height;
      style->background.asset.file_size = bg->png_bytes.size();
    }
    style->background.asset.revision = asset_rev(bg);
    style->background.mode = spec.background_mode;
    style->background.repeat_x = spec.background_repeat_x;
    style->background.repeat_y = spec.background_repeat_y;
    style->background.slice = spec.background_slice;
    style->background.padding = spec.background_padding;
  }

  if (spec.has_preedit_background()) {
    const auto* pbg =
        FindAssetByFilename(draft, spec.preedit_background.image);
    style->has_preedit_background = true;
    style->preedit_background.asset.root = style->root;
    style->preedit_background.asset.skin_id = style->skin_id;
    style->preedit_background.asset.filename = spec.preedit_background.image;
    if (pbg) {
      style->preedit_background.asset.width = pbg->width;
      style->preedit_background.asset.height = pbg->height;
      style->preedit_background.asset.file_size = pbg->png_bytes.size();
    }
    style->preedit_background.asset.revision = asset_rev(pbg);
    style->preedit_background.mode = spec.preedit_background.mode;
    style->preedit_background.repeat_x = spec.preedit_background.repeat_x;
    style->preedit_background.repeat_y = spec.preedit_background.repeat_y;
    style->preedit_background.slice = spec.preedit_background.slice;
    style->preedit_background.padding = spec.preedit_background.padding;
  }

  for (const auto& sp_spec : spec.sprites) {
    if (!sp_spec.has_image())
      continue;
    const auto* sp = FindAssetByFilename(draft, sp_spec.image);
    weasel::SkinSprite out_sp;
    out_sp.asset.root = style->root;
    out_sp.asset.skin_id = style->skin_id;
    out_sp.asset.filename = sp_spec.image;
    if (sp) {
      out_sp.asset.width = sp->width;
      out_sp.asset.height = sp->height;
      out_sp.asset.file_size = sp->png_bytes.size();
    }
    out_sp.asset.revision = asset_rev(sp);
    out_sp.anchor = sp_spec.anchor;
    out_sp.pivot = sp_spec.pivot;
    out_sp.offset_x = sp_spec.offset_x;
    out_sp.offset_y = sp_spec.offset_y;
    out_sp.scale_thousandths = sp_spec.scale_thousandths;
    out_sp.z_order = sp_spec.z_order;
    style->sprites.push_back(std::move(out_sp));
  }

  style->layout = spec.layout;
  return style;
}

bool SkinsSettingsController::EnsureLoaded() {
  if (state_.loaded || state_.loading)
    return false;
  return Refresh(/*reconcile_recovery=*/false);
}

bool SkinsSettingsController::Refresh(bool reconcile_recovery) {
  if (!callbacks_.worker || !callbacks_.rime)
    return false;
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }

  pending_post_drain_refresh_ = false;
  struct LoadResult {
    bool ok = false;
    bool drifted = false;
    std::string err_code;
    std::string active_skin_id;
    weasel::FileHashSnapshot yaml_snap;
    std::string yaml_sha256;
    AppearanceSnapshot app_snap;
    std::vector<weasel::SkinCatalogEntry> entries;
    std::vector<bool> has_apng;
  };
  auto out = std::make_shared<LoadResult>();
  auto alive = alive_;
  SettingsRime* rime = callbacks_.rime;
  const UserDirectoryResolution bound = callbacks_.bound_user_dir;
  auto resolve_live = callbacks_.resolve_live_user_dir;
  const std::filesystem::path user_dir = bound.path;
  const std::filesystem::path shared_dir = callbacks_.shared_dir;

  const bool preserve_status =
      !reconcile_recovery &&
      (preserve_status_on_next_refresh_ ||
       state_.status_code == "skin_delete_state_changed");
  preserve_status_on_next_refresh_ = false;
  state_.loading = true;
  EmitBusy(true, "skins_list");
  if (!preserve_status) {
    SetStatus("busy", "loading", "", true);
  }
  EmitState();

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSkinRead,
      [rime, bound, resolve_live, user_dir, shared_dir, out]() {
        if (IsUserDirDriftedOnWorker(resolve_live, bound)) {
          out->drifted = true;
          out->err_code = "user_dir_changed";
          return;
        }
        out->yaml_snap = ReadTargetFileSnapshot(
            user_dir / L"weasel.custom.yaml", nullptr, &out->yaml_sha256);
        if (out->yaml_snap.state == weasel::FileHashState::kReadError ||
            (out->yaml_snap.state == weasel::FileHashState::kPresent &&
             out->yaml_sha256.empty())) {
          out->err_code = "skins_load_failed";
          return;
        }
        out->app_snap = rime->ReadAppearance();
        if (!out->app_snap.valid) {
          out->err_code = "skins_load_failed";
          return;
        }
        out->active_skin_id = out->app_snap.active_skin_id;
        out->entries =
            weasel::EnumerateSkinCatalog(user_dir, shared_dir, out->active_skin_id);
        out->has_apng.reserve(out->entries.size());
        for (const auto& entry : out->entries) {
          out->has_apng.push_back(
              entry.valid &&
              CheckCatalogEntryHasApng(user_dir, shared_dir, entry));
        }
        out->ok = true;
      },
      [this, alive, out, reconcile_recovery, preserve_status](bool worker_ok) {
        if (!alive || !alive->load())
          return;
        state_.loading = false;
        EmitBusy(false, "skins_list");

        if (!worker_ok || !out->ok) {
          pending_open_skin_id_.clear();
          if (out->drifted) {
            state_.drift_locked = true;
          }
          SyncLockFlags();
          SetStatus("error",
                    out->err_code.empty() ? "skins_load_failed" : out->err_code,
                    out->yaml_snap.error_detail, false);
          EmitState();
          return;
        }

        const ConfigTarget target = WeaselConfigTarget();
        if (reconcile_recovery && callbacks_.coordinator) {
          callbacks_.coordinator->ClearRecoveryRequired(target);
        }

        ClearPendingDelete();
        custom_yaml_snapshot_ = out->yaml_snap;
        custom_yaml_sha256_ = out->yaml_sha256;
        has_custom_yaml_snapshot_ = true;
        if (out->app_snap.light_style)
          cached_light_base_style_ = out->app_snap.light_style;
        if (out->app_snap.dark_style)
          cached_dark_base_style_ = out->app_snap.dark_style;

        if (out->active_skin_id != state_.active_skin_id) {
          state_.active_skin_id = out->active_skin_id;
          state_.applied_skin_revision = 0;
        }
        if (callbacks_.coordinator && !state_.dirty) {
          DocumentRevision doc_rev;
          if (callbacks_.coordinator->IssueRevision(
                  target, out->yaml_snap, out->yaml_sha256, 0, &doc_rev)) {
            last_weasel_revision_ = doc_rev.token;
          }
        }
        if (reconcile_recovery) {
          state_.conflict_reload_required = false;
        }

        raw_catalog_entries_ = out->entries;
        ++state_.catalog_generation;
        state_.catalog.clear();
        state_.catalog.reserve(out->entries.size());
        for (size_t i = 0; i < out->entries.size(); ++i) {
          SkinCatalogItemView item;
          item.entry = out->entries[i];
          item.has_apng = (i < out->has_apng.size()) ? out->has_apng[i] : false;
          state_.catalog.push_back(std::move(item));
        }
        next_thumb_index_ = 0;
        state_.loaded = true;
        UpdateNeedsApplyFlag();
        SyncLockFlags();
        if (!preserve_status) {
          SetStatus("ok", reconcile_recovery ? "reloaded" : "loaded", "", true);
        }
        EmitState();

        if (!pending_open_skin_id_.empty()) {
          const std::string pending = std::move(pending_open_skin_id_);
          pending_open_skin_id_.clear();
          OpenSkinForEdit(pending);
        }
      },
      /*exclusive=*/false);

  if (submitted != SettingsSubmitResult::kAccepted) {
    state_.loading = false;
    EmitBusy(false, "skins_list");
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  return true;
}

void SkinsSettingsController::OnWeaselConfigChanged() {
  ClearPendingDelete();
  if (!state_.dirty) {
    last_weasel_revision_.clear();
    custom_yaml_sha256_.clear();
    has_custom_yaml_snapshot_ = false;
  }
  SyncLockFlags();
  EmitState();
}

void SkinsSettingsController::OnSkinsCatalogInvalidated(
    bool preserve_dirty_drafts,
    bool schedule_deferred_refresh) {
  OnWeaselConfigChanged();
  if (!preserve_dirty_drafts || !state_.dirty) {
    state_.loaded = false;
    state_.clear_confirm_open = false;
    ClearPendingDelete();
    if (schedule_deferred_refresh) {
      pending_post_drain_refresh_ = true;
    }
    EmitState();
  } else {
    state_.conflict_reload_required = true;
    SyncLockFlags();
    EmitState();
  }
}

bool SkinsSettingsController::RenderNextCatalogThumbnail() {
  if (next_thumb_index_ >= state_.catalog.size())
    return false;
  if (!EnsurePreviewRenderer()) {
    next_thumb_index_ = state_.catalog.size();
    return false;
  }
  const size_t idx = next_thumb_index_++;
  auto& item = state_.catalog[idx];
  if (!item.entry.valid)
    return next_thumb_index_ < state_.catalog.size();

  const weasel::SkinResolveResult resolved =
      weasel::ResolveSkinFromDirectories(
          callbacks_.bound_user_dir.path, callbacks_.shared_dir,
          item.entry.skin_id, weasel::SkinThemePreference::Auto,
          /*system_dark_mode=*/false);
  if (resolved.status == weasel::SkinResolveStatus::kOk && resolved.skin) {
    DiskSkinAssetProvider provider(callbacks_.bound_user_dir.path,
                                   callbacks_.shared_dir);
    weasel::PreviewRequest req;
    req.style = MakePreviewBaseStyle(false);
    req.skin = resolved.skin;
    req.asset_provider = &provider;
    req.context = MakeCanonicalSkinPreviewContext();
    req.status = MakeCanonicalSkinPreviewStatus();
    req.dpi = 96;
    req.include_png = false;
    req.include_pixels = true;
    req.draft_revision = item.entry.saved_revision;
    weasel::PreviewResult pr = preview_renderer_->Render(req);
    if (pr.ok) {
      item.has_thumb = true;
      item.thumb_result = std::move(pr);
      EmitState();
    }
  }
  return next_thumb_index_ < state_.catalog.size();
}

bool SkinsSettingsController::CreateNewSkin() {
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  if (HasDirtyDraft()) {
    state_.pending_draft_action = {SkinPendingDraftActionKind::kCreateNew, {}, {}};
    EmitState();
    return true;
  }
  return CreateNewSkinImpl();
}

bool SkinsSettingsController::CreateNewSkinImpl() {
  apng_.Pause();
  ReleaseCoordinatorDraft();
  state_.pending_draft_action = {};
  close_after_save_ = false;
  ClearPendingDelete();
  weasel::SkinDraft draft;
  draft.draft_id = MakeLocalDraftId();
  draft.skin_id = weasel::GenerateNewSkinId();
  draft.is_new_skin = true;
  draft.name = L"New Skin";
  draft.draft_revision = 1;
  state_.draft = std::move(draft);
  state_.in_editor = true;
  state_.shared_readonly = false;
  state_.editing_dark = false;
  state_.draft_from_ssf = false;
  state_.preview_dark = false;
  state_.selected_sprite_index = 0;
  state_.dark_overrides = DarkOverrideMask{};
  state_.import_warnings.clear();
  state_.clear_confirm_open = false;
  clean_draft_revision_ = 0;
  draft_asset_provider_->Bind(&(*state_.draft), true);
  ValidateDraftSlice();
  ConfigureApngFromDraft();
  UpdateNeedsApplyFlag();
  SyncLockFlags();
  if (!state_.conflict_locked) {
    EnsureCoordinatorDraft();
  }
  SyncDirtyFlag();
  RenderEditorPreviewNow();
  SetStatus("", "", "", true);
  EmitState();
  if (callbacks_.on_request_subview) {
    callbacks_.on_request_subview(3);
  }
  return true;
}

bool SkinsSettingsController::OpenSkinWhenReady(const std::string& skin_id) {
  if (!weasel::IsValidSkinId(skin_id)) {
    SetStatus("error", "skin_not_found", "", false);
    EmitState();
    return false;
  }
  if (state_.loaded && !state_.loading) {
    return OpenSkinForEdit(skin_id);
  }
  pending_open_skin_id_ = skin_id;
  if (state_.loading) {
    return true;
  }
  if (!Refresh(/*reconcile_recovery=*/false)) {
    pending_open_skin_id_.clear();
    return false;
  }
  return true;
}

bool SkinsSettingsController::OpenSkinForEdit(const std::string& skin_id) {
  if (!weasel::IsValidSkinId(skin_id) || !callbacks_.worker) {
    SetStatus("error", "skin_not_found", "", false);
    EmitState();
    return false;
  }
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  if (HasDirtyDraft()) {
    if (state_.draft.has_value() && state_.draft->skin_id == skin_id) {
      return ResumeActiveDraft();
    }
    state_.pending_draft_action = {SkinPendingDraftActionKind::kOpenSkin,
                                   skin_id,
                                   {}};
    EmitState();
    return true;
  }
  return OpenSkinForEditImpl(skin_id);
}

bool SkinsSettingsController::OpenSkinForEditImpl(const std::string& skin_id) {
  if (!weasel::IsValidSkinId(skin_id) || !callbacks_.worker) {
    SetStatus("error", "skin_not_found", "", false);
    EmitState();
    return false;
  }
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }

  struct OpenOut {
    bool ok = false;
    bool in_shared = false;
    weasel::SkinDraft draft;
    std::string err;
  };
  auto out = std::make_shared<OpenOut>();
  auto alive = alive_;
  const std::filesystem::path user_dir = callbacks_.bound_user_dir.path;
  const std::filesystem::path shared_dir = callbacks_.shared_dir;

  EmitBusy(true, "skins_open");
  EmitState();

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSkinRead,
      [user_dir, shared_dir, skin_id, out]() {
        const std::filesystem::path u =
            user_dir / L"skins" / SkinIdToWide(skin_id);
        const std::filesystem::path s =
            shared_dir / L"skins" / SkinIdToWide(skin_id);
        const bool in_user = !user_dir.empty() &&
                             ::GetFileAttributesW(u.c_str()) !=
                                 INVALID_FILE_ATTRIBUTES;
        out->in_shared = !in_user && !shared_dir.empty() &&
                         ::GetFileAttributesW(s.c_str()) !=
                             INVALID_FILE_ATTRIBUTES;
        if (!in_user && !out->in_shared) {
          out->err = "skin_not_found";
          return;
        }
        out->ok = weasel::OpenSkinDraft(user_dir, shared_dir, skin_id,
                                        out->in_shared, &out->draft, &out->err);
        if (out->ok && out->in_shared) {
          out->draft.skin_id = skin_id;
          out->draft.is_new_skin = false;
          out->draft.copied_from_shared = false;
        }
      },
      [this, alive, out](bool worker_ok) {
        if (!alive || !alive->load())
          return;
        EmitBusy(false, "skins_open");
        if (!worker_ok || !out->ok) {
          SetStatus("error", out->err.empty() ? "skin_invalid_draft" : out->err,
                    "", false);
          EmitState();
          return;
        }
        apng_.Pause();
        ReleaseCoordinatorDraft();
        state_.pending_draft_action = {};
        close_after_save_ = false;
        ClearPendingDelete();
        state_.draft = std::move(out->draft);
        state_.in_editor = true;
        state_.shared_readonly = out->in_shared;
        state_.editing_dark = false;
        state_.draft_from_ssf = false;
        state_.preview_dark = false;
        state_.selected_sprite_index = 0;
        state_.dark_overrides = RecomputeDarkOverrideMask(*state_.draft);
        state_.import_warnings = state_.draft->import_warnings;
        state_.clear_confirm_open = false;
        clean_draft_revision_ = state_.draft->draft_revision;
        draft_asset_provider_->Bind(&(*state_.draft), true);
        ValidateDraftSlice();
        ConfigureApngFromDraft();
        UpdateNeedsApplyFlag();
        SyncDirtyFlag();
        SyncLockFlags();
        RenderEditorPreviewNow();
        SetStatus("ok", "opened", "", true);
        EmitState();
        if (callbacks_.on_request_subview) {
          callbacks_.on_request_subview(3);
        }
      },
      /*exclusive=*/false);

  if (submitted != SettingsSubmitResult::kAccepted) {
    EmitBusy(false, "skins_open");
    return false;
  }
  return true;
}

bool SkinsSettingsController::ResumeActiveDraft() {
  if (!state_.draft.has_value())
    return false;
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  state_.pending_draft_action = {};
  close_after_save_ = false;
  state_.in_editor = true;
  SyncLockFlags();
  RenderEditorPreviewNow();
  EmitState();
  if (callbacks_.on_request_subview) {
    callbacks_.on_request_subview(3);
  }
  return true;
}

void SkinsSettingsController::CancelPendingDraftAction() {
  if (state_.pending_draft_action.kind == SkinPendingDraftActionKind::kNone)
    return;
  state_.pending_draft_action = {};
  close_after_save_ = false;
  EmitState();
}

bool SkinsSettingsController::ConfirmSaveAndBackToCatalog() {
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  if (!state_.draft.has_value() || state_.shared_readonly) {
    return false;
  }
  state_.pending_draft_action = {};
  close_after_save_ = true;
  if (!SaveOnly()) {
    close_after_save_ = false;
    return false;
  }
  return true;
}

bool SkinsSettingsController::ConfirmDiscardPendingDraftAction() {
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  const SkinPendingDraftAction action = state_.pending_draft_action;
  state_.pending_draft_action = {};
  close_after_save_ = false;
  switch (action.kind) {
    case SkinPendingDraftActionKind::kBackToCatalog:
      CloseEditorToCatalog();
      SetStatus("ok", "discarded", "", true);
      EmitState();
      return true;
    case SkinPendingDraftActionKind::kCreateNew:
      return CreateNewSkinImpl();
    case SkinPendingDraftActionKind::kOpenSkin:
      return OpenSkinForEditImpl(action.skin_id);
    case SkinPendingDraftActionKind::kImportFile:
      return ImportFromFileImpl(action.file_path, /*allow_into_editor=*/false);
    case SkinPendingDraftActionKind::kDeleteSkin:
      CloseEditorToCatalog();
      return RequestDeleteSkin(action.skin_id);
    case SkinPendingDraftActionKind::kNone:
    default:
      return false;
  }
}

void SkinsSettingsController::CloseEditorToCatalog() {
  apng_.Pause();
  ReleaseCoordinatorDraft();
  state_.pending_draft_action = {};
  close_after_save_ = false;
  state_.draft.reset();
  state_.in_editor = false;
  state_.shared_readonly = false;
  state_.editing_dark = false;
  state_.draft_from_ssf = false;
  state_.dark_overrides = DarkOverrideMask{};
  state_.slice_invalid = false;
  state_.slice_error_code.clear();
  state_.editor_error_code.clear();
  state_.editor_error_detail.clear();
  state_.import_warnings.clear();
  state_.preview_has_image = false;
  draft_asset_provider_->Bind(nullptr, true);
  clean_draft_revision_ = 0;
  apng_.Reset();
  SyncApngStateFields();
  SyncDirtyFlag();
  UpdateNeedsApplyFlag();
  if (callbacks_.on_request_subview) {
    callbacks_.on_request_subview(2);
  }
}

bool SkinsSettingsController::CopySharedSkinToUser() {
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  if (!state_.in_editor || !state_.draft.has_value() || !state_.shared_readonly)
    return false;
  state_.draft->skin_id = weasel::GenerateNewSkinId();
  state_.draft->is_new_skin = true;
  state_.draft->copied_from_shared = true;
  state_.draft->expected_saved_revision = 0;
  state_.draft->name += L" Copy";
  state_.shared_readonly = false;
  clean_draft_revision_ = 0;
  state_.draft->BumpRevision();
  draft_asset_provider_->Bind(&(*state_.draft), true);
  EnsureCoordinatorDraft();
  SyncDirtyFlag();
  UpdateNeedsApplyFlag();
  RenderEditorPreviewNow();
  SetStatus("ok", "skin_copied", "", true);
  EmitState();
  return true;
}

bool SkinsSettingsController::ImportFromFile(
    const std::filesystem::path& file_path) {
  if (file_path.empty() || !callbacks_.worker)
    return false;
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  const bool into_existing_editor =
      state_.in_editor && state_.draft.has_value() && !state_.shared_readonly;
  if (!into_existing_editor && HasDirtyDraft()) {
    state_.pending_draft_action = {SkinPendingDraftActionKind::kImportFile,
                                   {},
                                   file_path};
    EmitState();
    return true;
  }
  return ImportFromFileImpl(file_path, into_existing_editor);
}

bool SkinsSettingsController::ImportFromFileImpl(
    const std::filesystem::path& file_path,
    bool allow_into_editor) {
  if (file_path.empty() || !callbacks_.worker)
    return false;
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }

  const bool into_existing_editor = allow_into_editor && state_.in_editor &&
                                    state_.draft.has_value() &&
                                    !state_.shared_readonly;
  if (into_existing_editor && IsSsfExtension(file_path)) {
    SetStatus("warn", "skin_import_ssf_in_editor", "", false);
    EmitState();
    return false;
  }

  const std::string expected_draft_id =
      into_existing_editor ? state_.draft->draft_id : std::string{};
  const std::string expected_skin_id =
      into_existing_editor ? state_.draft->skin_id : std::string{};

  PauseApng();
  auto res = std::make_shared<weasel::SkinImportResult>();
  auto alive = alive_;
  const bool is_ssf = IsSsfExtension(file_path);

  EmitBusy(true, "skins_import");
  EmitState();

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSkinIo,
      [file_path, is_ssf, res]() {
        if (is_ssf) {
          *res = weasel::ImportSsfFile(file_path);
        } else {
          *res = weasel::ImportStandaloneImageFile(
              file_path, weasel::GenerateUniqueAssetFilename());
        }
      },
      [this, alive, file_path, into_existing_editor, expected_draft_id,
       expected_skin_id, res](bool worker_ok) {
        if (!alive || !alive->load())
          return;
        EmitBusy(false, "skins_import");
        if (!worker_ok || !res->ok || res->assets.empty()) {
          SetStatus("error", MapImportErrorToCode(res->error_code),
                    res->diagnostic, false);
          EmitState();
          return;
        }

        if (into_existing_editor) {
          if (!state_.in_editor || !state_.draft.has_value() ||
              state_.shared_readonly ||
              state_.draft->draft_id != expected_draft_id ||
              state_.draft->skin_id != expected_skin_id) {
            SetStatus("warn", "skin_import_discarded", "", false);
            EmitState();
            return;
          }
          const auto& imp = res->assets[0];
          weasel::SkinDraftAsset asset;
          asset.asset_id = MakeUniqueDraftAssetId(*state_.draft);
          asset.filename = weasel::GenerateUniqueAssetFilename();
          asset.source_label = imp.source_label;
          asset.width = imp.width;
          asset.height = imp.height;
          asset.is_new = true;
          asset.is_gallery_only = false;
          asset.is_animated = imp.is_animated;
          asset.frame_count = imp.frame_count;
          asset.first_delay_ms = imp.first_delay_ms;
          asset.frame_delays_ms = imp.frame_delays_ms;
          asset.png_bytes = imp.png_bytes;
          asset.content_revision =
              weasel::ComputeAssetContentRevision(asset.png_bytes);
          state_.draft->assets.push_back(std::move(asset));
          for (const auto& w : res->warnings) {
            state_.import_warnings.push_back(w);
          }
          MarkDraftMutated(/*bump_asset_epoch=*/true);
          SetStatus("ok", "asset_imported", "", true);
          EmitState();
          return;
        }

        apng_.Pause();
        ReleaseCoordinatorDraft();
        state_.pending_draft_action = {};
        close_after_save_ = false;
        ClearPendingDelete();
        weasel::SkinDraft draft = weasel::CreateDraftFromImport(
            *res, FilenameStemDisplay(file_path));
        if (draft.draft_id.empty()) {
          draft.draft_id = MakeLocalDraftId();
        }
        state_.draft = std::move(draft);
        state_.in_editor = true;
        state_.shared_readonly = false;
        state_.editing_dark = false;
        state_.draft_from_ssf = res->ssf_plan.has_value();
        state_.preview_dark = false;
        state_.selected_sprite_index = 0;
        state_.dark_overrides = RecomputeDarkOverrideMask(*state_.draft);
        state_.import_warnings = res->warnings;
        clean_draft_revision_ = 0;
        draft_asset_provider_->Bind(&(*state_.draft), true);
        EnsureCoordinatorDraft();
        ValidateDraftSlice();
        ConfigureApngFromDraft();
        UpdateNeedsApplyFlag();
        SyncDirtyFlag();
        RenderEditorPreviewNow();
        SetStatus("ok", "skin_imported", "", true);
        EmitState();
        if (callbacks_.on_request_subview) {
          callbacks_.on_request_subview(3);
        }
      },
      /*exclusive=*/true);

  if (submitted != SettingsSubmitResult::kAccepted) {
    EmitBusy(false, "skins_import");
    return false;
  }
  return true;
}

void SkinsSettingsController::SetDropHoverState(
    bool active,
    const std::filesystem::path& path) {
  const std::wstring name =
      active ? path.filename().wstring() : std::wstring{};
  if (state_.drop_active == active && state_.drop_preview_filename == name)
    return;
  state_.drop_active = active;
  state_.drop_preview_filename = name;
  EmitState();
}

void SkinsSettingsController::RequestClearToPureColor() {
  if (!CanTouchWeaselTarget())
    return;
  state_.pending_delete_skin_id.clear();
  state_.clear_confirm_open = true;
  EmitState();
}

void SkinsSettingsController::CancelClearToPureColor() {
  if (!state_.clear_confirm_open)
    return;
  state_.clear_confirm_open = false;
  EmitState();
}

bool SkinsSettingsController::ConfirmClearToPureColor() {
  state_.clear_confirm_open = false;
  if (!CanTouchWeaselTarget() || !callbacks_.worker || !callbacks_.rime) {
    EmitState();
    return false;
  }
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }

  PauseApng();
  ClearPendingDelete();
  struct ClearOut {
    bool drifted = false;
    weasel::SkinDeployResult dep;
    weasel::FileHashSnapshot new_yaml_snap;
    std::string new_yaml_sha256;
  };
  const weasel::FileHashSnapshot expected =
      has_custom_yaml_snapshot_
          ? custom_yaml_snapshot_
          : weasel::ReadWeaselCustomYamlSnapshot(callbacks_.bound_user_dir.path);
  const UserDirectoryResolution bound = callbacks_.bound_user_dir;
  auto resolve_live = callbacks_.resolve_live_user_dir;
  const std::filesystem::path user_dir = bound.path;
  auto out = std::make_shared<ClearOut>();
  auto alive = alive_;
  SettingsRime* rime = callbacks_.rime;

  EmitBusy(true, "skins_clear");
  SetStatus("busy", "clearing", "", true);
  EmitState();

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSkinDeploy,
      [rime, bound, resolve_live, user_dir, expected, out]() {
        if (IsUserDirDriftedOnWorker(resolve_live, bound)) {
          out->drifted = true;
          return;
        }
        out->dep = rime->DeploySkin(std::string(), expected);
        const bool ok =
            out->dep.status == weasel::SkinDeployStatus::kOk ||
            out->dep.status == weasel::SkinDeployStatus::kSavedPendingReload;
        if (ok) {
          out->new_yaml_snap = ReadTargetFileSnapshot(
              user_dir / L"weasel.custom.yaml", nullptr, &out->new_yaml_sha256);
        }
      },
      [this, alive, out](bool /*worker_ok*/) {
        if (!alive || !alive->load())
          return;
        EmitBusy(false, "skins_clear");
        if (out->drifted) {
          state_.drift_locked = true;
          SyncLockFlags();
          SetStatus("error", "user_dir_changed", "", false);
          EmitState();
          return;
        }
        const ConfigTarget target = WeaselConfigTarget();
        if (out->dep.status == weasel::SkinDeployStatus::kRecoveryRequired) {
          if (callbacks_.coordinator) {
            callbacks_.coordinator->MarkRecoveryRequired(
                target, out->dep.backup_path.wstring());
          }
          SyncLockFlags();
          SetStatus("recovery", "recovery_required", out->dep.diagnostic,
                    false);
          EmitState();
          return;
        }
        if (out->dep.status == weasel::SkinDeployStatus::kConflict) {
          active_draft_token_.clear();
          last_weasel_revision_.clear();
          if (callbacks_.coordinator)
            callbacks_.coordinator->InvalidateTarget(target);
          state_.conflict_reload_required = true;
          SyncLockFlags();
          SetStatus("warn", "conflict", out->dep.diagnostic, false);
          EmitState();
          return;
        }
        const bool ok =
            out->dep.status == weasel::SkinDeployStatus::kOk ||
            out->dep.status == weasel::SkinDeployStatus::kSavedPendingReload;
        if (ok) {
          ClearPendingDelete();
          state_.active_skin_id.clear();
          state_.applied_skin_revision = 0;
          state_.reload_pending =
              (out->dep.status == weasel::SkinDeployStatus::kSavedPendingReload);
          if (out->new_yaml_snap.state != weasel::FileHashState::kReadError &&
              (out->new_yaml_snap.state != weasel::FileHashState::kPresent ||
               !out->new_yaml_sha256.empty())) {
            custom_yaml_snapshot_ = out->new_yaml_snap;
            custom_yaml_sha256_ = out->new_yaml_sha256;
            has_custom_yaml_snapshot_ = true;
            if (callbacks_.coordinator) {
              DocumentRevision doc_rev;
              if (callbacks_.coordinator->IssueRevision(
                      target, custom_yaml_snapshot_, custom_yaml_sha256_, 0,
                      &doc_rev)) {
                last_weasel_revision_ = doc_rev.token;
              }
            }
          } else if (out->dep.new_file_hash != 0) {
            has_custom_yaml_snapshot_ = false;
            custom_yaml_sha256_.clear();
            last_weasel_revision_.clear();
          }
          for (auto& item : state_.catalog) {
            item.entry.active = false;
          }
          UpdateNeedsApplyFlag();
          SetStatus(state_.reload_pending ? "warn" : "ok",
                    SkinDeployCode(out->dep.status, true), "", true);
          EmitState();
          if (callbacks_.on_skin_deploy_committed) {
            callbacks_.on_skin_deploy_committed();
          }
          return;
        }
        SetStatus("error", SkinDeployCode(out->dep.status, true),
                  out->dep.diagnostic, false);
        EmitState();
      },
      /*exclusive=*/true);

  if (submitted != SettingsSubmitResult::kAccepted) {
    EmitBusy(false, "skins_clear");
    return false;
  }
  return true;
}

bool SkinsSettingsController::RequestDeleteSkin(const std::string& skin_id) {
  if (!weasel::IsValidSkinId(skin_id))
    return false;
  auto it = std::find_if(state_.catalog.begin(), state_.catalog.end(),
                         [&](const SkinCatalogItemView& v) {
                           return v.entry.skin_id == skin_id;
                         });
  if (it == state_.catalog.end())
    return false;
  if (it->entry.shared) {
    SetStatus("warn", "skin_readonly_shared", "", false);
    EmitState();
    return false;
  }
  if (HasDirtyDraft() && state_.draft.has_value() &&
      state_.draft->skin_id == skin_id) {
    state_.clear_confirm_open = false;
    ClearPendingDelete();
    state_.pending_draft_action = {SkinPendingDraftActionKind::kDeleteSkin,
                                   skin_id,
                                   {}};
    EmitState();
    return true;
  }
  state_.clear_confirm_open = false;
  state_.pending_delete_skin_id = skin_id;
  state_.pending_delete_skin_name = it->entry.display_name;
  state_.pending_delete_is_active = (skin_id == state_.active_skin_id);
  EmitState();
  return true;
}

void SkinsSettingsController::CancelDeleteSkin() {
  if (state_.pending_delete_skin_id.empty())
    return;
  ClearPendingDelete();
  EmitState();
}

bool SkinsSettingsController::ConfirmDeleteSkin() {
  const std::string skin_id = state_.pending_delete_skin_id;
  const bool staged_was_active = state_.pending_delete_is_active;
  if (skin_id.empty() || !callbacks_.worker || !callbacks_.rime) {
    ClearPendingDelete();
    EmitState();
    return false;
  }
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  auto it = std::find_if(state_.catalog.begin(), state_.catalog.end(),
                         [&](const SkinCatalogItemView& v) {
                           return v.entry.skin_id == skin_id;
                         });
  if (it == state_.catalog.end() || it->entry.shared) {
    ClearPendingDelete();
    SetStatus("warn", "skin_delete_state_changed", "", false);
    EmitState();
    return false;
  }
  if (HasDirtyDraft() && state_.draft.has_value() &&
      state_.draft->skin_id == skin_id) {
    ClearPendingDelete();
    state_.pending_draft_action = {SkinPendingDraftActionKind::kDeleteSkin,
                                   skin_id,
                                   {}};
    EmitState();
    return false;
  }
  const bool live_active = (skin_id == state_.active_skin_id);
  if (live_active != staged_was_active) {
    ClearPendingDelete();
    SetStatus("warn", "skin_delete_state_changed", "", false);
    preserve_status_on_next_refresh_ = true;
    EmitState();
    Refresh(/*reconcile_recovery=*/false);
    return false;
  }
  if (live_active && !CanTouchWeaselTarget()) {
    ClearPendingDelete();
    EmitState();
    return false;
  }
  ClearPendingDelete();
  PauseApng();

  struct DeleteOut {
    bool drifted = false;
    bool state_check_failed = false;
    bool state_changed = false;
    bool clear_attempted = false;
    weasel::SkinDeployResult clear_res;
    weasel::FileHashSnapshot new_yaml_snap;
    std::string new_yaml_sha256;
    bool recycled = false;
    std::string recycle_err;
  };
  auto out = std::make_shared<DeleteOut>();
  auto alive = alive_;
  const UserDirectoryResolution bound = callbacks_.bound_user_dir;
  auto resolve_live = callbacks_.resolve_live_user_dir;
  const std::filesystem::path user_dir = bound.path;
  const weasel::FileHashSnapshot expected =
      has_custom_yaml_snapshot_
          ? custom_yaml_snapshot_
          : weasel::ReadWeaselCustomYamlSnapshot(user_dir);
  auto recycle_fn = callbacks_.recycle_skin_dir;
  SettingsRime* rime = callbacks_.rime;

  EmitBusy(true, "skins_delete");
  EmitState();

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSkinDeploy,
      [rime, bound, resolve_live, user_dir, skin_id, live_active, expected,
       recycle_fn, out]() {
        if (IsUserDirDriftedOnWorker(resolve_live, bound)) {
          out->drifted = true;
          return;
        }
        const AppearanceSnapshot live_app = rime->ReadAppearance();
        if (!live_app.valid) {
          out->state_check_failed = true;
          return;
        }
        const bool worker_is_active = (live_app.active_skin_id == skin_id);
        if (worker_is_active != live_active) {
          out->state_changed = true;
          return;
        }
        if (worker_is_active) {
          out->clear_attempted = true;
          out->clear_res = rime->DeploySkin(std::string(), expected);
          const bool cleared =
              out->clear_res.status == weasel::SkinDeployStatus::kOk ||
              out->clear_res.status ==
                  weasel::SkinDeployStatus::kSavedPendingReload;
          if (!cleared)
            return;
          out->new_yaml_snap = ReadTargetFileSnapshot(
              user_dir / L"weasel.custom.yaml", nullptr, &out->new_yaml_sha256);
        }
        if (IsUserDirDriftedOnWorker(resolve_live, bound)) {
          out->drifted = true;
          return;
        }
        out->recycled = recycle_fn(user_dir, skin_id, &out->recycle_err);
      },
      [this, alive, skin_id, out](bool /*ok*/) {
        if (!alive || !alive->load())
          return;
        EmitBusy(false, "skins_delete");
        if (out->drifted) {
          state_.drift_locked = true;
          SyncLockFlags();
          SetStatus("error", "user_dir_changed", "", false);
          EmitState();
          return;
        }
        if (out->state_changed) {
          SetStatus("warn", "skin_delete_state_changed", "", false);
          pending_post_drain_refresh_ = true;
          preserve_status_on_next_refresh_ = true;
          EmitState();
          return;
        }
        if (out->state_check_failed) {
          SetStatus("error", "skin_delete_failed", "", false);
          EmitState();
          return;
        }
        if (out->clear_attempted) {
          const ConfigTarget target = WeaselConfigTarget();
          if (out->clear_res.status ==
              weasel::SkinDeployStatus::kRecoveryRequired) {
            if (callbacks_.coordinator) {
              callbacks_.coordinator->MarkRecoveryRequired(
                  target, out->clear_res.backup_path.wstring());
            }
            SyncLockFlags();
            SetStatus("recovery", "recovery_required",
                      out->clear_res.diagnostic, false);
            EmitState();
            return;
          }
          if (out->clear_res.status == weasel::SkinDeployStatus::kConflict) {
            active_draft_token_.clear();
            last_weasel_revision_.clear();
            if (callbacks_.coordinator)
              callbacks_.coordinator->InvalidateTarget(target);
            state_.conflict_reload_required = true;
            SyncLockFlags();
            SetStatus("warn", "conflict", out->clear_res.diagnostic, false);
            EmitState();
            return;
          }
          const bool cleared =
              out->clear_res.status == weasel::SkinDeployStatus::kOk ||
              out->clear_res.status ==
                  weasel::SkinDeployStatus::kSavedPendingReload;
          if (!cleared) {
            SetStatus("error", SkinDeployCode(out->clear_res.status, true),
                      out->clear_res.diagnostic, false);
            EmitState();
            return;
          }
          state_.active_skin_id.clear();
          state_.applied_skin_revision = 0;
          if (out->new_yaml_snap.state != weasel::FileHashState::kReadError &&
              (out->new_yaml_snap.state != weasel::FileHashState::kPresent ||
               !out->new_yaml_sha256.empty())) {
            custom_yaml_snapshot_ = out->new_yaml_snap;
            custom_yaml_sha256_ = out->new_yaml_sha256;
            has_custom_yaml_snapshot_ = true;
            if (callbacks_.coordinator) {
              DocumentRevision doc_rev;
              if (callbacks_.coordinator->IssueRevision(
                      target, custom_yaml_snapshot_, custom_yaml_sha256_, 0,
                      &doc_rev)) {
                last_weasel_revision_ = doc_rev.token;
              }
            }
          } else {
            has_custom_yaml_snapshot_ = false;
            custom_yaml_sha256_.clear();
            last_weasel_revision_.clear();
          }
          if (callbacks_.on_skin_deploy_committed) {
            callbacks_.on_skin_deploy_committed();
          }
        }
        if (!out->recycled) {
          SetStatus("error",
                    out->recycle_err.empty() ? "skin_delete_failed"
                                             : out->recycle_err,
                    "", false);
          EmitState();
          return;
        }
        state_.catalog.erase(
            std::remove_if(state_.catalog.begin(), state_.catalog.end(),
                           [&](const SkinCatalogItemView& v) {
                             return v.entry.skin_id == skin_id;
                           }),
            state_.catalog.end());
        if (state_.draft.has_value() && state_.draft->skin_id == skin_id) {
          CloseEditorToCatalog();
        }
        SetStatus("ok", "skin_recycled", "", true);
        EmitState();
      },
      /*exclusive=*/true);

  if (submitted != SettingsSubmitResult::kAccepted) {
    EmitBusy(false, "skins_delete");
    return false;
  }
  return true;
}

bool SkinsSettingsController::RequestApplySkin(const std::string& skin_id) {
  return ExecuteSkinSaveAndMaybeDeploy(/*save_first=*/false, skin_id);
}

bool SkinsSettingsController::ApplyActiveDraft() {
  if (!state_.draft.has_value() || state_.draft->is_new_skin) {
    SetStatus("warn", "skin_invalid_draft", "", false);
    EmitState();
    return false;
  }
  return ExecuteSkinSaveAndMaybeDeploy(/*save_first=*/false,
                                       state_.draft->skin_id);
}

bool SkinsSettingsController::SaveOnly() {
  if (!CanMutateEditor() || !callbacks_.worker)
    return false;
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  std::string err_code;
  std::string err_detail;
  if (!ValidateDraftForSave(&err_code, &err_detail)) {
    state_.editor_error_code = err_code;
    state_.editor_error_detail = err_detail;
    SetStatus("warn", err_code, err_detail, false);
    EmitState();
    return false;
  }

  PauseApng();
  ClearPendingDelete();
  const weasel::SkinDraft draft_copy = *state_.draft;
  const uint64_t submitted_rev = draft_copy.draft_revision;
  const std::string expected_draft_id = draft_copy.draft_id;
  const UserDirectoryResolution bound = callbacks_.bound_user_dir;
  auto resolve_live = callbacks_.resolve_live_user_dir;
  const std::filesystem::path user_dir = bound.path;
  struct SaveOut {
    bool drifted = false;
    weasel::SkinPublishResult pub;
  };
  auto out = std::make_shared<SaveOut>();
  auto alive = alive_;

  EmitBusy(true, "skins_save");
  SetStatus("busy", "saving", "", true);
  EmitState();

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSkinIo,
      [bound, resolve_live, user_dir, draft_copy, out]() {
        if (IsUserDirDriftedOnWorker(resolve_live, bound)) {
          out->drifted = true;
          return;
        }
        out->pub = weasel::PublishSkin(user_dir, draft_copy);
      },
      [this, alive, expected_draft_id, submitted_rev, out](bool /*ok*/) {
        if (!alive || !alive->load())
          return;
        EmitBusy(false, "skins_save");
        if (out->drifted) {
          close_after_save_ = false;
          state_.drift_locked = true;
          SyncLockFlags();
          SetStatus("error", "user_dir_changed", "", false);
          EmitState();
          return;
        }
        if (out->pub.status != weasel::SkinStoreStatus::kOk) {
          close_after_save_ = false;
          const std::string code =
              (out->pub.status == weasel::SkinStoreStatus::kConflict)
                  ? "skin_conflict"
                  : (out->pub.status == weasel::SkinStoreStatus::kInvalidDraft
                         ? "skin_invalid_draft"
                         : "skin_save_failed");
          SetStatus("error", code, out->pub.diagnostic, false);
          EmitState();
          return;
        }
        ClearPendingDelete();
        bool clean_saved = false;
        if (state_.draft.has_value() &&
            state_.draft->draft_id == expected_draft_id) {
          state_.draft->is_new_skin = false;
          state_.draft->copied_from_shared = false;
          state_.draft->skin_id = out->pub.skin_id;
          state_.draft->expected_saved_revision = out->pub.saved_revision;
          for (auto& item : state_.catalog) {
            if (item.entry.skin_id == out->pub.skin_id) {
              item.entry.saved_revision = out->pub.saved_revision;
              item.entry.display_name = state_.draft->name;
              item.entry.author = state_.draft->author;
            }
          }
          if (state_.draft->draft_revision == submitted_rev) {
            clean_draft_revision_ = submitted_rev;
            ReleaseCoordinatorDraft();
            SyncDirtyFlag();
            clean_saved = true;
          }
        }
        const bool should_close = close_after_save_;
        close_after_save_ = false;
        if (should_close && clean_saved) {
          CloseEditorToCatalog();
          SetStatus("ok", "skin_saved", "", true);
          pending_post_drain_refresh_ = true;
          preserve_status_on_next_refresh_ = true;
          EmitState();
          return;
        }
        UpdateNeedsApplyFlag();
        SetStatus("ok", "skin_saved", "", true);
        EmitState();
      },
      /*exclusive=*/true);

  if (submitted != SettingsSubmitResult::kAccepted) {
    EmitBusy(false, "skins_save");
    return false;
  }
  return true;
}

bool SkinsSettingsController::SaveAndApply() {
  if (!CanMutateEditor())
    return false;
  return ExecuteSkinSaveAndMaybeDeploy(/*save_first=*/true, {});
}

bool SkinsSettingsController::ExecuteSkinSaveAndMaybeDeploy(
    bool save_first,
    const std::string& explicit_target_id) {
  if (!CanTouchWeaselTarget() || !callbacks_.worker || !callbacks_.rime)
    return false;
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }

  std::optional<weasel::SkinDraft> draft_copy;
  uint64_t submitted_rev = 0;
  std::string expected_draft_id;
  if (save_first) {
    std::string err_code;
    std::string err_detail;
    if (!ValidateDraftForSave(&err_code, &err_detail)) {
      state_.editor_error_code = err_code;
      state_.editor_error_detail = err_detail;
      SetStatus("warn", err_code, err_detail, false);
      EmitState();
      return false;
    }
    draft_copy = *state_.draft;
    submitted_rev = draft_copy->draft_revision;
    expected_draft_id = draft_copy->draft_id;
  } else if (!weasel::IsValidSkinId(explicit_target_id)) {
    SetStatus("warn", "skin_invalid_draft", "", false);
    EmitState();
    return false;
  }

  PauseApng();
  ClearPendingDelete();
  struct SaveDeployOut {
    bool drifted = false;
    bool publish_attempted = false;
    weasel::SkinPublishResult pub;
    bool deploy_attempted = false;
    weasel::SkinDeployResult dep;
    weasel::FileHashSnapshot new_yaml_snap;
    std::string new_yaml_sha256;
    std::string target_skin_id;
    uint64_t target_saved_rev = 0;
    std::string pre_error;
  };
  auto out = std::make_shared<SaveDeployOut>();
  auto alive = alive_;
  const UserDirectoryResolution bound = callbacks_.bound_user_dir;
  auto resolve_live = callbacks_.resolve_live_user_dir;
  const std::filesystem::path user_dir = bound.path;
  const std::filesystem::path shared_dir = callbacks_.shared_dir;
  const weasel::FileHashSnapshot expected_yaml =
      has_custom_yaml_snapshot_
          ? custom_yaml_snapshot_
          : weasel::ReadWeaselCustomYamlSnapshot(user_dir);
  SettingsRime* rime = callbacks_.rime;

  EmitBusy(true, save_first ? "skins_save_apply" : "skins_apply");
  SetStatus("busy", "applying", "", true);
  EmitState();

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSkinDeploy,
      [rime, bound, resolve_live, user_dir, shared_dir, save_first, draft_copy,
       explicit_target_id, expected_yaml, out]() {
        if (IsUserDirDriftedOnWorker(resolve_live, bound)) {
          out->drifted = true;
          return;
        }
        if (save_first && draft_copy.has_value()) {
          out->publish_attempted = true;
          out->pub = weasel::PublishSkin(user_dir, *draft_copy);
          if (out->pub.status != weasel::SkinStoreStatus::kOk)
            return;
          out->target_skin_id = out->pub.skin_id;
          out->target_saved_rev = out->pub.saved_revision;
        } else {
          weasel::SkinCatalogEntry entry;
          if (!weasel::ValidateSkinInCatalog(user_dir, shared_dir,
                                             explicit_target_id, &entry)) {
            out->pre_error = (entry.diagnostic_code == "not_found")
                                 ? "skin_not_found"
                                 : "skin_invalid_draft";
            return;
          }
          out->target_skin_id = explicit_target_id;
          out->target_saved_rev = entry.saved_revision;
        }
        if (IsUserDirDriftedOnWorker(resolve_live, bound)) {
          out->drifted = true;
          return;
        }
        out->deploy_attempted = true;
        out->dep = rime->DeploySkin(out->target_skin_id, expected_yaml);
        const bool ok =
            out->dep.status == weasel::SkinDeployStatus::kOk ||
            out->dep.status == weasel::SkinDeployStatus::kSavedPendingReload;
        if (ok) {
          out->new_yaml_snap = ReadTargetFileSnapshot(
              user_dir / L"weasel.custom.yaml", nullptr, &out->new_yaml_sha256);
        }
      },
      [this, alive, save_first, expected_draft_id, submitted_rev,
       out](bool /*ok*/) {
        if (!alive || !alive->load())
          return;
        EmitBusy(false, save_first ? "skins_save_apply" : "skins_apply");

        if (out->publish_attempted &&
            out->pub.status == weasel::SkinStoreStatus::kOk &&
            state_.draft.has_value() &&
            state_.draft->draft_id == expected_draft_id) {
          state_.draft->is_new_skin = false;
          state_.draft->copied_from_shared = false;
          state_.draft->skin_id = out->pub.skin_id;
          state_.draft->expected_saved_revision = out->pub.saved_revision;
          if (state_.draft->draft_revision == submitted_rev) {
            clean_draft_revision_ = submitted_rev;
            ReleaseCoordinatorDraft();
            SyncDirtyFlag();
          }
        }

        if (out->drifted) {
          state_.drift_locked = true;
          SyncLockFlags();
          SetStatus("error", "user_dir_changed", "", false);
          EmitState();
          return;
        }
        if (!out->pre_error.empty()) {
          SetStatus("error", out->pre_error, "", false);
          EmitState();
          return;
        }
        if (out->publish_attempted &&
            out->pub.status != weasel::SkinStoreStatus::kOk) {
          const std::string code =
              (out->pub.status == weasel::SkinStoreStatus::kConflict)
                  ? "skin_conflict"
                  : (out->pub.status == weasel::SkinStoreStatus::kInvalidDraft
                         ? "skin_invalid_draft"
                         : "skin_save_failed");
          SetStatus("error", code, out->pub.diagnostic, false);
          EmitState();
          return;
        }

        const ConfigTarget target = WeaselConfigTarget();
        if (out->dep.status == weasel::SkinDeployStatus::kRecoveryRequired) {
          if (callbacks_.coordinator) {
            callbacks_.coordinator->MarkRecoveryRequired(
                target, out->dep.backup_path.wstring());
          }
          SyncLockFlags();
          SetStatus("recovery", "recovery_required", out->dep.diagnostic,
                    false);
          EmitState();
          return;
        }
        if (out->dep.status == weasel::SkinDeployStatus::kConflict) {
          active_draft_token_.clear();
          last_weasel_revision_.clear();
          if (callbacks_.coordinator)
            callbacks_.coordinator->InvalidateTarget(target);
          state_.conflict_reload_required = true;
          SyncLockFlags();
          SetStatus("warn",
                    save_first ? "skin_saved_deploy_conflict" : "conflict",
                    out->dep.diagnostic, false);
          EmitState();
          return;
        }

        const bool applied_live =
            (out->dep.status == weasel::SkinDeployStatus::kOk);
        const bool ok =
            applied_live ||
            (out->dep.status == weasel::SkinDeployStatus::kSavedPendingReload);
        if (ok) {
          ClearPendingDelete();
          if (out->new_yaml_snap.state != weasel::FileHashState::kReadError &&
              (out->new_yaml_snap.state != weasel::FileHashState::kPresent ||
               !out->new_yaml_sha256.empty())) {
            custom_yaml_snapshot_ = out->new_yaml_snap;
            custom_yaml_sha256_ = out->new_yaml_sha256;
            has_custom_yaml_snapshot_ = true;
            if (callbacks_.coordinator) {
              DocumentRevision doc_rev;
              if (callbacks_.coordinator->IssueRevision(
                      target, custom_yaml_snapshot_, custom_yaml_sha256_, 0,
                      &doc_rev)) {
                last_weasel_revision_ = doc_rev.token;
              }
            }
          } else if (out->dep.new_file_hash != 0) {
            has_custom_yaml_snapshot_ = false;
            custom_yaml_sha256_.clear();
            last_weasel_revision_.clear();
          }
          state_.active_skin_id = out->target_skin_id;
          if (applied_live) {
            state_.applied_skin_revision = out->target_saved_rev;
          }
          state_.reload_pending = !applied_live;
          for (auto& item : state_.catalog) {
            item.entry.active = (item.entry.skin_id == out->target_skin_id);
            if (out->publish_attempted &&
                item.entry.skin_id == out->target_skin_id &&
                state_.draft.has_value() &&
                state_.draft->skin_id == out->target_skin_id) {
              item.entry.saved_revision = out->target_saved_rev;
              item.entry.display_name = state_.draft->name;
              item.entry.author = state_.draft->author;
            }
          }
          UpdateNeedsApplyFlag();
          SetStatus(applied_live ? "ok" : "warn",
                    SkinDeployCode(out->dep.status, false), "", true);
          EmitState();
          if (callbacks_.on_skin_deploy_committed) {
            callbacks_.on_skin_deploy_committed();
          }
          return;
        }
        UpdateNeedsApplyFlag();
        SetStatus("error",
                  save_first ? "skin_saved_deploy_failed"
                             : SkinDeployCode(out->dep.status, false),
                  out->dep.diagnostic, false);
        EmitState();
      },
      /*exclusive=*/true);

  if (submitted != SettingsSubmitResult::kAccepted) {
    EmitBusy(false, save_first ? "skins_save_apply" : "skins_apply");
    return false;
  }
  return true;
}

bool SkinsSettingsController::DiscardDraft() {
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  CloseEditorToCatalog();
  SetStatus("ok", "discarded", "", true);
  EmitState();
  return true;
}

bool SkinsSettingsController::BackToCatalog() {
  if (IsBusyNow()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  if (HasDirtyDraft()) {
    state_.pending_draft_action = {SkinPendingDraftActionKind::kBackToCatalog,
                                   {},
                                   {}};
    EmitState();
    return true;
  }
  CloseEditorToCatalog();
  EmitState();
  return true;
}

void SkinsSettingsController::SetName(const std::wstring& name) {
  if (!CanMutateEditor())
    return;
  std::wstring trimmed = name;
  if (trimmed.size() > weasel::kSkinMetadataMaxChars)
    trimmed.resize(weasel::kSkinMetadataMaxChars);
  state_.draft->name = std::move(trimmed);
  MarkDraftMutated();
}

void SkinsSettingsController::SetAuthor(const std::wstring& author) {
  if (!CanMutateEditor())
    return;
  std::wstring trimmed = author;
  if (trimmed.size() > weasel::kSkinMetadataMaxChars)
    trimmed.resize(weasel::kSkinMetadataMaxChars);
  state_.draft->author = std::move(trimmed);
  MarkDraftMutated();
}

void SkinsSettingsController::SetEditingDark(bool dark) {
  if (!state_.in_editor || state_.editing_dark == dark)
    return;
  state_.editing_dark = dark;
  state_.preview_dark = dark;
  ConfigureApngFromDraft();
  RenderEditorPreviewNow();
  EmitState();
}

void SkinsSettingsController::SetBackgroundAsset(const std::string& asset_id) {
  if (!CanMutateEditor())
    return;
  const auto* a = FindAssetById(*state_.draft, asset_id);
  if (!a)
    return;
  ActiveVariant().background_image = a->filename;
  if (state_.editing_dark)
    state_.dark_overrides.bg_asset = true;
  MarkDraftMutated(/*bump_asset_epoch=*/false);
}

void SkinsSettingsController::ClearBackground() {
  if (!CanMutateEditor())
    return;
  ActiveVariant().background_image.clear();
  if (state_.editing_dark)
    state_.dark_overrides.bg_asset = true;
  MarkDraftMutated(/*bump_asset_epoch=*/false);
}

void SkinsSettingsController::SetBackgroundMode(weasel::SkinBgMode mode) {
  if (!CanMutateEditor())
    return;
  ActiveVariant().background_mode = mode;
  if (state_.editing_dark)
    state_.dark_overrides.bg_mode = true;
  MarkDraftMutated();
}

void SkinsSettingsController::SetBackgroundSlice(int left,
                                                 int top,
                                                 int right,
                                                 int bottom) {
  if (!CanMutateEditor())
    return;
  const int max_dim = static_cast<int>(weasel::kSkinImageMaxDimension);
  ActiveVariant().background_slice = {
      std::clamp(left, 0, max_dim), std::clamp(top, 0, max_dim),
      std::clamp(right, 0, max_dim), std::clamp(bottom, 0, max_dim)};
  if (state_.editing_dark)
    state_.dark_overrides.bg_slice = true;
  MarkDraftMutated();
}

void SkinsSettingsController::SetBackgroundRepeat(weasel::SkinBgRepeat rx,
                                                  weasel::SkinBgRepeat ry) {
  if (!CanMutateEditor())
    return;
  ActiveVariant().background_repeat_x = rx;
  ActiveVariant().background_repeat_y = ry;
  if (state_.editing_dark)
    state_.dark_overrides.bg_repeat = true;
  MarkDraftMutated();
}

void SkinsSettingsController::SetBackgroundPadding(int left,
                                                   int top,
                                                   int right,
                                                   int bottom) {
  if (!CanMutateEditor())
    return;
  ActiveVariant().background_padding = {
      std::clamp(left, weasel::kSkinPaddingMin, weasel::kSkinPaddingMax),
      std::clamp(top, weasel::kSkinPaddingMin, weasel::kSkinPaddingMax),
      std::clamp(right, weasel::kSkinPaddingMin, weasel::kSkinPaddingMax),
      std::clamp(bottom, weasel::kSkinPaddingMin, weasel::kSkinPaddingMax)};
  if (state_.editing_dark)
    state_.dark_overrides.bg_pad = true;
  MarkDraftMutated();
}

void SkinsSettingsController::AddSpriteSlot() {
  if (!CanMutateEditor())
    return;
  auto& sprites = ActiveVariant().sprites;
  if (sprites.size() >= weasel::kSkinMaxSprites)
    return;
  sprites.push_back(weasel::SkinSpriteSpec{});
  state_.selected_sprite_index = static_cast<int>(sprites.size() - 1u);
  if (state_.editing_dark)
    state_.dark_overrides.sprites = true;
  MarkDraftMutated();
}

void SkinsSettingsController::SelectSpriteSlot(int index) {
  if (!state_.in_editor || !state_.draft.has_value())
    return;
  const int count = static_cast<int>(ActiveVariant().sprites.size());
  if (count <= 0) {
    state_.selected_sprite_index = 0;
  } else {
    state_.selected_sprite_index = std::clamp(index, 0, count - 1);
  }
  EmitState();
}

void SkinsSettingsController::RemoveSpriteSlot(int index) {
  if (!CanMutateEditor())
    return;
  auto& sprites = ActiveVariant().sprites;
  if (index < 0 || static_cast<size_t>(index) >= sprites.size())
    return;
  sprites.erase(sprites.begin() + index);
  if (sprites.empty()) {
    state_.selected_sprite_index = 0;
  } else if (state_.selected_sprite_index >= static_cast<int>(sprites.size())) {
    state_.selected_sprite_index = static_cast<int>(sprites.size() - 1u);
  }
  if (state_.editing_dark)
    state_.dark_overrides.sprites = true;
  MarkDraftMutated();
}

void SkinsSettingsController::SetSpriteAsset(const std::string& asset_id) {
  if (!CanMutateEditor())
    return;
  const auto* a = FindAssetById(*state_.draft, asset_id);
  if (!a)
    return;
  auto& sprites = ActiveVariant().sprites;
  if (sprites.empty()) {
    sprites.push_back(weasel::SkinSpriteSpec{});
    state_.selected_sprite_index = 0;
  }
  const size_t idx =
      static_cast<size_t>(std::clamp(state_.selected_sprite_index, 0,
                                     static_cast<int>(sprites.size() - 1u)));
  sprites[idx].image = a->filename;
  if (state_.editing_dark) {
    if (idx == 0)
      state_.dark_overrides.sp_asset = true;
    else
      state_.dark_overrides.sprites = true;
  }
  MarkDraftMutated();
}

void SkinsSettingsController::ClearSpriteAsset() {
  if (!CanMutateEditor())
    return;
  auto& sprites = ActiveVariant().sprites;
  if (sprites.empty())
    return;
  const size_t idx =
      static_cast<size_t>(std::clamp(state_.selected_sprite_index, 0,
                                     static_cast<int>(sprites.size() - 1u)));
  sprites[idx].image.clear();
  if (state_.editing_dark) {
    if (idx == 0)
      state_.dark_overrides.sp_asset = true;
    else
      state_.dark_overrides.sprites = true;
  }
  MarkDraftMutated();
}

void SkinsSettingsController::SetSpriteAnchor(weasel::SkinAnchor anchor) {
  if (!CanMutateEditor())
    return;
  auto& sprites = ActiveVariant().sprites;
  if (sprites.empty())
    return;
  const size_t idx =
      static_cast<size_t>(std::clamp(state_.selected_sprite_index, 0,
                                     static_cast<int>(sprites.size() - 1u)));
  sprites[idx].anchor = anchor;
  if (state_.editing_dark) {
    if (idx == 0)
      state_.dark_overrides.sp_anchor = true;
    else
      state_.dark_overrides.sprites = true;
  }
  MarkDraftMutated();
}

void SkinsSettingsController::SetSpritePivot(weasel::SkinAnchor pivot) {
  if (!CanMutateEditor())
    return;
  auto& sprites = ActiveVariant().sprites;
  if (sprites.empty())
    return;
  const size_t idx =
      static_cast<size_t>(std::clamp(state_.selected_sprite_index, 0,
                                     static_cast<int>(sprites.size() - 1u)));
  sprites[idx].pivot = pivot;
  if (state_.editing_dark) {
    if (idx == 0)
      state_.dark_overrides.sp_pivot = true;
    else
      state_.dark_overrides.sprites = true;
  }
  MarkDraftMutated();
}

void SkinsSettingsController::SetSpriteOffset(int x, int y) {
  if (!CanMutateEditor())
    return;
  auto& sprites = ActiveVariant().sprites;
  if (sprites.empty())
    return;
  const size_t idx =
      static_cast<size_t>(std::clamp(state_.selected_sprite_index, 0,
                                     static_cast<int>(sprites.size() - 1u)));
  sprites[idx].offset_x = std::clamp(x, weasel::kSkinOffsetMin, weasel::kSkinOffsetMax);
  sprites[idx].offset_y = std::clamp(y, weasel::kSkinOffsetMin, weasel::kSkinOffsetMax);
  if (state_.editing_dark) {
    if (idx == 0)
      state_.dark_overrides.sp_offset = true;
    else
      state_.dark_overrides.sprites = true;
  }
  MarkDraftMutated();
}

void SkinsSettingsController::NudgeSpriteOffset(int dx, int dy) {
  if (!CanMutateEditor())
    return;
  auto& sprites = ActiveVariant().sprites;
  if (sprites.empty())
    return;
  const size_t idx =
      static_cast<size_t>(std::clamp(state_.selected_sprite_index, 0,
                                     static_cast<int>(sprites.size() - 1u)));
  SetSpriteOffset(sprites[idx].offset_x + dx, sprites[idx].offset_y + dy);
}

void SkinsSettingsController::ResetSpriteOffset() {
  SetSpriteOffset(0, 0);
}

void SkinsSettingsController::SetSpriteScaleThousandths(int scale_thousandths) {
  if (!CanMutateEditor())
    return;
  auto& sprites = ActiveVariant().sprites;
  if (sprites.empty())
    return;
  const size_t idx =
      static_cast<size_t>(std::clamp(state_.selected_sprite_index, 0,
                                     static_cast<int>(sprites.size() - 1u)));
  sprites[idx].scale_thousandths =
      std::clamp(scale_thousandths, weasel::kSkinScaleThousandthsMin,
                 weasel::kSkinScaleThousandthsMax);
  if (state_.editing_dark) {
    if (idx == 0)
      state_.dark_overrides.sp_scale = true;
    else
      state_.dark_overrides.sprites = true;
  }
  MarkDraftMutated();
}

void SkinsSettingsController::SetSpriteZOrder(weasel::SkinSpriteZOrder z_order) {
  if (!CanMutateEditor())
    return;
  auto& sprites = ActiveVariant().sprites;
  if (sprites.empty())
    return;
  const size_t idx =
      static_cast<size_t>(std::clamp(state_.selected_sprite_index, 0,
                                     static_cast<int>(sprites.size() - 1u)));
  sprites[idx].z_order = z_order;
  if (state_.editing_dark) {
    if (idx == 0)
      state_.dark_overrides.sp_z = true;
    else
      state_.dark_overrides.sprites = true;
  }
  MarkDraftMutated();
}

void SkinsSettingsController::SetLayoutBool(uint32_t bit,
                                            std::optional<bool> value) {
  if (!CanMutateEditor())
    return;
  auto& layout = ActiveVariant().layout;
  if (!value.has_value()) {
    layout.mask &= ~bit;
  } else {
    layout.mask |= bit;
    if (bit == weasel::kSkinLayoutInlinePreedit)
      layout.inline_preedit = *value;
    else if (bit == weasel::kSkinLayoutHorizontal)
      layout.horizontal = *value;
  }
  if (state_.editing_dark)
    state_.dark_overrides.layout = true;
  MarkDraftMutated();
}

void SkinsSettingsController::SetLayoutInt(uint32_t bit,
                                           std::optional<int> value) {
  if (!CanMutateEditor())
    return;
  auto& layout = ActiveVariant().layout;
  if (!value.has_value()) {
    layout.mask &= ~bit;
  } else {
    const int v = *value;
    layout.mask |= bit;
    switch (bit) {
      case weasel::kSkinLayoutFontPoint:
        layout.font_point = std::clamp(v, weasel::kSkinLayoutFontPointMin,
                                       weasel::kSkinLayoutFontPointMax);
        break;
      case weasel::kSkinLayoutSpacing:
        layout.spacing = std::clamp(v, weasel::kSkinLayoutSpacingMin,
                                    weasel::kSkinLayoutSpacingMax);
        break;
      case weasel::kSkinLayoutCandidateSpacing:
        layout.candidate_spacing = std::clamp(
            v, weasel::kSkinLayoutSpacingMin, weasel::kSkinLayoutSpacingMax);
        break;
      case weasel::kSkinLayoutMinWidth:
        layout.min_width = std::clamp(v, weasel::kSkinLayoutMinSizeMin,
                                      weasel::kSkinLayoutMinSizeMax);
        break;
      case weasel::kSkinLayoutMinHeight:
        layout.min_height = std::clamp(v, weasel::kSkinLayoutMinSizeMin,
                                       weasel::kSkinLayoutMinSizeMax);
        break;
      case weasel::kSkinLayoutBorder:
        layout.border = std::clamp(v, weasel::kSkinLayoutChromeMin,
                                   weasel::kSkinLayoutChromeMax);
        break;
      case weasel::kSkinLayoutRoundCorner:
        layout.round_corner = std::clamp(v, weasel::kSkinLayoutChromeMin,
                                         weasel::kSkinLayoutChromeMax);
        break;
      case weasel::kSkinLayoutShadowRadius:
        layout.shadow_radius = std::clamp(v, weasel::kSkinLayoutChromeMin,
                                          weasel::kSkinLayoutChromeMax);
        break;
      default:
        layout.mask &= ~bit;
        break;
    }
  }
  if (state_.editing_dark)
    state_.dark_overrides.layout = true;
  MarkDraftMutated();
}

void SkinsSettingsController::SetLayoutString(
    uint32_t bit,
    std::optional<std::wstring> value) {
  if (!CanMutateEditor())
    return;
  auto& layout = ActiveVariant().layout;
  if (!value.has_value() || value->empty()) {
    layout.mask &= ~bit;
    if (bit == weasel::kSkinLayoutFontFace)
      layout.font_face.clear();
    else if (bit == weasel::kSkinLayoutLabelFormat)
      layout.label_format.clear();
  } else {
    if (bit == weasel::kSkinLayoutFontFace) {
      if (!weasel::IsValidSkinFontFace(*value))
        return;
      layout.font_face = *value;
      layout.mask |= bit;
    } else if (bit == weasel::kSkinLayoutLabelFormat) {
      if (!weasel::IsValidSkinLabelFormat(*value))
        return;
      layout.label_format = *value;
      layout.mask |= bit;
    }
  }
  if (state_.editing_dark)
    state_.dark_overrides.layout = true;
  MarkDraftMutated();
}

void SkinsSettingsController::ResetLayoutOverrides() {
  if (!CanMutateEditor())
    return;
  ActiveVariant().layout = weasel::SkinLayoutOverrides{};
  if (state_.editing_dark) {
    state_.dark_overrides.layout = false;
    state_.dark_overrides.rows = false;
  }
  MarkDraftMutated();
}

void SkinsSettingsController::ResetDarkGroup(const std::string& group_name) {
  if (!CanMutateEditor() || !state_.draft.has_value())
    return;
  auto& m = state_.dark_overrides;
  if (group_name == "bg_all") {
    m.bg_asset = false;
    m.bg_mode = false;
    m.bg_repeat = false;
    m.bg_slice = false;
    m.bg_pad = false;
  } else if (group_name == "bg_asset")
    m.bg_asset = false;
  else if (group_name == "bg_mode")
    m.bg_mode = false;
  else if (group_name == "bg_repeat")
    m.bg_repeat = false;
  else if (group_name == "bg_slice")
    m.bg_slice = false;
  else if (group_name == "bg_pad")
    m.bg_pad = false;
  else if (group_name == "sprites") {
    m.sprites = false;
    m.sp_asset = false;
    m.sp_anchor = false;
    m.sp_pivot = false;
    m.sp_offset = false;
    m.sp_scale = false;
    m.sp_z = false;
  } else if (group_name == "layout") {
    m.layout = false;
    m.rows = false;
  } else {
    return;
  }
  SyncInheritedDarkFields(&(*state_.draft), m);
  state_.draft->BumpRevision();
  ValidateDraftSlice();
  ConfigureApngFromDraft();
  SyncDirtyFlag();
  RenderEditorPreviewNow();
  EmitState();
}

void SkinsSettingsController::SetPreviewTheme(bool dark) {
  if (state_.preview_dark == dark)
    return;
  state_.preview_dark = dark;
  ConfigureApngFromDraft();
  RenderEditorPreviewNow();
  EmitState();
}

void SkinsSettingsController::SetPreviewZoom(int mode) {
  const int clamped = std::clamp(mode, 0, 3);
  if (state_.preview_zoom_mode == clamped)
    return;
  state_.preview_zoom_mode = clamped;
  EmitState();
}

void SkinsSettingsController::SetShowGuides(bool show) {
  if (state_.show_guides == show)
    return;
  state_.show_guides = show;
  EmitState();
}

void SkinsSettingsController::SetDpi(UINT dpi) {
  if (dpi < 48 || dpi > 960 || state_.preview_dpi == dpi)
    return;
  state_.preview_dpi = dpi;
  if (state_.in_editor) {
    RenderEditorPreviewNow();
  }
  EmitState();
}

void SkinsSettingsController::RenderEditorPreviewNow() {
  if (!state_.in_editor || !state_.draft.has_value()) {
    state_.preview_has_image = false;
    return;
  }
  if (!EnsurePreviewRenderer()) {
    state_.preview_has_image = false;
    return;
  }

  bool has_image = false;
  const weasel::SkinStylePtr skin_style =
      BuildDraftSkinStyle(*state_.draft, state_.preview_dark, &has_image);
  if (!has_image || !skin_style) {
    state_.preview_has_image = false;
    state_.preview_diagnostic.clear();
    return;
  }

  weasel::PreviewRequest req;
  req.style = MakePreviewBaseStyle(state_.preview_dark);
  req.skin = skin_style;
  draft_asset_provider_->Bind(&(*state_.draft), /*bump_epoch=*/false);
  req.asset_provider = draft_asset_provider_.get();
  req.context = MakeCanonicalSkinPreviewContext();
  req.status = MakeCanonicalSkinPreviewStatus();
  if (callbacks_.get_work_area)
    req.work_area = callbacks_.get_work_area();
  req.dpi = (state_.preview_dpi >= 48 && state_.preview_dpi <= 960)
                ? state_.preview_dpi
                : 96;
  req.include_png = false;
  req.include_pixels = true;
  req.animation_time_ms = apng_.CurrentAnimationTimeMs();
  req.draft_revision = state_.draft->draft_revision;

  weasel::PreviewResult pr = preview_renderer_->Render(req);
  if (pr.ok) {
    state_.latest_preview_result = std::move(pr);
    state_.preview_has_image = true;
    state_.preview_diagnostic.clear();
    ++state_.preview_generation;
  } else {
    state_.preview_has_image = false;
    state_.preview_diagnostic = pr.diagnostic;
  }
}

bool SkinsSettingsController::ToggleApngPlay(uint64_t now_ms) {
  if (!apng_.IsAnimated())
    return false;
  if (apng_.IsPlaying()) {
    apng_.Pause();
  } else {
    if (IsBusyNow() || state_.recovery_locked ||
        state_.conflict_reload_required || state_.drift_locked) {
      return false;
    }
    apng_.Play(now_ms);
  }
  SyncApngStateFields();
  if (apng_.IsPlaying()) {
    state_.apng_next_delay_ms = apng_.CurrentFrameDelayMs();
  }
  EmitState();
  return apng_.IsPlaying();
}

void SkinsSettingsController::PauseApng() {
  if (!apng_.IsPlaying())
    return;
  apng_.Pause();
  SyncApngStateFields();
  EmitState();
}

void SkinsSettingsController::StepApngFrame(int delta) {
  if (!apng_.IsAnimated())
    return;
  apng_.StepFrame(delta);
  SyncApngStateFields();
  RenderEditorPreviewNow();
  EmitState();
}

void SkinsSettingsController::SeekApngFrame(uint32_t index) {
  if (!apng_.IsAnimated())
    return;
  apng_.SeekFrame(index);
  SyncApngStateFields();
  RenderEditorPreviewNow();
  EmitState();
}

bool SkinsSettingsController::AdvanceApng(uint64_t now_ms,
                                          uint32_t* out_next_delay_ms) {
  uint32_t next_delay = 0;
  const bool changed = apng_.Advance(now_ms, &next_delay);
  state_.apng_next_delay_ms = apng_.IsPlaying() ? next_delay : 0;
  if (out_next_delay_ms) {
    *out_next_delay_ms = next_delay;
  }
  if (changed) {
    SyncApngStateFields();
    RenderEditorPreviewNow();
    if (callbacks_.on_preview_frame_updated) {
      callbacks_.on_preview_frame_updated(state_);
    } else {
      EmitState();
    }
  }
  return changed;
}

const weasel::SkinSourceCounters&
SkinsSettingsController::PreviewSourceCountersForTest() const {
  static const weasel::SkinSourceCounters kEmpty{};
  return preview_renderer_ ? preview_renderer_->SourceCounters() : kEmpty;
}

uint64_t SkinsSettingsController::PreviewBitmapUploadsForTest() const {
  return preview_renderer_ ? preview_renderer_->BitmapUploads() : 0;
}

uint64_t SkinsSettingsController::PreviewBitmapCacheHitsForTest() const {
  return preview_renderer_ ? preview_renderer_->BitmapCacheHits() : 0;
}

}  // namespace hare
