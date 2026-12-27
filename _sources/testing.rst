.. SPDX-License-Identifier: Apache-2.0
   Copyright (c) 2026 Jonas Remmert

.. _testing:

Testing
=======

.. meta::
   :description: Test levels of the Waterlevel Monitor firmware: native_sim,
      local flownexus stack, Thingy:91 hardware and end-to-end tests.

The firmware has four test levels. Each test goes to the lowest level that
can show the defect. Only behaviour that needs real silicon or a real network
goes to the hardware levels.

.. list-table::
   :header-rows: 1
   :widths: 16 26 58

   * - Level
     - Environment
     - Scope
   * - 1. Application logic
     - native_sim, ztest and console or shell harness, Twister
     - Messages between the active objects, timer changes after a write to
       object 42769, median and depth calculation, settings persistence on
       the flash simulator, factory reset, reboot and watchdog paths,
       offline buffer.
   * - 2. Protocol
     - native_sim and the local flownexus stack, Twister pytest harness
     - Registration, content of each Send, writes to object 42769 through the
       flownexus API and persistence after a reset, Execute on ``3/0/4`` and
       ``3/0/5``.
   * - 3. Hardware
     - Thingy:91, Twister ``--device-testing`` with the jlink runner,
       pytest on the UART shell
     - Sensor plausibility (water and air pressure within the offset when dry,
       temperatures in range), I2C at 100 kHz, battery values from the
       ADP5360, LTE attach, connectivity object ``4/0``, power-saving modes,
       hardware watchdog reset.
   * - 4. End to end
     - Thingy:91 and a flownexus instance, pytest
     - Values in the flownexus API, configuration from the API, firmware
       update from the API (``5/0``) and the reported version after the
       update.

Status
------

- **Level 1:** ``firmware/sample.yaml`` has boot, shell, cache (offline ring
  buffer fill and wrap), outage (back-off against a closed port) and
  build-only tests. ``firmware/tests/lps28dfw_emul`` tests the emulator and
  the driver in both full-scale modes. ``firmware/tests/persistence`` tests
  object 42769 validation, NVS persistence, corrupt-record handling, factory
  reset and the recovery boot counter. ``firmware/tests/cache_split`` tests
  15-sample, 60-sample and full 120-sample cached reports at 60 s spacing
  within the 950 B CoAP message limit.
- **Provisioning script:** ``scripts/tests`` tests
  ``scripts/provision_nrf9160.py`` against an emulated device shell
  (``make test-scripts``). The modem commands themselves need a Thingy:91.
- **Level 2:** Planned. The tests use the harness in
  ``flownexus/devtools/zephyr/e2e``, which starts an isolated stack
  (database, Valkey, Leshan) for each run.
- **Level 3:** Planned. The hardware map names the jlink runner and the
  UART of the Thingy:91.
- **Level 4:** Planned. ``flownexus/devtools/zephyr/e2e/test_fota_renode.py``
  is the template for the firmware update test.

Run the level 1 tests:

.. code-block:: console

   host:~/workspace$ west twister -T waterlevel_monitor/firmware -p native_sim/native/64
