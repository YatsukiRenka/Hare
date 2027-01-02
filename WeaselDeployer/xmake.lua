-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Copyright (C) 2026 Yatsuki Renka

local function slint_target_arch()
  return is_arch("x86") and "Win32" or "x64"
end

local function slint_sdk_root()
  return path.join(os.projectdir(), "deps", "slint", "1.19.1")
end

local function slint_generated_dir(target)
  return path.join(target:autogendir(), "slint")
end

target("HareThirdParty")
  set_kind("static")
  set_languages("c11")
  add_includedirs(
    "$(projectdir)/third_party/libyaml/include",
    "$(projectdir)/third_party/libyaml/src",
    "$(projectdir)/third_party/miniz",
    "$(projectdir)/third_party/argon2"
  )
  add_cxflags("/TC", "/Zc:threadSafeInit-", {force = true})
  add_files(
    "$(projectdir)/third_party/libyaml/src/api.c",
    "$(projectdir)/third_party/libyaml/src/dumper.c",
    "$(projectdir)/third_party/libyaml/src/emitter.c",
    "$(projectdir)/third_party/libyaml/src/loader.c",
    "$(projectdir)/third_party/libyaml/src/parser.c",
    "$(projectdir)/third_party/libyaml/src/reader.c",
    "$(projectdir)/third_party/libyaml/src/scanner.c",
    "$(projectdir)/third_party/libyaml/src/writer.c",
    {defines = {"HAVE_CONFIG_H", "YAML_DECLARE_STATIC", "_CRT_SECURE_NO_WARNINGS"}}
  )
  add_files(
    "$(projectdir)/third_party/miniz/miniz.c",
    "$(projectdir)/third_party/miniz/miniz_tinfl.c",
    "$(projectdir)/third_party/miniz/miniz_zip.c",
    {defines = {"MINIZ_NO_STDIO", "MINIZ_NO_ZLIB_APIS", "MINIZ_NO_DEFLATE_APIS", "MINIZ_NO_TIME", "_CRT_SECURE_NO_WARNINGS"}}
  )
  add_files(
    "$(projectdir)/third_party/argon2/argon2.c",
    "$(projectdir)/third_party/argon2/core.c",
    "$(projectdir)/third_party/argon2/encoding.c",
    "$(projectdir)/third_party/argon2/ref.c",
    "$(projectdir)/third_party/argon2/thread.c",
    "$(projectdir)/third_party/argon2/blake2/blake2b.c",
    {defines = {"_CRT_SECURE_NO_WARNINGS"}}
  )

target("HareDeployerCore")
  set_kind("static")
  set_languages("c++17")
  add_deps("HareThirdParty")
  add_defines("WIN32", "_LIB", "UNICODE", "_UNICODE", "YAML_DECLARE_STATIC")
  add_cxflags("/Zc:threadSafeInit-")
  add_includedirs(
    "$(projectdir)/include",
    "$(projectdir)/librime/include",
    "$(projectdir)/third_party/libyaml/include",
    "$(projectdir)/third_party/miniz",
    "$(projectdir)/WeaselDeployer"
  )
  add_files(
    "AdvancedSettings.cpp",
    "AppearancePanel.cpp",
    "AppearancePreview.cpp",
    "AppearanceSettings.cpp",
    "AppearanceSettingsController.cpp",
    "CloudSettingsController.cpp",
    "ConfigurationPanel.cpp",
    "CustomYamlPatch.cpp",
    "DictionaryController.cpp",
    "ExternalRimeTools.cpp",
    "FontCatalog.cpp",
    "GeneralPanel.cpp",
    "GeneralSettingsController.cpp",
    "ImportDeployment.cpp",
    "ImportFileTransaction.cpp",
    "ImportPanel.cpp",
    "ImportSettingsController.cpp",
    "PluginPanel.cpp",
    "PluginSettings.cpp",
    "PluginsSettingsController.cpp",
    "SchemasPanel.cpp",
    "SchemasSettingsController.cpp",
    "SettingsConfiguration.cpp",
    "SettingsDeployment.cpp",
    "SettingsDescriptors.cpp",
    "SettingsRime.cpp",
    "SettingsSession.cpp",
    "SettingsWorker.cpp",
    "ShortcutKeys.cpp",
    "ShortcutSettings.cpp",
    "ShortcutsSettingsController.cpp",
    "ShortcutYaml.cpp",
    "SkinCatalog.cpp",
    "SkinImporter.cpp",
    "SkinPanel.cpp",
    "SkinsSettingsController.cpp",
    "SkinStore.cpp",
    "SsfArchive.cpp",
    "SsfSkinConfig.cpp",
    "SwitcherSettings.cpp",
    "SymbolPanel.cpp",
    "SymbolSettings.cpp",
    "UserDataImport.cpp",
    "UserDictionaryService.cpp",
    "UserDictionarySnapshot.cpp",
    "WorkspaceDeployment.cpp"
  )

