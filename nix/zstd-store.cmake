# SPDX-License-Identifier: GPL-2.0-only
# Both store writers use level 3 (double-fast at every size) and no workers.
# curl, the embedded CA bundle and stored data use the full decoder.
set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "Build zstd worker pool")
add_compile_definitions(
  ZSTD_EXCLUDE_GREEDY_BLOCK_COMPRESSOR
  ZSTD_EXCLUDE_LAZY_BLOCK_COMPRESSOR
  ZSTD_EXCLUDE_LAZY2_BLOCK_COMPRESSOR
  ZSTD_EXCLUDE_BTLAZY2_BLOCK_COMPRESSOR
  ZSTD_EXCLUDE_BTOPT_BLOCK_COMPRESSOR
  ZSTD_EXCLUDE_BTULTRA_BLOCK_COMPRESSOR
)
