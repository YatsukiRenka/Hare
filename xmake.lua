-- 工作区的xmake.lua
set_project("weasel")

-- 定义全局变量
set_xmakever("2.9.4")
set_languages("c++17")
set_runtimes("MT")  -- 设置运行时库为静态链接，避免/MD与/MT冲突
add_defines("UNICODE", "_UNICODE")
add_defines("WINDOWS")
add_defines("MSVC")
local function read_hare_version(root_dir)
  local version_path = path.join(root_dir, "VERSION")
  local raw = io.readfile(version_path)
  assert(raw, "VERSION file not found: " .. version_path)
  local trimmed = raw:gsub("^%s+", ""):gsub("%s+$", "")
  local maj, min, pat = trimmed:match("^(%d+)%.(%d+)%.(%d+)$")
  assert(maj and min and pat, "Invalid VERSION value: " .. trimmed)
  for _, part in ipairs({maj, min, pat}) do
    assert(#part <= 5 and (part == "0" or part:sub(1, 1) ~= "0"), "Invalid VERSION component: " .. part)
    local n = tonumber(part)
    assert(n and n >= 0 and n <= 65535, "VERSION component out of range (0..65535): " .. part)
  end
  return maj, min, pat
end

local _v_maj, _v_min, _v_pat = read_hare_version(os.scriptdir())
local _v_major = os.getenv("VERSION_MAJOR") or _v_maj
local _v_minor = os.getenv("VERSION_MINOR") or _v_min
local _v_patch = os.getenv("VERSION_PATCH") or _v_pat
local _v_build = os.getenv("WEASEL_BUILD") or "0"
local _v_quad = _v_major .. "." .. _v_minor .. "." .. _v_patch .. "." .. _v_build
local _v_file = os.getenv("FILE_VERSION") or _v_quad
local _v_prod = os.getenv("PRODUCT_VERSION") or _v_quad

local _build_ver_path = path.join(os.scriptdir(), "include", "HareBuildVersion.h")
if not os.isfile(_build_ver_path) then
  local _build_ver_tpl = io.readfile(_build_ver_path .. ".template")
  if _build_ver_tpl then
    io.writefile(_build_ver_path, (_build_ver_tpl:gsub("%$PRODUCT_VERSION", _v_prod)))
  end
end

add_defines(
  "VERSION_MAJOR=" .. _v_major,
  "VERSION_MINOR=" .. _v_minor,
  "VERSION_PATCH=" .. _v_patch,
  "WEASEL_BUILD=" .. _v_build,
  "PRODUCT_VERSION=" .. _v_prod
)

add_includedirs("$(projectdir)/include")
-- 设置Boost库的全局路径
boost_root = os.getenv("BOOST_ROOT")
boost_include_path = boost_root
boost_lib_path = boost_root .. "/stage/lib"
add_includedirs(boost_include_path)
add_linkdirs(boost_lib_path)
add_cxflags("/utf-8 /MP /O2 /Oi /Gm- /EHsc /MT /GS /Gy /fp:precise /Zc:wchar_t /Zc:forScope /Zc:inline /external:W3 /Gd /TP")
add_ldflags("/TLBID:1 /DYNAMICBASE /NXCOMPAT")

-- 全局ATL lib路径
local atl_lib_dir = ''
dpi_manifest = ''
for include in string.gmatch(os.getenv("include"), "([^;]+)") do
  if atl_lib_dir=='' and include:match(".*ATLMFC\\include\\?$") then
    atl_lib_dir = include:replace("include$", "lib")
    dpi_manifest = include:replace("ATLMFC\\include$", "Include\\Manifest\\PerMonitorHighDPIAware.manifest")
  end
  add_includedirs(include)
end

add_includedirs("$(projectdir)/include/wtl")

if is_arch("x64") then
  add_linkdirs("$(projectdir)/lib64")
  add_linkdirs(atl_lib_dir .. "/x64")
elseif is_arch("x86") then
  add_linkdirs("$(projectdir)/lib")
  add_linkdirs(atl_lib_dir .. "/x86")
elseif is_arch("arm") then
  add_linkdirs(atl_lib_dir .. "/arm")
elseif is_arch("arm64") then
  add_linkdirs(atl_lib_dir .. "/arm64")
end

add_links("atls", "shell32", "advapi32", "gdi32", "user32", "uuid", "ole32")

includes("WeaselIPC", "WeaselUI", "WeaselTSF")

if is_arch("x64") or is_arch("x86") then
  includes("RimeWithWeasel", "WeaselIPCServer", "WeaselServer", "WeaselDeployer")
end

if is_arch("x86") then
  includes("WeaselSetup")
end

if is_mode("debug") then
  includes("test/TestWeaselIPC")
  includes("test/TestResponseParser")
else
  add_cxflags("/GL")
  add_ldflags("/LTCG /INCREMENTAL:NO", {force = true})
end

rule("subcmd")
  on_load(function(target)
    target:add("ldflags", "/SUBSYSTEM:CONSOLE")
  end)
rule("subwin")
  on_load(function(target)
    target:add("ldflags", "/SUBSYSTEM:WINDOWS")
  end)

rule("add_rcfiles")
  on_load(function(target)
    local version_path = path.join(os.projectdir(), "VERSION")
    local raw = io.readfile(version_path)
    assert(raw, "VERSION file not found: " .. version_path)
    local trimmed = raw:gsub("^%s+", ""):gsub("%s+$", "")
    local maj, min, pat = trimmed:match("^(%d+)%.(%d+)%.(%d+)$")
    assert(maj and min and pat, "Invalid VERSION value: " .. trimmed)
    for _, part in ipairs({maj, min, pat}) do
      assert(#part <= 5 and (part == "0" or part:sub(1, 1) ~= "0"), "Invalid VERSION component: " .. part)
      local n = tonumber(part)
      assert(n and n >= 0 and n <= 65535, "VERSION component out of range (0..65535): " .. part)
    end
    local v_maj = os.getenv("VERSION_MAJOR") or maj
    local v_min = os.getenv("VERSION_MINOR") or min
    local v_pat = os.getenv("VERSION_PATCH") or pat
    local v_bld = os.getenv("WEASEL_BUILD") or "0"
    local v_quad = v_maj .. "." .. v_min .. "." .. v_pat .. "." .. v_bld
    target:add("files", path.join(target:scriptdir(), "*.rc"),
      {defines = {
        "VERSION_MAJOR=" .. v_maj,
        "VERSION_MINOR=" .. v_min,
        "VERSION_PATCH=" .. v_pat,
        "WEASEL_BUILD=" .. v_bld,
        "FILE_VERSION=" .. (os.getenv("FILE_VERSION") or v_quad),
        "PRODUCT_VERSION=" .. (os.getenv("PRODUCT_VERSION") or v_quad)
      }})
  end)
rule("use_weaselconstants")
  on_load(function(target)
    function check_include_weasel_constants_in_dir(dir)
      local files = os.files(path.join(dir, "**.h"))
      table.join2(files, os.files(path.join(dir, "**.cpp")))
      for _, file in ipairs(files) do
        local content = io.readfile(file)
        if content:find('#include%s+"WeaselConstants%.h"') or content:find('#include%s+<WeaselConstants%.h>') then
          return true
        end
      end
      return false
    end
    if check_include_weasel_constants_in_dir(target:scriptdir()) then
      local version_path = path.join(os.projectdir(), "VERSION")
      local raw = io.readfile(version_path)
      assert(raw, "VERSION file not found: " .. version_path)
      local trimmed = raw:gsub("^%s+", ""):gsub("%s+$", "")
      local maj, min, pat = trimmed:match("^(%d+)%.(%d+)%.(%d+)$")
      assert(maj and min and pat, "Invalid VERSION value: " .. trimmed)
      for _, part in ipairs({maj, min, pat}) do
        assert(#part <= 5 and (part == "0" or part:sub(1, 1) ~= "0"), "Invalid VERSION component: " .. part)
        local n = tonumber(part)
        assert(n and n >= 0 and n <= 65535, "VERSION component out of range (0..65535): " .. part)
      end
      local v_maj = os.getenv("VERSION_MAJOR") or maj
      local v_min = os.getenv("VERSION_MINOR") or min
      local v_pat = os.getenv("VERSION_PATCH") or pat
      local v_bld = os.getenv("WEASEL_BUILD") or "0"
      local v_quad = v_maj .. "." .. v_min .. "." .. v_pat .. "." .. v_bld
      target:add("rcflags", {
        "/dVERSION_MAJOR=" .. v_maj,
        "/dVERSION_MINOR=" .. v_min,
        "/dVERSION_PATCH=" .. v_pat,
        "/dWEASEL_BUILD=" .. v_bld,
        "/dFILE_VERSION=" .. (os.getenv("FILE_VERSION") or v_quad),
        "/dPRODUCT_VERSION=" .. (os.getenv("PRODUCT_VERSION") or v_quad)
      })
    end
  end)
