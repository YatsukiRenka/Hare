# Vendored miniz (Read-Only ZIP Subset)

- Upstream repository: https://github.com/richgel999/miniz
- Tag: `3.1.2`
- Commit SHA: `77d0dce8627735138c51770d1799a1ef48f2117d`
- Archive URL: https://github.com/richgel999/miniz/archive/refs/tags/3.1.2.zip
- License: MIT (see `LICENSE` in this directory)

## Included Files

- `miniz.h`, `miniz.c` (CRC-32 and default allocator helpers only)
- `miniz_common.h`, `miniz_export.h` (static empty export macro)
- `miniz_tdef.h` (included by `miniz.h`; `miniz_tdef.c` is intentionally omitted)
- `miniz_tinfl.h`, `miniz_tinfl.c` (inflate decompressor)
- `miniz_zip.h`, `miniz_zip.c` (ZIP central-directory reader and indexed extraction)
- `LICENSE`

## Build Configuration

Compiled statically **exclusively** into `WeaselDeployer` (`HareDeployer.exe`) and `TestSkinCore` with:
`MINIZ_NO_ARCHIVE_WRITING_APIS;MINIZ_NO_STDIO;MINIZ_NO_ZLIB_APIS;MINIZ_NO_DEFLATE_APIS;MINIZ_NO_TIME`.
Never linked into `WeaselUI`, `WeaselIPC`, `WeaselTSF` (`hare.dll` / `harex64.dll`), or `RimeWithWeasel` (`HareServer.exe`).
