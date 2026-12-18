# Copyright (c) 2026 Jonas Remmert
# SPDX-License-Identifier: Apache-2.0

if(CONFIG_LPS28DFW_EMUL)
  zephyr_include_directories(include)
  zephyr_library()
  zephyr_library_sources(lps28dfw_emul.c)
endif()
