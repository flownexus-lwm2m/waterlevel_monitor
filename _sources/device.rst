.. SPDX-License-Identifier: Apache-2.0
   Copyright (c) 2026 Jonas Remmert

.. _device:

Device
======

.. meta::
   :description: Zephyr LwM2M client of the Waterlevel Monitor: objects,
      Kconfig options, shell commands, build and test on native_sim.

The firmware in ``firmware/`` is a Zephyr Lightweight M2M (LwM2M) 1.1 client
for ``native_sim/native/64``. It reads two ST LPS28DFW pressure sensors on the
I2C emulator bus and reports their values to flownexus.

LwM2M Objects
-------------

.. list-table::
   :header-rows: 1
   :widths: 18 82

   * - Path
     - Content
   * - ``3/0``
     - Device object. Manufacturer ``flownexus``, model
       ``waterlevel-monitor``, firmware version from
       ``CONFIG_LWM2M_APP_FIRMWARE_VERSION``, internal battery as power
       source and battery level in percent (``3/0/9``). Reboot (``3/0/4``)
       and factory reset (``3/0/5``) only write a log message.
   * - ``3323/0``
     - Water pressure at the tank bottom, kPa, application type ``water``,
       range 26 to 406 kPa.
   * - ``3323/1``
     - Ambient air pressure, kPa, application type ``ambient``, range 26 to
       126 kPa.
   * - ``3303/0``
     - Water temperature from the water sensor, Celsius, range −40 to 85 °C.
   * - ``42769/0``
     - Waterlevel Sampler Config (custom object, single instance).

The sensor ranges follow the LPS28DFW full-scale modes in
``boards/native_sim_native_64.overlay``: 4060 hPa for the water sensor
(``lps28dfw@5c``) and 1260 hPa for the air sensor (``lps28dfw@5d``).

The device reads both sensors at each sampling interval and updates the three
``5700`` resources. At each report interval it sends these three resources
and the battery level (``3/0/9``) with the LwM2M Send operation, but only
while it is registered.

Object 42769 Resources
......................

``lwm2m-models/42769-1_0.xml`` defines the object. ``src/sampler_cfg.c``
implements it in the firmware.

.. list-table::
   :header-rows: 1
   :widths: 6 20 7 14 13 40

   * - ID
     - Name
     - Ops
     - Type
     - Range, unit
     - Function
   * - 0
     - Sampling Interval
     - RW
     - Unsigned Integer
     - 1..86400 s
     - Interval between two readings of both sensors. Default
       ``CONFIG_WATERLEVEL_SAMPLING_INTERVAL``.
   * - 1
     - Report Interval
     - RW
     - Unsigned Integer
     - 1..86400 s
     - Interval between two Send operations. Default
       ``CONFIG_WATERLEVEL_REPORT_INTERVAL``.
   * - 2
     - Pressure Zero Offset
     - RW
     - Float
     - Pa
     - Calibration offset that the device adds to the water pressure
       (``3323/0``) before it reports the value. Default 0.

The device rejects values outside 1..86400 s for resources 0 and 1. After a
write to object 42769, the device restarts the sampling and report timers with
the new values. It sends the three resources of object 42769 after each
registration and after each write, so the server shows the values that the
device uses. The values are not persistent, so a reboot sets them back to the
Kconfig defaults.

.. _object-id-note:

Object ID 42769
...............

.. warning::

   42769 is in the OMA test range 42769 to 42800. IDs in this range MUST NOT
   be used in production. This repository uses 42769 only because it is a
   public demo. A commercial product must register its own object ID with the
   OMA Naming Authority (OMNA): an object ID in 10241 to 32768, or a private
   block in 32769 to 42768.

For the flownexus side of custom objects, see `Custom LwM2M Objects
<https://docs.flownexus.org/developer/custom_lwm2m_objects.html>`_.

Kconfig Options
---------------

.. list-table::
   :header-rows: 1
   :widths: 40 24 36

   * - Option
     - Default
     - Function
   * - ``CONFIG_LWM2M_APP_ID``
     - ``waterlevel-monitor``
     - Endpoint name for autostart and ``waterlevel start``.
   * - ``CONFIG_LWM2M_APP_SERVER``
     - ``coap://127.0.0.1:5683``
     - Server URI in ``0/0/0``. The security mode is NoSec.
   * - ``CONFIG_LWM2M_APP_AUTOSTART``
     - ``y``
     - Start the registration at boot.
   * - ``CONFIG_LWM2M_APP_FIRMWARE_VERSION``
     - ``v1.0.0``
     - Value of ``3/0/3``.
   * - ``CONFIG_WATERLEVEL_SAMPLING_INTERVAL``
     - ``10``
     - Default of ``42769/0/0`` in seconds, range 1 to 86400.
   * - ``CONFIG_WATERLEVEL_REPORT_INTERVAL``
     - ``30``
     - Default of ``42769/0/1`` in seconds, range 1 to 86400.
   * - ``CONFIG_WATERLEVEL_SIM_TICK_MS``
     - ``1000``
     - Update period of the automatic simulation profile in milliseconds.

