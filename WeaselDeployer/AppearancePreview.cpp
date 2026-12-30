// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "AppearancePreview.h"

#include "ConfigurationPanel.h"
#include "SkinPanel.h"
#include "../RimeWithWeasel/SkinConfig.h"

#include <WeaselUI.h>

#include <algorithm>
#include <utility>

namespace hare {

namespace {

struct ScopedRimeConfig {
  RimeApi* rime = nullptr;
  RimeConfig cfg = {nullptr};
  bool open = false;
  ~ScopedRimeConfig() {
    if (open && rime && RIME_PROVIDED(rime, config_close)) {
      rime->config_close(&cfg);
    }
  }
};

struct ScopedRimeIter {
  RimeApi* rime = nullptr;
  RimeConfigIterator iter = {nullptr};
  bool active = false;
  ~ScopedRimeIter() {
    if (active && rime && RIME_PROVIDED(rime, config_end)) {
      rime->config_end(&iter);
    }
  }
};

std::string ReadConfigString(
    RimeApi* rime,
    RimeConfig* cfg,
    const char* key,
    const std::map<std::string, std::string>* overrides) {
  if (overrides) {
    const auto it = overrides->find(key);
    if (it != overrides->end()) {
      return (it->second == "__null__") ? std::string() : it->second;
    }
  }
  if (!rime || !cfg || !RIME_PROVIDED(rime, config_get_string))
    return {};
  char buf[512] = {};
  if (!rime->config_get_string(cfg, key, buf, sizeof(buf) - 1))
    return {};
  return std::string(buf);
}

class BoundDirSkinAssetProvider final : public weasel::ISkinAssetProvider {
 public:
  BoundDirSkinAssetProvider(std::filesystem::path user_dir,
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
    if (root.empty()) {
      if (error_detail)
        *error_detail = "Skin root directory unavailable";
      return false;
    }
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

}  // namespace

StylePreviewSnapshot ResolveAppearancePreviewStyle(
    RimeApi* rime,
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const AppearancePreviewRequest& request) {
  StylePreviewSnapshot snap;
  snap.request_id = request.request_id;
  snap.draft_token = request.draft_token;
  snap.sequence = request.sequence;
  snap.theme = request.theme;
  snap.mode = request.mode;
  snap.scope = request.scope;
  snap.schema_id = request.schema_id;
  snap.user_dir = user_dir;
  snap.shared_dir = shared_dir;

  if (!rime || !RIME_PROVIDED(rime, config_open) ||
      !RIME_PROVIDED(rime, config_close)) {
    snap.diagnostic = "rime_api_unavailable";
    return snap;
  }

  ScopedRimeConfig cfg;
  cfg.rime = rime;
  cfg.open = rime->config_open("weasel", &cfg.cfg) != False;
  if (!cfg.open) {
    snap.diagnostic = "config_open_failed";
    return snap;
  }

  const std::map<std::string, std::string> detached_overrides =
      BuildDetachedRimeStyleOverrides(request.overrides, request.base_values);
  const std::map<std::string, std::string>* ov_ptr =
      detached_overrides.empty() ? nullptr : &detached_overrides;

  const std::string light_scheme =
      ReadConfigString(rime, &cfg.cfg, "style/color_scheme", ov_ptr);
  const std::string dark_scheme =
      ReadConfigString(rime, &cfg.cfg, "style/color_scheme_dark", ov_ptr);

  std::string effective_scheme = light_scheme;
  if (request.theme == AppearancePreviewTheme::kDark) {
    if (!dark_scheme.empty()) {
      effective_scheme = dark_scheme;
      snap.dark_fallback_to_light = false;
    } else {
      effective_scheme = light_scheme;
      snap.dark_fallback_to_light = true;
    }
  }
  snap.resolved_scheme_id = effective_scheme;

  weasel::UIStyle style;
  LoadWeaselUIStyleWithApi(rime, &cfg.cfg, style, /*initialize=*/true,
                           effective_scheme, ov_ptr);
  style.client_caps |= weasel::INLINE_PREEDIT_CAPABLE;

  snap.active_skin_id =
      ReadConfigString(rime, &cfg.cfg, "style/skin", nullptr);

  if (request.mode == AppearancePreviewMode::kActiveSkin &&
      !snap.active_skin_id.empty()) {
    snap.active_skin_requested = true;
    const bool is_dark = (request.theme == AppearancePreviewTheme::kDark);
    weasel::SkinStylePtr resolved_skin = weasel::ResolveSkinFromRimeConfig(
        rime, &cfg.cfg, is_dark, user_dir, shared_dir);
    if (resolved_skin) {
      snap.skin = resolved_skin;
      style.skin = resolved_skin;
      snap.active_skin_resolved = true;
    } else {
      snap.skin.reset();
      style.skin.reset();
      snap.active_skin_resolved = false;
      snap.skin_warning = "skin_asset_unavailable";
    }
  } else {
    snap.skin.reset();
    style.skin.reset();
  }

  // Optional schema-level override preview (mirrors
  // RimeWithWeaselHandler::_LoadSchemaSpecificSettings).
  if (request.scope == AppearancePreviewScope::kEffectiveSchema &&
      !request.schema_id.empty() && RIME_PROVIDED(rime, schema_open)) {
    ScopedRimeConfig scfg;
    scfg.rime = rime;
    scfg.open = rime->schema_open(request.schema_id.c_str(), &scfg.cfg) != False;
    if (scfg.open) {
      ScopedRimeIter style_it;
      style_it.rime = rime;
      style_it.active =
          RIME_PROVIDED(rime, config_begin_map) &&
          rime->config_begin_map(&style_it.iter, &scfg.cfg, "style") != False;
      if (style_it.active) {
        snap.schema_override_applied = true;
        LoadWeaselUIStyleWithApi(rime, &scfg.cfg, style, /*initialize=*/false);
        const char* scheme_key =
            (request.theme == AppearancePreviewTheme::kDark)
                ? "style/color_scheme_dark"
                : "style/color_scheme";
        const std::string schema_scheme =
            ReadConfigString(rime, &scfg.cfg, scheme_key, nullptr);
        if (!schema_scheme.empty()) {
          ScopedRimeIter preset_it;
          preset_it.rime = rime;
          preset_it.active =
              rime->config_begin_map(
                  &preset_it.iter, &scfg.cfg,
                  ("preset_color_schemes/" + schema_scheme).c_str()) != False;
          if (preset_it.active) {
            LoadWeaselUIStyleColorWithApi(rime, &scfg.cfg, style,
                                          schema_scheme);
          } else {
            LoadWeaselUIStyleColorWithApi(rime, &cfg.cfg, style, schema_scheme);
          }
          snap.resolved_scheme_id = schema_scheme;
        }
        if (request.mode == AppearancePreviewMode::kActiveSkin) {
          const bool is_dark = (request.theme == AppearancePreviewTheme::kDark);
          if (weasel::TryResolveSchemaSkinOverride(rime, &scfg.cfg, is_dark,
                                                   user_dir, shared_dir,
                                                   &style.skin)) {
            snap.skin = style.skin;
            snap.active_skin_resolved = (style.skin != nullptr);
          }
        } else {
          snap.skin.reset();
          style.skin.reset();
        }
      }
    }
  }

  snap.style = std::move(style);
  snap.ok = true;
  return snap;
}

weasel::PreviewResult RenderAppearancePreview(
    weasel::PreviewRenderer& renderer,
    const StylePreviewSnapshot& snapshot,
    UINT dpi,
    RECT work_area,
    bool include_pixels,
    weasel::ISkinAssetProvider* asset_provider) {
  BoundDirSkinAssetProvider bound_provider(snapshot.user_dir,
                                           snapshot.shared_dir);
  weasel::PreviewRequest req;
  req.style = snapshot.style;
  if (snapshot.mode == AppearancePreviewMode::kPlain) {
    // Pure-color comparison MUST explicitly clear both skin pointers!
    req.skin.reset();
    req.style.skin.reset();
  } else {
    req.skin = snapshot.skin;
  }
  req.asset_provider =
      asset_provider
          ? asset_provider
          : ((!snapshot.user_dir.empty() || !snapshot.shared_dir.empty())
                 ? &bound_provider
                 : nullptr);
  req.context = MakeCanonicalSkinPreviewContext();
  req.status = MakeCanonicalSkinPreviewStatus();
  req.dpi = dpi;
  req.work_area = work_area;
  req.vertical_reversed = false;
  req.include_png = true;  // Pure-color preview ALWAYS renders PNG!
  req.include_pixels = include_pixels;
  req.draft_revision = snapshot.sequence;
  req.request_id = snapshot.request_id;
  return renderer.Render(req);
}

bool BuildAppearancePreviewFrameMessages(
    const StylePreviewSnapshot& snapshot,
    uint64_t frame_id,
    const weasel::PreviewResult& result,
    std::vector<std::wstring>* out_messages) {
  if (!out_messages)
    return false;
  out_messages->clear();

  const size_t raw_bytes = result.png_bytes.size();
  const size_t encoded_est = ((raw_bytes + 2u) / 3u) * 4u;
  if (encoded_est > kSkinFrameMaxEncodedBytes) {
    return false;
  }

  SkinFields frame;
  frame[L"request"] = std::to_wstring(snapshot.request_id);
  frame[L"draft"] = ConfigurationCoordinator::AsciiToWide(snapshot.draft_token);
  frame[L"sequence"] = std::to_wstring(snapshot.sequence);
  frame[L"frame_id"] = std::to_wstring(frame_id);
  frame[L"theme"] =
      (snapshot.theme == AppearancePreviewTheme::kDark) ? L"dark" : L"light";
  frame[L"mode"] = (snapshot.mode == AppearancePreviewMode::kActiveSkin)
                       ? L"activeSkin"
                       : L"plain";
  frame[L"scope"] = (snapshot.scope == AppearancePreviewScope::kEffectiveSchema)
                        ? L"schema"
                        : L"base";
  frame[L"scheme"] =
      ConfigurationCoordinator::Utf8ToWide(snapshot.resolved_scheme_id);
  frame[L"dark_fallback"] = snapshot.dark_fallback_to_light ? L"1" : L"0";
  frame[L"skin_requested"] = snapshot.active_skin_requested ? L"1" : L"0";
  frame[L"skin_applied"] = result.skin_applied ? L"1" : L"0";
  frame[L"fallback"] =
      (snapshot.active_skin_requested && !result.skin_applied) ? L"1" : L"0";
  frame[L"skin_id"] =
      ConfigurationCoordinator::Utf8ToWide(snapshot.active_skin_id);
  frame[L"schema_override"] = snapshot.schema_override_applied ? L"1" : L"0";
  frame[L"width"] = std::to_wstring(result.width);
  frame[L"height"] = std::to_wstring(result.height);
  frame[L"dpi"] = std::to_wstring(result.effective_dpi);
  frame[L"byte_length"] = std::to_wstring(raw_bytes);
  if (!result.diagnostic.empty()) {
    frame[L"diagnostic"] =
        ConfigurationCoordinator::Utf8ToWide(result.diagnostic);
  } else if (!snapshot.skin_warning.empty()) {
    frame[L"diagnostic"] =
        ConfigurationCoordinator::AsciiToWide(snapshot.skin_warning);
  }

  if (raw_bytes <= kSkinFrameInlineMaxBytes) {
    frame[L"chunked"] = L"0";
    frame[L"part_count"] = L"0";
    if (raw_bytes > 0) {
      frame[L"png"] = ConfigurationCoordinator::AsciiToWide(
          EncodeBase64Url(result.png_bytes.data(), result.png_bytes.size()));
    }
    out_messages->push_back(EncodeSkinMessage(L"appearance.frame", frame));
    return true;
  }

  const size_t part_count =
      (raw_bytes + kSkinFrameChunkRawBytes - 1u) / kSkinFrameChunkRawBytes;
  if (part_count == 0 || part_count > 64u)
    return false;

  frame[L"chunked"] = L"1";
  frame[L"part_count"] = std::to_wstring(part_count);
  out_messages->push_back(EncodeSkinMessage(L"appearance.frame", frame));

  for (size_t idx = 0; idx < part_count; ++idx) {
    const size_t offset = idx * kSkinFrameChunkRawBytes;
    const size_t len = (std::min)(kSkinFrameChunkRawBytes, raw_bytes - offset);
    SkinFields part;
    part[L"request"] = std::to_wstring(snapshot.request_id);
    part[L"draft"] =
        ConfigurationCoordinator::AsciiToWide(snapshot.draft_token);
    part[L"sequence"] = std::to_wstring(snapshot.sequence);
    part[L"frame_id"] = std::to_wstring(frame_id);
    part[L"index"] = std::to_wstring(idx);
    part[L"count"] = std::to_wstring(part_count);
    part[L"total_bytes"] = std::to_wstring(raw_bytes);
    part[L"data"] = ConfigurationCoordinator::AsciiToWide(
        EncodeBase64Url(result.png_bytes.data() + offset, len));
    out_messages->push_back(EncodeSkinMessage(L"appearance.frame_part", part));
  }
  return true;
}

}  // namespace hare
