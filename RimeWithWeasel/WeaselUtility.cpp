#include "stdafx.h"
#include <filesystem>
#include <string>
#include <HareUserDirectory.h>
#include <WeaselUtility.h>

fs::path WeaselUserDataPath() {
  const hare::UserDirectoryResolution resolved =
      hare::ResolveHareUserDirectory();
  if (!resolved.ok()) {
    LOG(ERROR) << "Failed to resolve Hare user directory (error="
               << static_cast<int>(resolved.error) << ").";
    return fs::path();
  }
  return resolved.path;
}

fs::path WeaselSharedDataPath() {
  wchar_t _path[MAX_PATH] = {0};
  GetModuleFileNameW(NULL, _path, _countof(_path));
  return fs::path(_path).remove_filename().append("data");
}

std::string GetCustomResource(const char* name, const char* type) {
  const HINSTANCE module = 0;  // main executable
  HRSRC hRes = FindResourceA(module, name, type);
  if (hRes) {
    HGLOBAL hData = LoadResource(module, hRes);
    if (hData) {
      const char* data = (const char*)::LockResource(hData);
      size_t size = ::SizeofResource(module, hRes);

      if (data && size) {
        if (data[size - 1] == '\0')  // null-terminated string
          size--;
        return std::string(data, size);
      }
    }
  }

  return std::string();
}
