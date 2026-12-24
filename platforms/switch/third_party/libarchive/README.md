# libarchive: its rar, rar5 and 7z readers

From [libarchive](https://github.com/libarchive/libarchive) 3.8.12 (BSD-2-Clause, `COPYING`; the BLAKE2 files are
CC0-1.0). `libarchive-3.8.12.tar.gz`, SHA-256 `6f7a14d9988277aa115ef9b6c83a4aaae8e0ff0aa5861ed1e743dbd81f4d7454`.

`src/` holds only the files those readers need, as they are upstream but for one:
`archive_read_support_format_rar5.c`, with three changes marked `aleks2`:

- a file stored without compression is now checked against its checksum (it never was: damage went unnoticed);
- the end position it reports for such a file;
- an empty last block, which WinRAR sometimes writes, ends the file and has it checked. The next header used to be taken for data.

Ours: `config.h` (no zlib, bzip2 or zstd; liblzma for 7z), `la_guard.*` (every allocation, liblzma's too, counts
against one budget) and `libarchive.cmake`. Only `src/dusk/gamebanana/gb_archive.cpp` uses it.

To update: replace the files, apply the three changes if upstream still lacks them, and run
`platforms/switch/tools/test-gamebanana.sh`, which damages archives on purpose and fails without them.
