// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinSource.h"

#include <HareUserDirectory.h>
#include "d2d.h"

#include <WeaselStyleColor.h>
#include <wincodec.h>

#include <algorithm>
#include <limits>
#include <set>

namespace weasel {
namespace {

namespace fs = std::filesystem;

struct HandleGuard {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~HandleGuard() {
    if (h != INVALID_HANDLE_VALUE && h != nullptr)
      CloseHandle(h);
  }
};

bool QueryRegString(HKEY root,
                    LPCWSTR subkey,
                    LPCWSTR value_name,
                    REGSAM extra_flags,
                    std::wstring* out) {
  if (!out)
    return false;
  out->clear();
  HKEY hKey = nullptr;
  if (RegOpenKeyExW(root, subkey, 0, KEY_READ | extra_flags, &hKey) !=
      ERROR_SUCCESS) {
    return false;
  }
  DWORD type = 0;
  DWORD bytes = 0;
  LSTATUS st = RegQueryValueExW(hKey, value_name, nullptr, &type, nullptr, &bytes);
  if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) ||
      bytes < sizeof(wchar_t) || bytes > 32768) {
    RegCloseKey(hKey);
    return false;
  }
  std::wstring buf(bytes / sizeof(wchar_t), L'\0');
  st = RegQueryValueExW(hKey, value_name, nullptr, &type,
                        reinterpret_cast<LPBYTE>(&buf[0]), &bytes);
  RegCloseKey(hKey);
  if (st != ERROR_SUCCESS)
    return false;
  while (!buf.empty() && buf.back() == L'\0')
    buf.pop_back();
  if (buf.empty())
    return false;
  if (type == REG_EXPAND_SZ) {
    DWORD expanded = ExpandEnvironmentStringsW(buf.c_str(), nullptr, 0);
    if (expanded > 1 && expanded < 32768) {
      std::wstring exp(expanded, L'\0');
      if (ExpandEnvironmentStringsW(buf.c_str(), &exp[0], expanded) > 0) {
        while (!exp.empty() && exp.back() == L'\0')
          exp.pop_back();
        buf = std::move(exp);
      }
    }
  }
  *out = std::move(buf);
  return true;
}

bool GetFinalPath(HANDLE h, std::wstring* out) {
  if (!out || h == INVALID_HANDLE_VALUE)
    return false;
  const DWORD len =
      GetFinalPathNameByHandleW(h, nullptr, 0, FILE_NAME_NORMALIZED);
  if (len == 0)
    return false;
  std::wstring buf(len, L'\0');
  const DWORD written =
      GetFinalPathNameByHandleW(h, &buf[0], len, FILE_NAME_NORMALIZED);
  if (written == 0 || written >= len)
    return false;
  buf.resize(written);
  *out = std::move(buf);
  return true;
}

