# Vendored libyaml

- Upstream repository: https://github.com/yaml/libyaml
- Tag: `0.2.7`
- Commit SHA: `1ebd83d894d4fc476a23977e85a2164c28aadf6b`
- Archive URL: https://github.com/yaml/libyaml/archive/refs/tags/0.2.7.zip
- License: MIT (see `License` in this directory)

## Included Files

- `include/yaml.h`
- `src/api.c`, `src/dumper.c`, `src/emitter.c`, `src/loader.c`, `src/parser.c`, `src/reader.c`, `src/scanner.c`, `src/writer.c`, `src/yaml_private.h`
- `src/config.h` (pinned MSVC static build configuration matching `cmake/config.h.in` for 0.2.7)
- `License`

## Build Configuration

Compiled statically into executable-layer targets (`RimeWithWeasel` and `TestSkinCore`) with `HAVE_CONFIG_H`, `YAML_DECLARE_STATIC`, and `_CRT_SECURE_NO_WARNINGS`. Never linked into `WeaselUI`, `WeaselIPC`, or `WeaselTSF` (`hare.dll` / `harex64.dll`).
