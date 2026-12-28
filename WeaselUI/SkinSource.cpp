// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinSource.h"
#include "d2d.h"

#include <WeaselStyleColor.h>
#include <wincodec.h>

#include <algorithm>
#include <limits>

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

bool DecodeStaticImageBytes(const std::vector<uint8_t>& bytes,
                            uint64_t asset_revision,
                            uint64_t unique_id,
                            uint64_t max_pixels,
                            std::shared_ptr<const SkinDecodedImage>* out,
                            std::string* error_detail) {
  if (!out)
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
  decoded->unique_id = unique_id;
  decoded->pbgra.resize(static_cast<size_t>(total_bytes64));

  hr = converter->CopyPixels(nullptr, decoded->stride,
                             static_cast<UINT>(decoded->pbgra.size()),
                             decoded->pbgra.data());
  if (FAILED(hr)) {
    if (error_detail)
      *error_detail = "Failed to copy decoded image pixels";
    return false;
  }

  *out = std::move(decoded);
  return true;
}

}  // namespace

fs::path ResolveSkinUserRootDir() {
  std::wstring dir;
  if (QueryRegString(HKEY_CURRENT_USER, L"Software\\Rime\\Hare",
                     L"RimeUserDir", 0, &dir)) {
    return fs::path(dir);
  }
  wchar_t expanded[MAX_PATH] = {};
  const DWORD len =
      ExpandEnvironmentStringsW(L"%AppData%\\Rime", expanded, _countof(expanded));
  if (len > 0 && len < _countof(expanded)) {
    return fs::path(expanded);
  }
  return fs::path();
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
  image_cache_.clear();
  cache_clock_ = 0;
}

std::shared_ptr<const SkinDecodedImage> SkinSource::LoadOrDecodeImage(
    const SkinAssetRef& asset,
    ISkinAssetProvider& provider,
    uint64_t max_pixels,
    std::string* error_detail) {
  const std::wstring cache_key =
      std::to_wstring(reinterpret_cast<uintptr_t>(&provider)) + L"|" +
      std::to_wstring(provider.CacheEpoch()) + L"|" +
      std::to_wstring(static_cast<int>(asset.root)) + L"|" +
      AsciiToWide(asset.skin_id) + L"|" + asset.filename + L"|" +
      std::to_wstring(asset.revision);

  for (auto& entry : image_cache_) {
    if (entry.key == cache_key) {
      const uint64_t cached_pixels =
          static_cast<uint64_t>(entry.image->width) *
          static_cast<uint64_t>(entry.image->height);
      if (cached_pixels > (std::min)(kSkinImageMaxPixels, max_pixels)) {
        if (error_detail) {
          *error_detail = (cached_pixels > kSkinImageMaxPixels)
                              ? "Image pixel count exceeds allowed limit"
                              : "Combined decoded skin pixels exceed limit";
        }
        return nullptr;
      }
      entry.last_used = ++cache_clock_;
      return entry.image;
    }
  }

  ++counters_.asset_opens;
  std::vector<uint8_t> bytes;
  if (!provider.LoadAssetBytes(asset, &bytes, error_detail)) {
    return nullptr;
  }

  ++counters_.wic_decodes;
  std::shared_ptr<const SkinDecodedImage> decoded;
  if (!DecodeStaticImageBytes(bytes, asset.revision, next_image_id_++,
                              max_pixels, &decoded, error_detail)) {
    return nullptr;
  }

  if (image_cache_.size() >= kMaxCachedImages) {
    auto oldest = std::min_element(
        image_cache_.begin(), image_cache_.end(),
        [](const ImageCacheEntry& a, const ImageCacheEntry& b) {
          return a.last_used < b.last_used;
        });
    image_cache_.erase(oldest);
  }
  image_cache_.push_back({cache_key, decoded, ++cache_clock_});
  return decoded;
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
    image_cache_.clear();
    cache_clock_ = 0;
    result.ok = false;
    result.error_detail = msg;
    return result;
  };

  if (!IsValidSkinStyle(skin)) {
    return cache_failure("Skin style failed contract validation");
  }

  auto frame = std::make_shared<SkinFrame>();
  frame->revision = skin.revision;
  frame->style = skin;
  frame->next_frame_time = std::nullopt;

  uint64_t combined_pixels = 0;
  std::string err;

  if (skin.has_background) {
    frame->background = LoadOrDecodeImage(skin.background.asset, provider,
                                          kSkinCombinedMaxPixels, &err);
    if (!frame->background) {
      return cache_failure(err.empty() ? "Failed to load background image"
                                       : err);
    }
    frame->style.background.asset.width = frame->background->width;
    frame->style.background.asset.height = frame->background->height;
    combined_pixels += static_cast<uint64_t>(frame->background->width) *
                       static_cast<uint64_t>(frame->background->height);

    if (skin.background.mode == SkinBgMode::NineSlice) {
      if (static_cast<int64_t>(skin.background.slice.left) +
                  skin.background.slice.right >=
              static_cast<int64_t>(frame->background->width) ||
          static_cast<int64_t>(skin.background.slice.top) +
                  skin.background.slice.bottom >=
              static_cast<int64_t>(frame->background->height)) {
        return cache_failure("Nine-slice insets leave non-positive center");
      }
    }
  }

  if (skin.has_sprite) {
    const uint64_t remaining_pixels =
        (combined_pixels <= kSkinCombinedMaxPixels)
            ? (kSkinCombinedMaxPixels - combined_pixels)
            : 0ULL;
    frame->sprite = LoadOrDecodeImage(skin.sprite.asset, provider,
                                      remaining_pixels, &err);
    if (!frame->sprite) {
      return cache_failure(err.empty() ? "Failed to load sprite image" : err);
    }
    frame->style.sprite.asset.width = frame->sprite->width;
    frame->style.sprite.asset.height = frame->sprite->height;
    combined_pixels += static_cast<uint64_t>(frame->sprite->width) *
                       static_cast<uint64_t>(frame->sprite->height);
  }

  if (combined_pixels > kSkinCombinedMaxPixels) {
    return cache_failure("Combined decoded skin pixels exceed limit");
  }

  if (!frame->background && !frame->sprite) {
    return cache_failure("Skin contains no decoded images");
  }

  has_last_ = true;
  last_provider_ptr_ = prov_ptr;
  last_provider_epoch_ = prov_epoch;
  last_style_ = skin;
  last_ok_ = true;
  last_frame_ = frame;
  last_error_.clear();

  result.ok = true;
  result.frame = frame;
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