bool EqualPathOrdinal(const std::wstring& a, const std::wstring& b) {
  if (a.size() != b.size())
    return false;
  return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(),
                              static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool VerifyDirectoryNoReparse(const fs::path& dir,
                              std::wstring* final_path,
                              std::string* err) {
  const DWORD attrs = GetFileAttributesW(dir.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
      (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    if (err)
      *err = "Skin directory missing or reparse point";
    return false;
  }
  HandleGuard h;
  h.h = CreateFileW(
      dir.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (h.h == INVALID_HANDLE_VALUE) {
    if (err)
      *err = "Failed to open skin directory";
    return false;
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(h.h, &info) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    if (err)
      *err = "Skin directory failed reparse-point verification";
    return false;
  }
  if (final_path && !GetFinalPath(h.h, final_path)) {
    if (err)
      *err = "Failed to resolve final directory path";
    return false;
  }
  return true;
}

std::wstring AsciiToWide(const std::string& s) {
  std::wstring out;
  out.reserve(s.size());
  for (char c : s)
    out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
  return out;
}

bool IsSupportedImageContainer(const GUID& container) {
  return IsEqualGUID(container, GUID_ContainerFormatPng) ||
         IsEqualGUID(container, GUID_ContainerFormatJpeg) ||
         IsEqualGUID(container, GUID_ContainerFormatBmp);
}

bool DecodeAssetBytes(const std::vector<uint8_t>& bytes,
                      uint64_t asset_revision,
                      uint64_t* next_unique_id,
                      uint64_t max_pixels,
                      uint64_t max_anim_memory_bytes,
                      uint64_t* wic_decode_counter,
                      SkinAnimationPtr* out,
                      std::string* error_detail) {
  if (!out || !next_unique_id)
    return false;
  out->reset();

  if (IsLoaderLockHeld()) {
    if (error_detail)
      *error_detail = "WIC decoding blocked under loader lock";
    return false;
  }
  if (bytes.empty() || bytes.size() > kSkinImageMaxFileBytes) {
    if (error_detail)
      *error_detail = "Image byte size out of allowed range";
    return false;
  }

  HRESULT hr = DeviceResources::Get().EnsureInitialized();
  if (FAILED(hr) || !DeviceResources::Get().wicFactory) {
    if (error_detail)
      *error_detail = "WIC imaging factory unavailable";
    return false;
  }
  IWICImagingFactory* wic = DeviceResources::Get().wicFactory.Get();

  // Recognize PNG/APNG before static WIC frame_count != 1 checks.
  // Malformed PNG/APNG fails explicitly without falling back to frame 0.
  if (HasPngSignature(bytes)) {
    SkinPngLimits full_limits;
    SkinPngInfo info;
    if (!InspectSkinPng(bytes, full_limits, &info, error_detail)) {
      return false;
    }
    const uint64_t pixel_count =
        static_cast<uint64_t>(info.width) * static_cast<uint64_t>(info.height);
    if (pixel_count > max_pixels) {
      if (error_detail)
        *error_detail = "Combined decoded skin pixels exceed limit";
      return false;
    }
    if (info.is_animated &&
        info.total_frame_memory_bytes > max_anim_memory_bytes) {
      if (error_detail)
        *error_detail = "Combined animated skin memory exceeds 32 MiB budget";
      return false;
    }
    full_limits.max_animation_memory_bytes = max_anim_memory_bytes;
    if (wic_decode_counter)
      ++(*wic_decode_counter);
    auto anim = std::make_shared<SkinAnimation>();
    if (!DecodeSkinPng(bytes, full_limits, wic, asset_revision, next_unique_id,
                       anim.get(), error_detail)) {
      return false;
    }
    *out = std::move(anim);
    return true;
  }

  if (wic_decode_counter)
    ++(*wic_decode_counter);

  ComPtr<IWICStream> stream;
  hr = wic->CreateStream(stream.ReleaseAndGetAddressOf());
  if (FAILED(hr)) {
    if (error_detail)
      *error_detail = "Failed to create WIC stream";
    return false;
  }
  hr = stream->InitializeFromMemory(
      const_cast<BYTE*>(reinterpret_cast<const BYTE*>(bytes.data())),
      static_cast<DWORD>(bytes.size()));
  if (FAILED(hr)) {
    if (error_detail)
      *error_detail = "Failed to initialize WIC memory stream";
    return false;
  }

  ComPtr<IWICBitmapDecoder> decoder;
  hr = wic->CreateDecoderFromStream(
      stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
      decoder.ReleaseAndGetAddressOf());
  if (FAILED(hr) || !decoder) {
    if (error_detail)
      *error_detail = "Failed to decode image stream";
    return false;
  }

  GUID container = GUID_NULL;
  hr = decoder->GetContainerFormat(&container);
  if (FAILED(hr) || !IsSupportedImageContainer(container)) {
    if (error_detail)
      *error_detail = "Unsupported image container format";
    return false;
  }

  UINT frame_count = 0;
  hr = decoder->GetFrameCount(&frame_count);
  if (FAILED(hr) || frame_count != 1) {
    if (error_detail)
      *error_detail = "Animated or multi-frame images are not supported";
    return false;
  }

  ComPtr<IWICBitmapFrameDecode> frame;
  hr = decoder->GetFrame(0, frame.ReleaseAndGetAddressOf());
  if (FAILED(hr) || !frame) {
    if (error_detail)
      *error_detail = "Failed to obtain image frame 0";
    return false;
  }

  UINT width = 0;
  UINT height = 0;
  hr = frame->GetSize(&width, &height);
  if (FAILED(hr) || width == 0 || height == 0 ||
      width > kSkinImageMaxDimension || height > kSkinImageMaxDimension) {
    if (error_detail)
      *error_detail = "Image dimensions exceed allowed limits";
    return false;
  }
  const uint64_t pixel_count =
      static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
  const uint64_t effective_max_pixels =
      (std::min)(kSkinImageMaxPixels, max_pixels);
  if (pixel_count > effective_max_pixels) {
    if (error_detail) {
      *error_detail = (pixel_count > kSkinImageMaxPixels)
                          ? "Image pixel count exceeds allowed limit"
                          : "Combined decoded skin pixels exceed limit";
    }
    return false;
  }

  ComPtr<IWICFormatConverter> converter;
  hr = wic->CreateFormatConverter(converter.ReleaseAndGetAddressOf());
  if (FAILED(hr)) {
    if (error_detail)
      *error_detail = "Failed to create WIC format converter";
    return false;
  }
  hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                             WICBitmapDitherTypeNone, nullptr, 0.0,
                             WICBitmapPaletteTypeMedianCut);
  if (FAILED(hr)) {
    if (error_detail)
      *error_detail = "Failed to convert image to 32bpp PBGRA";
    return false;
  }

  const uint64_t stride64 = static_cast<uint64_t>(width) * 4ULL;
  const uint64_t total_bytes64 = stride64 * static_cast<uint64_t>(height);
  if (stride64 > (std::numeric_limits<uint32_t>::max)() ||
      total_bytes64 > (std::numeric_limits<uint32_t>::max)()) {
    if (error_detail)
      *error_detail = "Image buffer size overflow";
    return false;
  }

  auto decoded = std::make_shared<SkinDecodedImage>();
  decoded->width = width;
  decoded->height = height;
  decoded->stride = static_cast<uint32_t>(stride64);
  decoded->asset_revision = asset_revision;
  decoded->unique_id = (*next_unique_id)++;
  decoded->pbgra.resize(static_cast<size_t>(total_bytes64));

  hr = converter->CopyPixels(nullptr, decoded->stride,
                             static_cast<UINT>(decoded->pbgra.size()),
                             decoded->pbgra.data());
  if (FAILED(hr)) {
    if (error_detail)
      *error_detail = "Failed to copy decoded image pixels";
    return false;
  }

  auto anim = std::make_shared<SkinAnimation>();
  anim->width = width;
  anim->height = height;
  anim->num_plays = 0;
  anim->is_animated = false;
  anim->cycle_duration_ms = 0;
  anim->retained_memory_bytes = total_bytes64;
  anim->frames.push_back(std::move(decoded));

  *out = std::move(anim);
  return true;
}

}  // namespace

fs::path ResolveSkinUserRootDir() {
  const hare::UserDirectoryResolution resolved =
      hare::ResolveHareUserDirectory();
  return resolved.ok() ? resolved.path : fs::path();
}

fs::path ResolveSkinSharedRootDir() {
  // Never use GetModuleFileNameW(NULL, ...) here: inside TSF DLLs it resolves
  // the host application rather than the Hare installation directory.
  std::wstring root;
  const LPCWSTR primary_key = is_wow64() ? L"Software\\WOW6432Node\\Rime\\Hare"
                                         : L"Software\\Rime\\Hare";
  if (!QueryRegString(HKEY_LOCAL_MACHINE, primary_key, L"WeaselRoot", 0,
                      &root) &&
      !QueryRegString(HKEY_LOCAL_MACHINE, primary_key, L"InstallDir", 0,
                      &root) &&
      !QueryRegString(HKEY_LOCAL_MACHINE, L"Software\\Rime\\Hare",
                      L"WeaselRoot", KEY_WOW64_64KEY, &root) &&
      !QueryRegString(HKEY_LOCAL_MACHINE, L"Software\\Rime\\Hare",
                      L"InstallDir", KEY_WOW64_64KEY, &root)) {
    return fs::path();
  }
  return fs::path(root) / L"data";
}

FileSkinAssetProvider::FileSkinAssetProvider(fs::path user_root_override,
                                             fs::path shared_root_override)
    : user_root_override_(std::move(user_root_override)),
      shared_root_override_(std::move(shared_root_override)) {}

bool FileSkinAssetProvider::LoadAssetBytes(const SkinAssetRef& asset,
                                           std::vector<uint8_t>* out_bytes,
                                           std::string* error_detail) {
  if (!out_bytes)
    return false;
  out_bytes->clear();
  if (error_detail)
    error_detail->clear();

  if (IsLoaderLockHeld()) {
    if (error_detail)
      *error_detail = "File I/O blocked under loader lock";
    return false;
  }
  if (!IsValidSkinId(asset.skin_id) ||
      !IsValidSkinAssetFilename(asset.filename)) {
    if (error_detail)
      *error_detail = "Invalid skin asset reference";
    return false;
  }

  fs::path root_dir;
  if (asset.root == SkinRootKind::User) {
    root_dir = user_root_override_.empty() ? ResolveSkinUserRootDir()
                                           : user_root_override_;
  } else if (asset.root == SkinRootKind::Shared) {
    root_dir = shared_root_override_.empty() ? ResolveSkinSharedRootDir()
                                             : shared_root_override_;
  } else {
    if (error_detail)
      *error_detail = "Unsupported skin root kind";
    return false;
  }

  if (root_dir.empty()) {
    if (error_detail)
      *error_detail = "Skin root directory could not be resolved";
    return false;
  }

  const std::wstring wide_id = AsciiToWide(asset.skin_id);
  const fs::path skins_dir = root_dir / L"skins";
  const fs::path skin_dir = skins_dir / wide_id;
  const fs::path file_path = skin_dir / asset.filename;

  std::wstring final_skins_dir;
  std::wstring final_skin_dir;
  if (!VerifyDirectoryNoReparse(skins_dir, &final_skins_dir, error_detail))
    return false;
  if (!VerifyDirectoryNoReparse(skin_dir, &final_skin_dir, error_detail))
    return false;

  std::wstring expected_skin_dir = final_skins_dir;
  if (!expected_skin_dir.empty() && expected_skin_dir.back() != L'\\')
    expected_skin_dir.push_back(L'\\');
  expected_skin_dir.append(wide_id);
  if (!EqualPathOrdinal(final_skin_dir, expected_skin_dir)) {
    if (error_detail)
      *error_detail = "Skin directory escapes root";
    return false;
  }

  HandleGuard fh;
  fh.h = CreateFileW(file_path.c_str(), GENERIC_READ,
                     FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                     OPEN_EXISTING,
                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                     nullptr);
  if (fh.h == INVALID_HANDLE_VALUE) {
    if (error_detail)
      *error_detail = "Failed to open skin asset file";
    return false;
  }
  if (GetFileType(fh.h) != FILE_TYPE_DISK) {
    if (error_detail)
      *error_detail = "Skin asset is not a regular disk file";
    return false;
  }

  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(fh.h, &info) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    if (error_detail)
      *error_detail = "Skin asset failed reparse-point check";
    return false;
  }

  std::wstring final_file_path;
  if (!GetFinalPath(fh.h, &final_file_path)) {
    if (error_detail)
      *error_detail = "Failed to resolve final skin asset path";
    return false;
  }
  std::wstring expected_file_path = final_skin_dir;
  if (!expected_file_path.empty() && expected_file_path.back() != L'\\')
    expected_file_path.push_back(L'\\');
  expected_file_path.append(asset.filename);
  if (!EqualPathOrdinal(final_file_path, expected_file_path)) {
    if (error_detail)
      *error_detail = "Skin asset path escapes skin directory";
    return false;
  }

  const uint64_t file_size =
      (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  if (file_size == 0 || file_size > kSkinImageMaxFileBytes) {
    if (error_detail)
      *error_detail = "Skin asset file size out of range";
    return false;
  }

  std::vector<uint8_t> data;
  data.reserve(static_cast<size_t>(file_size));
  uint8_t chunk[16384];
  uint64_t total = 0;
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(fh.h, chunk, sizeof(chunk), &got, nullptr)) {
      if (error_detail)
        *error_detail = "Failed reading skin asset file";
      return false;
    }
    if (got == 0)
      break;
    total += got;
    if (total > kSkinImageMaxFileBytes) {
      if (error_detail)
        *error_detail = "Skin asset grew beyond size limit";
      return false;
    }
    data.insert(data.end(), chunk, chunk + got);
  }
  if (data.empty()) {
    if (error_detail)
      *error_detail = "Skin asset file is empty";
    return false;
  }

  *out_bytes = std::move(data);
  return true;
}