``boards/native_sim_native_64.conf`` enables the native simulator offloaded
sockets (NSOS), so the client uses host sockets and needs no TAP interface or
root privileges.

Shell Commands
--------------

The ``waterlevel`` command controls the app. The Zephyr ``lwm2m`` shell is
also enabled.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Command
     - Function
   * - ``waterlevel start [endpoint [server-uri]]``
     - Start the registration. Without arguments, the client uses
       ``CONFIG_LWM2M_APP_ID`` and the current ``0/0/0``.
   * - ``waterlevel auto <on|off>``
     - Start or stop the automatic simulation profile.
   * - ``waterlevel set-pressure <0|1> <kPa>``
     - Set the water (0) or air (1) pressure, 26 to 406 kPa. A change of the
       air pressure keeps the water column. Sets auto mode to off.
   * - ``waterlevel set-depth <m>``
     - Set the water pressure from a depth of 0 to 30 m and the current air
       pressure. Sets auto mode to off.
   * - ``waterlevel set-battery <percent>``
     - Set the battery level (``3/0/9``), 0 to 100 %. Sets auto mode to off.
   * - ``waterlevel status``
     - Show the simulation values, the last sample and the values of object
       42769.
   * - ``waterlevel send``
     - Send the three sensor values and the battery level now. Fails if the
       client is not registered.

Example: set a fixed depth and a sampling interval of 2 s.

.. code-block:: console

   uart:~$ waterlevel set-depth 2.5
   uart:~$ lwm2m write /42769/0/0 -u32 2
   uart:~$ waterlevel status

Emulator
--------

``drivers/lps28dfw_emul`` is a Zephyr module, added with
``ZEPHYR_EXTRA_MODULES``, that emulates the LPS28DFW register map on the I2C
emulator bus. The upstream ``lps2xdf`` driver runs on it without changes.
``lps28dfw_emul_set()`` and ``lps28dfw_emul_get()`` set and get pressure and
temperature. The emulator converts the values with the full-scale mode that
``CTRL_REG2`` selects.

``src/sim.c`` drives both emulators. In auto mode, which is active at boot, it
uses these sine profiles:

- **Water depth:** 1.0 ± 0.7 m, period 600 s.
- **Air pressure:** 101.3 ± 0.05 kPa, period 3600 s.
- **Water temperature:** 12.0 ± 0.2 °C, period 1800 s.
- **Air temperature:** 15.0 °C, constant.
- **Battery level:** decreases by 1 % every 360 s from 100 to 5 %, then
  starts again at 100 %.

The simulated water pressure is the air pressure plus the depth times
9.80665 kPa/m (density 1000 kg/m³).

Build, Run and Test
-------------------

The repository is a west manifest repository. It imports Zephyr ``main`` and
only the modules that the firmware needs. Set up a workspace:

.. code-block:: console

   host:~$ mkdir workspace && cd workspace
   host:~/workspace$ git clone https://github.com/flownexus-lwm2m/waterlevel_monitor
   host:~/workspace$ west init -l waterlevel_monitor
   host:~/workspace$ west update

Build and start the client:

.. code-block:: console

   host:~/workspace/waterlevel_monitor$ make firmware
   host:~/workspace/waterlevel_monitor$ build/zephyr/zephyr.exe

``make firmware`` runs ``west build -p -b native_sim/native/64
waterlevel_monitor/firmware`` in the workspace directory, with the build
directory ``waterlevel_monitor/build``. With autostart, the client registers
at ``coap://127.0.0.1:5683`` as ``waterlevel-monitor``. The shell UART uses a
pseudoterminal, and the boot log shows its path.

Run all Twister tests:

.. code-block:: console

   host:~/workspace/waterlevel_monitor$ make twister

The Twister tests are:

- **waterlevel.client.build:** Builds the client only.
- **waterlevel.client.boot:** Checks that both sensors are ready and that the
  first sample has plausible values.
- **waterlevel.client.shell:** Runs ``test_shell.yml`` without autostart, with
  the shell on stdin and stdout.
- **waterlevel.drivers.lps28dfw_emul:** Reads values back through the sensor
  API after it sets them in the emulator.
