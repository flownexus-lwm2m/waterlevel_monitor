# Copyright (c) 2026 Jonas Remmert
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

list(APPEND ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/drivers/lps28dfw_emul)

set(wl_version_file ${CMAKE_CURRENT_SOURCE_DIR}/../VERSION)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${wl_version_file})
file(STRINGS ${wl_version_file} wl_version LIMIT_COUNT 1)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/version.conf.in ${CMAKE_CURRENT_BINARY_DIR}/version.conf @ONLY)
set(EXTRA_CONF_FILE ${CMAKE_CURRENT_BINARY_DIR}/version.conf ${EXTRA_CONF_FILE})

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
	src/watchdog.c
)
target_sources_ifdef(CONFIG_SHELL app PRIVATE src/shell.c)
target_sources_ifdef(CONFIG_WATERLEVEL_SIM app PRIVATE src/sim.c)
target_sources_ifdef(CONFIG_DATE_TIME app PRIVATE src/clock.c)
target_sources_ifdef(CONFIG_FOTA_DOWNLOAD app PRIVATE src/fota.c)

if(CONFIG_MODEM_KEY_MGMT)
  set(wl_cert_dir ${CMAKE_CURRENT_BINARY_DIR}/certs)
  zephyr_include_directories(${wl_cert_dir})
  generate_inc_file_for_target(app certs/isrg_root_x1.pem ${wl_cert_dir}/isrg_root_x1.pem.inc)
  generate_inc_file_for_target(app certs/isrg_root_x2.pem ${wl_cert_dir}/isrg_root_x2.pem.inc)
endif()

# The custom LwM2M object uses the engine's object API (lwm2m_object.h)
target_include_directories(app PRIVATE ${ZEPHYR_BASE}/subsys/net/lib/lwm2m)