std::wstring MemorySkinAssetProvider::MakeKey(SkinRootKind root,
                                              const std::string& skin_id,
                                              const std::wstring& filename) {
  std::wstring key = std::to_wstring(static_cast<int>(root));
  key.push_back(L'|');
  key.append(AsciiToWide(skin_id));
  key.push_back(L'|');
  key.append(filename);
  return key;
}

void MemorySkinAssetProvider::PutAsset(SkinRootKind root,
                                       const std::string& skin_id,
                                       const std::wstring& filename,
                                       std::vector<uint8_t> bytes) {
  assets_[MakeKey(root, skin_id, filename)] = std::move(bytes);
  ++epoch_;
}

void MemorySkinAssetProvider::Clear() {
  assets_.clear();
  ++epoch_;
}

bool MemorySkinAssetProvider::LoadAssetBytes(const SkinAssetRef& asset,
                                             std::vector<uint8_t>* out_bytes,
                                             std::string* error_detail) {
  if (!out_bytes)
    return false;
  out_bytes->clear();
  if (!IsValidSkinId(asset.skin_id) ||
      !IsValidSkinAssetFilename(asset.filename)) {
    if (error_detail)
      *error_detail = "Invalid skin asset reference";
    return false;
  }
  const auto it =
      assets_.find(MakeKey(asset.root, asset.skin_id, asset.filename));
  if (it == assets_.end()) {
    if (error_detail)
      *error_detail = "In-memory skin asset not found";
    return false;
  }
  *out_bytes = it->second;
  return true;
}

