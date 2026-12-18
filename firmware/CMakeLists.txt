# Copyright (c) 2026 Jonas Remmert
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

list(APPEND ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/drivers/lps28dfw_emul)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(waterlevel_monitor)

target_sources(app PRIVATE
	src/channels.c
	src/device.c
	src/lwm2m_client.c
	src/main.c
	src/network.c
	src/recovery.c
	src/sampler_cfg.c
	src/sensors.c
	src/shell.c
	src/watchdog.c
)
target_sources_ifdef(CONFIG_WATERLEVEL_SIM app PRIVATE src/sim.c)
target_sources_ifdef(CONFIG_DATE_TIME app PRIVATE src/clock.c)

# The custom LwM2M object uses the engine's object API (lwm2m_object.h)
target_include_directories(app PRIVATE ${ZEPHYR_BASE}/subsys/net/lib/lwm2m)