target("WeaselDeployer")
  set_kind("binary")
  set_basename("HareDeployer")
  set_languages("c++17")
  add_defines("WIN32", "HARE_SETTINGS_UI_SLINT")
  add_cxflags("/Zc:threadSafeInit-")
  add_includedirs(
    "$(projectdir)/include",
    "$(projectdir)/third_party/argon2",
    "$(projectdir)/third_party/miniz",
    "$(projectdir)/librime/include",
    "$(projectdir)/WeaselDeployer"
  )
  add_files(
    "../RimeWithWeasel/WeaselUtility.cpp",
    "CloudCrypto.cpp",
    "CloudHttp.cpp",
    "CloudSnapshot.cpp",
    "CloudStorage.cpp",
    "CloudSync.cpp",
    "S3Backend.cpp",
    "SettingsAppearance.cpp",
    "SettingsProduction.cpp",
    "SettingsDropTarget.cpp",
    "WebDavBackend.cpp",
    "WorkerBackend.cpp",
    "Configurator.cpp",
    "DictManagementDialog.cpp",
    "FontSettingDialog.cpp",
    "stdafx.cpp",
    "SwitcherSettingsDialog.cpp",
    "UIStyleSettings.cpp",
    "UIStyleSettingsDialog.cpp",
    "WeaselDeployer.cpp"
  )
  add_files(
    "NativeSettingsWindow.cpp",
    "SettingsBindings.cpp",
    "PreviewImageAdapter.cpp",
    {
      defines = {"NOMINMAX"},
      cxxflags = {"/std:c++20", "/utf-8", "/bigobj"},
    }
  )
  add_rules("add_rcfiles", "use_weaselconstants", "subcmd")
  add_deps("WeaselIPC", "RimeWithWeasel", "WeaselUI", "HareThirdParty", "HareDeployerCore")
  add_links(
    "rime", "xmllite", "urlmon", "shlwapi", "dwrite", "d2d1", "dcomp",
    "dxgi", "d3d11", "shcore", "windowscodecs", "imm32", "kernel32",
    "user32", "gdi32", "winspool", "comdlg32", "advapi32", "shell32",
    "ole32", "oleaut32", "uuid", "bcrypt", "crypt32", "dwmapi", "comctl32",
    "slint_cpp.dll", "delayimp"
  )
  add_files("$(projectdir)/PerMonitorHighDPIAware.manifest")
  add_ldflags("/DEBUG /OPT:REF /OPT:ICF /LARGEADDRESSAWARE /ERRORREPORT:QUEUE /DELAYLOAD:slint_cpp.dll")

  on_load(function(target)
    local sdk_arch = path.join(slint_sdk_root(), slint_target_arch())
    target:add("includedirs",
      slint_generated_dir(target),
      path.join(sdk_arch, "include", "slint"),
      path.join(sdk_arch, "include")
    )
    target:add("linkdirs", path.join(sdk_arch, "lib"))
  end)

  before_build(function(target)
    local target_dir = path.join(target:targetdir(), target:name())
    if not os.exists(target_dir) then
      os.mkdir(target_dir)
    end
    target:set("targetdir", target_dir)

    local sdk_root = slint_sdk_root()
    local sdk_arch = path.join(sdk_root, slint_target_arch())
    local compiler = path.join(sdk_root, "host", "x64", "bin", "slint-compiler.exe")
    local dll = path.join(sdk_arch, "bin", "slint_cpp.dll")
    local implib = path.join(sdk_arch, "lib", "slint_cpp.dll.lib")
    local manifest = path.join(sdk_arch, "manifest.json")
    assert(os.isfile(compiler), "Slint host compiler not found at " .. compiler .. ". Run 'cmd /c tools\\build-slint.bat' first.")
    assert(os.isfile(dll), "Slint runtime DLL not found at " .. dll .. ". Run 'cmd /c tools\\build-slint.bat' first.")
    assert(os.isfile(implib), "Slint import lib not found at " .. implib .. ". Run 'cmd /c tools\\build-slint.bat' first.")
    assert(os.isfile(manifest), "Slint manifest not found at " .. manifest .. ". Run 'cmd /c tools\\build-slint.bat' first.")

    local gen_dir = slint_generated_dir(target)
    os.mkdir(gen_dir)
    local src = path.join(os.scriptdir(), "slint", "SettingsApp.slint")
    local out_h = path.join(gen_dir, "SettingsApp.h")
    local tmp_h = path.join(gen_dir, "SettingsApp.h.tmp")
    local depfile = path.join(gen_dir, "SettingsApp.d")
    os.vrunv(compiler, {src, "-f", "cpp", "-o", tmp_h, "--depfile", depfile, "--style", "fluent", "--embed-resources=embed-files"})
    if not os.isfile(out_h) or io.readfile(out_h, {encoding = "binary"}) ~= io.readfile(tmp_h, {encoding = "binary"}) then
      os.cp(tmp_h, out_h)
    end
  end)

  after_build(function(target)
    local out_dir = is_arch("x86") and "$(projectdir)/output/Win32" or "$(projectdir)/output"
    local sdk_arch = path.join(slint_sdk_root(), slint_target_arch())
    os.mkdir(out_dir)
    os.cp(path.join(target:targetdir(), "HareDeployer.exe"), out_dir)
    os.cp(path.join(target:targetdir(), "HareDeployer.pdb"), out_dir)
    os.cp(path.join(sdk_arch, "bin", "slint_cpp.dll"), out_dir)
    for _, redist in ipairs(os.files(path.join(sdk_arch, "redist", "*.dll"))) do
      os.cp(redist, out_dir)
    end
  end)