void SkinSource::ClearCache() {
  has_last_ = false;
  last_ok_ = false;
  last_frame_.reset();
  last_error_.clear();
  active_background_.reset();
  active_preedit_background_.reset();
  active_sprites_.clear();
  asset_cache_.clear();
  cached_memory_bytes_ = 0;
  cache_clock_ = 0;
}

void SkinSource::ResetAnimationEpoch(
    std::chrono::steady_clock::time_point now) {
  animation_epoch_ = now;
}

uint64_t SkinSource::CurrentResidentAnimatedBytesWithExtra(
    const std::vector<SkinAnimationPtr>* extra) const {
  std::set<const SkinAnimation*> seen;
  uint64_t total = 0;
  auto add = [&](const SkinAnimationPtr& anim) {
    if (!anim || !anim->is_animated)
      return;
    if (seen.insert(anim.get()).second) {
      total += anim->retained_memory_bytes;
    }
  };
  for (const auto& entry : asset_cache_) {
    add(entry.animation);
  }
  add(active_background_);
  add(active_preedit_background_);
  for (const auto& sp : active_sprites_) {
    add(sp);
  }
  if (extra) {
    for (const auto& anim : *extra) {
      add(anim);
    }
  }
  return total;
}

uint64_t SkinSource::CurrentResidentAnimatedBytes() const {
  return CurrentResidentAnimatedBytesWithExtra(nullptr);
}

void SkinSource::RecordResidentAnimatedPeak(
    uint64_t pending_decode_bytes,
    const std::vector<SkinAnimationPtr>* extra) {
  const uint64_t current = CurrentResidentAnimatedBytesWithExtra(extra);
  const uint64_t candidate =
      (pending_decode_bytes >
       (std::numeric_limits<uint64_t>::max)() - current)
          ? (std::numeric_limits<uint64_t>::max)()
          : (current + pending_decode_bytes);
  if (candidate > peak_resident_animated_bytes_) {
    peak_resident_animated_bytes_ = candidate;
  }
}

void SkinSource::EvictAnimatedCacheForIncoming(
    uint64_t incoming_animated_bytes,
    const std::set<std::wstring>& keep_keys) {
  for (;;) {
    const uint64_t current = CurrentResidentAnimatedBytes();
    if (incoming_animated_bytes <= kSkinApngMaxMemoryBytes &&
        current <= kSkinApngMaxMemoryBytes - incoming_animated_bytes) {
      return;
    }
    auto oldest = asset_cache_.end();
    for (auto it = asset_cache_.begin(); it != asset_cache_.end(); ++it) {
      if (!it->animation || !it->animation->is_animated)
        continue;
      if (keep_keys.count(it->key) != 0)
        continue;
      if (oldest == asset_cache_.end() || it->last_used < oldest->last_used) {
        oldest = it;
      }
    }
    if (oldest == asset_cache_.end())
      return;
    if (oldest->memory_bytes <= cached_memory_bytes_)
      cached_memory_bytes_ -= oldest->memory_bytes;
    else
      cached_memory_bytes_ = 0;
    asset_cache_.erase(oldest);
  }
}

