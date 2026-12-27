# Copyright (c) 2026 Jonas Remmert
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(cache_split_test)

target_sources(app PRIVATE
	src/main.c
	../../src/channels.c
	../../src/device.c
	../../src/lwm2m_client.c
	../../src/network.c
	../../src/recovery.c
	../../src/sampler_cfg.c
	../../src/watchdog.c
)
target_include_directories(app PRIVATE
	../../src
	${ZEPHYR_BASE}/subsys/net/lib/lwm2m
)
