#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#

# Python checks run in a flownexus checkout (FLOWNEXUS_DIR) that has the
# app installed in editable mode. Without POSTGRES_HOST, `make test` starts
# the flownexus TimescaleDB test database automatically.

FLOWNEXUS_DIR ?= ../flownexus
DJANGO_DIR := $(abspath $(FLOWNEXUS_DIR))/server/django
APP_DIR := $(CURDIR)
UV_RUN := cd $(DJANGO_DIR) && uv run --extra test --with-editable $(APP_DIR)
TEST_DB := $(if $(POSTGRES_HOST),,test-db-up)
TEST_DB_ENV := POSTGRES_HOST=$${POSTGRES_HOST:-127.0.0.1} POSTGRES_PORT=$${POSTGRES_PORT:-5439} \
	POSTGRES_DB=$${POSTGRES_DB:-flownexus} POSTGRES_USER=$${POSTGRES_USER:-flownexus} \
	POSTGRES_PASSWORD=$${POSTGRES_PASSWORD:-flownexus}
DOCS_RUN := uv run --no-project --with-requirements doc/requirements.txt

# MCUboot signing key, created with flownexus devtools/pki.py init-mcuboot-key
WL_MCUBOOT_KEY ?= $(HOME)/flownexus-pki/mcuboot/waterlevel-ecdsa-p256.pem
THINGY91_BUILD ?= build/thingy91
# Extra CMake arguments, e.g. -Dfirmware_EXTRA_CONF_FILE=overlay-lowpower.conf
THINGY91_ARGS ?=

.PHONY: build-thingy91 docs docs-html lint test test-db-up test-scripts test-unit translations \
	check-translations

lint:
	$(UV_RUN) ruff check $(APP_DIR)
	$(UV_RUN) ruff format --check $(APP_DIR)

test-unit:
	$(UV_RUN) python -m pytest -p no:cacheprovider -c $(APP_DIR)/pyproject.toml \
		--rootdir $(APP_DIR) $(APP_DIR)/waterlevel_monitor/tests/test_calculations.py

test-scripts:
	uv run --no-project --with pytest python -m pytest -p no:cacheprovider -c /dev/null \
		--rootdir scripts scripts/tests

# Build and sign the Thingy:91 images for the field (west from the workspace venv)
build-thingy91:
	@test -r "$(WL_MCUBOOT_KEY)" || { \
		echo "MCUboot signing key $(WL_MCUBOOT_KEY) is missing, see doc/source/firmware.rst"; exit 1; }
	west build -p -b thingy91/nrf9160/ns -d $(THINGY91_BUILD) firmware -- \
		-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE='"$(abspath $(WL_MCUBOOT_KEY))"' $(THINGY91_ARGS)

test-db-up:
	$(MAKE) -C $(FLOWNEXUS_DIR) test-db-up

test: $(TEST_DB)
	cd $(DJANGO_DIR) && $(TEST_DB_ENV) uv run --extra test --with-editable $(APP_DIR) python -m pytest -p no:cacheprovider -c $(APP_DIR)/pyproject.toml \
		--rootdir $(APP_DIR) $(APP_DIR)/waterlevel_monitor/tests

translations:
	cd waterlevel_monitor && DJANGO_SETTINGS_MODULE=core.settings_test \
		uv run --project $(DJANGO_DIR) --extra test --with-editable $(APP_DIR) \
		python $(DJANGO_DIR)/manage.py makemessages -l de --no-obsolete
	msgfmt --check -o waterlevel_monitor/locale/de/LC_MESSAGES/django.mo \
		waterlevel_monitor/locale/de/LC_MESSAGES/django.po

check-translations:
	@! msgattrib --untranslated --no-obsolete waterlevel_monitor/locale/de/LC_MESSAGES/django.po | grep -q msgid
	@! grep -q "#, fuzzy" waterlevel_monitor/locale/de/LC_MESSAGES/django.po

docs-html:
	$(DOCS_RUN) sphinx-build -E -W --keep-going -b html doc/source doc/build/html

docs:
	$(DOCS_RUN) --with sphinx-autobuild sphinx-autobuild doc/source doc/build/html --port 8002 --host 0.0.0.0