void SkinSource::EvictCacheToBudget(
    uint64_t incoming_bytes,
    bool incoming_is_animated,
    const std::set<std::wstring>* protected_keys) {
  if (incoming_is_animated) {
    const std::set<std::wstring> empty_keys;
    EvictAnimatedCacheForIncoming(
        incoming_bytes, protected_keys ? *protected_keys : empty_keys);
  }
  while (!asset_cache_.empty() &&
         (asset_cache_.size() >= kMaxCachedAssets ||
          cached_memory_bytes_ + incoming_bytes > kMaxCacheMemoryBytes)) {
    auto oldest = asset_cache_.end();
    if (protected_keys) {
      for (auto it = asset_cache_.begin(); it != asset_cache_.end(); ++it) {
        if (protected_keys->count(it->key) != 0)
          continue;
        if (oldest == asset_cache_.end() || it->last_used < oldest->last_used) {
          oldest = it;
        }
      }
    }
    if (oldest == asset_cache_.end()) {
      oldest = std::min_element(
          asset_cache_.begin(), asset_cache_.end(),
          [](const AssetCacheEntry& a, const AssetCacheEntry& b) {
            return a.last_used < b.last_used;
          });
    }
    if (oldest->memory_bytes <= cached_memory_bytes_)
      cached_memory_bytes_ -= oldest->memory_bytes;
    else
      cached_memory_bytes_ = 0;
    asset_cache_.erase(oldest);
  }
}

std::wstring BuildAssetCacheKey(const SkinAssetRef& asset,
                                const ISkinAssetProvider& provider) {
  return std::to_wstring(reinterpret_cast<uintptr_t>(&provider)) + L"|" +
         std::to_wstring(provider.CacheEpoch()) + L"|" +
         std::to_wstring(static_cast<int>(asset.root)) + L"|" +
         AsciiToWide(asset.skin_id) + L"|" + asset.filename + L"|" +
         std::to_wstring(asset.revision);
}

SkinAnimationPtr SkinSource::LoadOrDecodeAsset(
    const SkinAssetRef& asset,
    ISkinAssetProvider& provider,
    uint64_t max_pixels,
    uint64_t max_anim_memory_bytes,
    const std::vector<uint8_t>* preloaded_bytes,
    const SkinPngInfo* preloaded_png_info,
    const std::set<std::wstring>* protected_keys,
    const std::vector<SkinAnimationPtr>* in_flight_anims,
    std::wstring* out_cache_key,
    std::string* error_detail) {
  const std::wstring cache_key = BuildAssetCacheKey(asset, provider);
  if (out_cache_key)
    *out_cache_key = cache_key;

  for (auto& entry : asset_cache_) {
    if (entry.key == cache_key) {
      const uint64_t cached_pixels =
          static_cast<uint64_t>(entry.animation->width) *
          static_cast<uint64_t>(entry.animation->height);
      if (cached_pixels > (std::min)(kSkinImageMaxPixels, max_pixels)) {
        if (error_detail) {
          *error_detail = (cached_pixels > kSkinImageMaxPixels)
                              ? "Image pixel count exceeds allowed limit"
                              : "Combined decoded skin pixels exceed limit";
        }
        return nullptr;
      }
      if (entry.animation->is_animated &&
          entry.animation->retained_memory_bytes > max_anim_memory_bytes) {
        if (error_detail) {
          *error_detail = "Combined animated skin memory exceeds 32 MiB budget";
        }
        return nullptr;
      }
      entry.last_used = ++cache_clock_;
      return entry.animation;
    }
  }

  std::vector<uint8_t> loaded_bytes;
  const std::vector<uint8_t>* bytes_ptr = preloaded_bytes;
  if (!bytes_ptr) {
    ++counters_.asset_opens;
    if (!provider.LoadAssetBytes(asset, &loaded_bytes, error_detail)) {
      return nullptr;
    }
    bytes_ptr = &loaded_bytes;
  }

  uint64_t pending_anim_bytes = 0;
  if (preloaded_png_info && preloaded_png_info->is_animated) {
    pending_anim_bytes = preloaded_png_info->total_frame_memory_bytes;
  } else if (!preloaded_png_info && HasPngSignature(*bytes_ptr)) {
    SkinPngLimits inspect_limits;
    SkinPngInfo info;
    if (InspectSkinPng(*bytes_ptr, inspect_limits, &info, error_detail) &&
        info.is_animated) {
      pending_anim_bytes = info.total_frame_memory_bytes;
    }
  }
  if (pending_anim_bytes > 0) {
    const std::set<std::wstring> empty_keys;
    EvictAnimatedCacheForIncoming(
        pending_anim_bytes, protected_keys ? *protected_keys : empty_keys);
    const uint64_t resident =
        CurrentResidentAnimatedBytesWithExtra(in_flight_anims);
    if (pending_anim_bytes > kSkinApngMaxMemoryBytes ||
        resident > kSkinApngMaxMemoryBytes - pending_anim_bytes) {
      if (error_detail) {
        *error_detail = "Combined animated skin memory exceeds 32 MiB budget";
      }
      return nullptr;
    }
    RecordResidentAnimatedPeak(pending_anim_bytes, in_flight_anims);
    if (before_animated_decode_hook_) {
      before_animated_decode_hook_(before_animated_decode_ctx_);
    }
  }

  SkinAnimationPtr decoded;
  if (!DecodeAssetBytes(*bytes_ptr, asset.revision, &next_image_id_, max_pixels,
                        max_anim_memory_bytes, &counters_.wic_decodes, &decoded,
                        error_detail) ||
      !decoded || decoded->frames.empty()) {
    return nullptr;
  }

  const uint64_t mem_bytes = decoded->retained_memory_bytes;
  if (mem_bytes <= kMaxCacheMemoryBytes) {
    EvictCacheToBudget(mem_bytes, decoded->is_animated, protected_keys);
    asset_cache_.push_back({cache_key, decoded, mem_bytes, ++cache_clock_});
    cached_memory_bytes_ += mem_bytes;
  }
  RecordResidentAnimatedPeak(0, in_flight_anims);
  return decoded;
}

std::shared_ptr<const SkinFrame> SkinSource::AdvanceAnimation(
    uint64_t elapsed_ms) {
  if (!has_last_ || !last_ok_)
    return nullptr;

  auto frame = std::make_shared<SkinFrame>();
  frame->revision = prepared_style_.revision;
  frame->style = prepared_style_;

  bool any_animated = false;
  bool has_deadline = false;
  uint64_t earliest_deadline = (std::numeric_limits<uint64_t>::max)();
  uint32_t max_frame_count = 1;
  uint32_t first_delay_ms = 0;
  std::vector<uint32_t> primary_delays_ms;

  auto sample_asset = [&](const SkinAnimationPtr& anim) -> SkinDecodedImagePtr {
    if (!anim || anim->frames.empty())
      return nullptr;
    if (anim->is_animated) {
      any_animated = true;
      const uint32_t fc = static_cast<uint32_t>(anim->frames.size());
      if (fc > max_frame_count)
        max_frame_count = fc;
      if (first_delay_ms == 0 && !anim->frame_delays_ms.empty())
        first_delay_ms = anim->frame_delays_ms[0];
      if (primary_delays_ms.empty() && anim->frame_delays_ms.size() > 1)
        primary_delays_ms = anim->frame_delays_ms;
    }
    const SkinAnimationSample s = anim->FrameAt(elapsed_ms);
    if (s.has_next_deadline) {
      has_deadline = true;
      if (s.next_deadline_ms < earliest_deadline)
        earliest_deadline = s.next_deadline_ms;
    }
    return anim->frames[s.frame_index];
  };

  frame->background = sample_asset(active_background_);
  frame->preedit_background = sample_asset(active_preedit_background_);
  frame->sprites.reserve(active_sprites_.size());
  for (const auto& sp_anim : active_sprites_) {
    frame->sprites.push_back(sample_asset(sp_anim));
  }

  frame->is_animated = any_animated;
  frame->has_next_deadline = has_deadline;
  frame->next_deadline_ms = has_deadline ? earliest_deadline : 0;
  frame->frame_count = max_frame_count;
  frame->first_delay_ms = first_delay_ms;
  frame->frame_delays_ms = std::move(primary_delays_ms);
  if (has_deadline) {
    frame->next_frame_time =
        animation_epoch_ + std::chrono::milliseconds(earliest_deadline);
  } else {
    frame->next_frame_time = std::nullopt;
  }

  last_frame_ = frame;
  return frame;
}

std::shared_ptr<const SkinFrame> SkinSource::FrameAt(
    std::chrono::steady_clock::time_point now) {
  if (!has_last_ || !last_ok_ || !last_frame_)
    return nullptr;
  if (!last_frame_->is_animated)
    return last_frame_;
  uint64_t elapsed_ms = 0;
  if (now > animation_epoch_) {
    elapsed_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            now - animation_epoch_)
            .count());
  }
  return AdvanceAnimation(elapsed_ms);
}

SkinPrepareResult SkinSource::Prepare(const SkinStyle& skin,
                                      ISkinAssetProvider& provider) {
  SkinPrepareResult result;
  if (IsLoaderLockHeld()) {
    result.error_detail = "Skin preparation skipped under loader lock";
    return result;
  }

  ++counters_.prepare_calls;
  const uintptr_t prov_ptr = reinterpret_cast<uintptr_t>(&provider);
  const uint64_t prov_epoch = provider.CacheEpoch();

  if (has_last_ && last_provider_ptr_ == prov_ptr &&
      last_provider_epoch_ == prov_epoch && last_style_ == skin) {
    if (last_ok_) {
      ++counters_.cache_hits;
      result.ok = true;
      result.frame = last_frame_;
    } else {
      ++counters_.failure_cache_hits;
      result.ok = false;
      result.error_detail = last_error_;
    }
    return result;
  }

  auto cache_failure = [&](const std::string& msg) {
    has_last_ = true;
    last_provider_ptr_ = prov_ptr;
    last_provider_epoch_ = prov_epoch;
    last_style_ = skin;
    last_ok_ = false;
    last_frame_.reset();
    last_error_ = msg;
    active_background_.reset();
    active_preedit_background_.reset();
    active_sprites_.clear();
    asset_cache_.clear();
    cached_memory_bytes_ = 0;
    cache_clock_ = 0;
    result.ok = false;
    result.error_detail = msg;
    return result;
  };

  if (!IsValidSkinStyle(skin)) {
    return cache_failure("Skin style failed contract validation");
  }

  SkinStyle resolved_style = skin;
  SkinAnimationPtr bg_anim;
  SkinAnimationPtr pbg_anim;
  std::vector<SkinAnimationPtr> sprite_anims;
  sprite_anims.reserve(skin.sprites.size());

  // Collect incoming asset references and pre-inspect bytes/PNG headers BEFORE
  // decoding any animated frames so over-budget combos fail with zero wasted
  // WIC decodes and peak resident animated memory never exceeds 32 MiB.
  std::vector<const SkinAssetRef*> slot_assets;
  if (resolved_style.has_background)
    slot_assets.push_back(&resolved_style.background.asset);
  if (resolved_style.has_preedit_background)
    slot_assets.push_back(&resolved_style.preedit_background.asset);
  for (const auto& sp : resolved_style.sprites) {
    slot_assets.push_back(&sp.asset);
  }

  std::set<std::wstring> incoming_keys;
  std::map<std::wstring, std::vector<uint8_t>> preloaded_bytes;
  std::map<std::wstring, SkinPngInfo> preloaded_png_info;
  std::set<std::wstring> seen_planned_anim_keys;
  uint64_t planned_pixels = 0;
  uint64_t planned_unique_animated_bytes = 0;
  uint64_t planned_new_animated_bytes = 0;
  std::string err;

  for (const SkinAssetRef* ref : slot_assets) {
    const std::wstring key = BuildAssetCacheKey(*ref, provider);
    incoming_keys.insert(key);

    const AssetCacheEntry* cached_entry = nullptr;
    for (const auto& entry : asset_cache_) {
      if (entry.key == key) {
        cached_entry = &entry;
        break;
      }
    }
    if (cached_entry && cached_entry->animation) {
      const uint64_t px =
          static_cast<uint64_t>(cached_entry->animation->width) *
          static_cast<uint64_t>(cached_entry->animation->height);
      if (px > kSkinImageMaxPixels) {
        return cache_failure("Image pixel count exceeds allowed limit");
      }
      if (planned_pixels > kSkinCombinedMaxPixels ||
          px > kSkinCombinedMaxPixels - planned_pixels) {
        return cache_failure("Combined decoded skin pixels exceed limit");
      }
      planned_pixels += px;
      if (cached_entry->animation->is_animated &&
          seen_planned_anim_keys.insert(key).second) {
        const uint64_t anim_bytes =
            cached_entry->animation->retained_memory_bytes;
        if (anim_bytes > kSkinApngMaxMemoryBytes ||
            planned_unique_animated_bytes >
                kSkinApngMaxMemoryBytes - anim_bytes) {
          return cache_failure(
              "Combined animated skin memory exceeds 32 MiB budget");
        }
        planned_unique_animated_bytes += anim_bytes;
      }
      continue;
    }

    if (preloaded_bytes.find(key) == preloaded_bytes.end()) {
      ++counters_.asset_opens;
      std::vector<uint8_t> bytes;
      if (!provider.LoadAssetBytes(*ref, &bytes, &err)) {
        return cache_failure(err.empty() ? "Failed to load skin asset image"
                                         : err);
      }
      if (HasPngSignature(bytes)) {
        SkinPngLimits full_limits;
        SkinPngInfo info;
        if (!InspectSkinPng(bytes, full_limits, &info, &err)) {
          return cache_failure(err.empty() ? "Invalid PNG/APNG skin asset"
                                           : err);
        }
        const uint64_t px =
            static_cast<uint64_t>(info.width) * static_cast<uint64_t>(info.height);
        if (px > kSkinImageMaxPixels) {
          return cache_failure("Image pixel count exceeds allowed limit");
        }
        preloaded_png_info.emplace(key, info);
        if (info.is_animated && seen_planned_anim_keys.insert(key).second) {
          if (info.total_frame_memory_bytes > kSkinApngMaxMemoryBytes ||
              planned_unique_animated_bytes >
                  kSkinApngMaxMemoryBytes - info.total_frame_memory_bytes) {
            return cache_failure(
                "Combined animated skin memory exceeds 32 MiB budget");
          }
          planned_unique_animated_bytes += info.total_frame_memory_bytes;
          planned_new_animated_bytes += info.total_frame_memory_bytes;
        }
      }
      preloaded_bytes.emplace(key, std::move(bytes));
    }

    const auto info_it = preloaded_png_info.find(key);
    if (info_it != preloaded_png_info.end()) {
      const uint64_t px = static_cast<uint64_t>(info_it->second.width) *
                          static_cast<uint64_t>(info_it->second.height);
      if (planned_pixels > kSkinCombinedMaxPixels ||
          px > kSkinCombinedMaxPixels - planned_pixels) {
        return cache_failure("Combined decoded skin pixels exceed limit");
      }
      planned_pixels += px;
    }
  }

  // Release old active references and evict unreferenced animated cache entries
  // BEFORE decoding any new animation so switch peak never exceeds 32 MiB.
  last_frame_.reset();
  active_background_.reset();
  active_preedit_background_.reset();
  active_sprites_.clear();
  if (planned_new_animated_bytes > 0) {
    EvictAnimatedCacheForIncoming(planned_new_animated_bytes, incoming_keys);
    const uint64_t resident_after_evict = CurrentResidentAnimatedBytes();
    if (planned_new_animated_bytes > kSkinApngMaxMemoryBytes ||
        resident_after_evict >
            kSkinApngMaxMemoryBytes - planned_new_animated_bytes) {
      return cache_failure(
          "Combined animated skin memory exceeds 32 MiB budget");
    }
  }

  uint64_t combined_pixels = 0;
  uint64_t active_animated_memory = 0;
  std::set<std::wstring> seen_animated_keys;
  std::vector<SkinAnimationPtr> in_flight_anims;

  auto track_animated_budget = [&](const std::wstring& key,
                                   const SkinAnimationPtr& anim) -> bool {
    if (!anim || !anim->is_animated)
      return true;
    if (seen_animated_keys.insert(key).second) {
      if (anim->retained_memory_bytes > kSkinApngMaxMemoryBytes ||
          active_animated_memory >
              kSkinApngMaxMemoryBytes - anim->retained_memory_bytes) {
        return false;
      }
      active_animated_memory += anim->retained_memory_bytes;
    }
    return true;
  };

  auto remaining_anim_budget_for = [&](const SkinAssetRef& asset) -> uint64_t {
    const std::wstring expected_key = BuildAssetCacheKey(asset, provider);
    if (seen_animated_keys.count(expected_key) != 0)
      return kSkinApngMaxMemoryBytes;
    return (active_animated_memory <= kSkinApngMaxMemoryBytes)
               ? (kSkinApngMaxMemoryBytes - active_animated_memory)
               : 0ULL;
  };

  auto load_slot = [&](const SkinAssetRef& asset,
                       uint64_t max_pixels,
                       uint64_t max_anim_bytes,
                       std::wstring* out_key) -> SkinAnimationPtr {
    const std::wstring expected_key = BuildAssetCacheKey(asset, provider);
    const auto b_it = preloaded_bytes.find(expected_key);
    const auto i_it = preloaded_png_info.find(expected_key);
    return LoadOrDecodeAsset(
        asset, provider, max_pixels, max_anim_bytes,
        (b_it != preloaded_bytes.end()) ? &b_it->second : nullptr,
        (i_it != preloaded_png_info.end()) ? &i_it->second : nullptr,
        &incoming_keys, &in_flight_anims, out_key, &err);
  };

  auto prepare_bg = [&](SkinBackground* bg, SkinAnimationPtr* out_anim,
                        const char* label) -> bool {
    const uint64_t remaining = (combined_pixels <= kSkinCombinedMaxPixels)
                                   ? (kSkinCombinedMaxPixels - combined_pixels)
                                   : 0ULL;
    const uint64_t remaining_anim = remaining_anim_budget_for(bg->asset);
    std::wstring key;
    *out_anim = load_slot(bg->asset, remaining, remaining_anim, &key);
    if (!*out_anim) {
      if (err.empty())
        err = std::string("Failed to load ") + label + " image";
      return false;
    }
    if (!track_animated_budget(key, *out_anim)) {
      err = "Combined animated skin memory exceeds 32 MiB budget";
      return false;
    }
    in_flight_anims.push_back(*out_anim);
    bg->asset.width = (*out_anim)->width;
    bg->asset.height = (*out_anim)->height;
    combined_pixels += static_cast<uint64_t>((*out_anim)->width) *
                       static_cast<uint64_t>((*out_anim)->height);
    if (bg->mode == SkinBgMode::NineSlice) {
      if (static_cast<int64_t>(bg->slice.left) + bg->slice.right >=
              static_cast<int64_t>((*out_anim)->width) ||
          static_cast<int64_t>(bg->slice.top) + bg->slice.bottom >=
              static_cast<int64_t>((*out_anim)->height)) {
        err = "Nine-slice insets leave non-positive center";
        return false;
      }
    }
    return true;
  };

  if (resolved_style.has_background &&
      !prepare_bg(&resolved_style.background, &bg_anim, "background")) {
    return cache_failure(err);
  }
  if (resolved_style.has_preedit_background &&
      !prepare_bg(&resolved_style.preedit_background, &pbg_anim,
                  "preedit background")) {
    return cache_failure(err);
  }

  for (size_t i = 0; i < resolved_style.sprites.size(); ++i) {
    const uint64_t remaining = (combined_pixels <= kSkinCombinedMaxPixels)
                                   ? (kSkinCombinedMaxPixels - combined_pixels)
                                   : 0ULL;
    const uint64_t remaining_anim =
        remaining_anim_budget_for(resolved_style.sprites[i].asset);
    std::wstring key;
    SkinAnimationPtr sp_anim =
        load_slot(resolved_style.sprites[i].asset, remaining, remaining_anim,
                  &key);
    if (!sp_anim) {
      return cache_failure(err.empty() ? "Failed to load sprite image" : err);
    }
    if (!track_animated_budget(key, sp_anim)) {
      return cache_failure("Combined animated skin memory exceeds 32 MiB budget");
    }
    in_flight_anims.push_back(sp_anim);
    resolved_style.sprites[i].asset.width = sp_anim->width;
    resolved_style.sprites[i].asset.height = sp_anim->height;
    combined_pixels += static_cast<uint64_t>(sp_anim->width) *
                       static_cast<uint64_t>(sp_anim->height);
    sprite_anims.push_back(std::move(sp_anim));
  }

  if (combined_pixels > kSkinCombinedMaxPixels) {
    return cache_failure("Combined decoded skin pixels exceed limit");
  }

  if (!bg_anim && !pbg_anim && sprite_anims.empty()) {
    return cache_failure("Skin contains no decoded images");
  }

  has_last_ = true;
  last_provider_ptr_ = prov_ptr;
  last_provider_epoch_ = prov_epoch;
  last_style_ = skin;
  last_ok_ = true;
  last_error_.clear();

  prepared_style_ = std::move(resolved_style);
  active_background_ = std::move(bg_anim);
  active_preedit_background_ = std::move(pbg_anim);
  active_sprites_ = std::move(sprite_anims);
  animation_epoch_ = std::chrono::steady_clock::now();
  RecordResidentAnimatedPeak();

  result.ok = true;
  result.frame = AdvanceAnimation(0);
  return result;
}

void ApplySkinColorsToStyle(const SkinStyle& skin, UIStyle* target) {
  if (!target || skin.color_mask == 0)
    return;
  const auto& keys = GetColorKeys();
  for (size_t i = 0; i < keys.size() && i < kSkinColorCount; ++i) {
    if (skin.color_mask & (1u << i)) {
      if (int* field = GetStyleColorField(*target, keys[i])) {
        *field = static_cast<int>(skin.colors[i]);
      }
    }
  }
}

}  // namespace weasel
