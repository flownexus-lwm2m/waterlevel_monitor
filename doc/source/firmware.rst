.. SPDX-License-Identifier: Apache-2.0
   Copyright (c) 2026 Jonas Remmert

.. _firmware:

Firmware
========

.. meta::
   :description: Zephyr LwM2M client of the Waterlevel Monitor: objects,
      Kconfig options, shell commands, build and test on native_sim.

The firmware in ``firmware/`` is a Zephyr Lightweight M2M (LwM2M) 1.1 client
for these boards:

- **``native_sim/native/64``:** Reads two emulated ST LPS28DFW pressure
  sensors on the I2C emulator bus.
- **``thingy91/nrf9160/ns``:** Reads an external LPS28DFW (water) and the
  on-board BME680 (air) and connects over LTE-M, see
  :ref:`firmware-thingy91`.

On both boards, the firmware reports the values to flownexus.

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
       source, battery voltage in mV (``3/0/7``) and level in percent
       (``3/0/9``). On the Thingy:91, the serial number (``3/0/2``) is
       the IMEI and the current time (``3/0/13``) comes from the network
       time of the modem. Reboot (``3/0/4``) resets the device after 2 s.
       Factory reset (``3/0/5``) deletes the stored object 42769 values
       and then resets the device.
   * - ``4/0``
     - Connectivity monitoring (Thingy:91 only), filled by the application
       from ``modem_info``: network bearer (``4/0/0``), Reference Signal
       Received Power (RSRP, ``4/0/2``), Reference Signal Received Quality
       (RSRQ, ``4/0/3``) and Signal-to-Noise Ratio (SNR, ``4/0/11``). The firmware removes the
       cell ID (``4/0/8``), network code (``4/0/9``), country code
       (``4/0/10``) and area code (``4/0/12``), because they show the
       position of the device. The server cannot read them.
   * - ``5/0``
     - Firmware update over HTTPS Pull (Thingy:91 only, ``src/fota.c``).
       The server writes the package URI to ``5/0/1``, the device downloads
       the signed image to MCUboot slot 1 with ``fota_download`` and updates
       ``5/0/3`` and ``5/0/5``. The server must observe ``5/0`` to receive
       these changes. Execute on ``5/0/2`` schedules an MCUboot test swap and
       resets the device.
       When ``CONFIG_MODEM_KEY_MGMT`` is enabled, only ``https://`` URIs are
       accepted.
   * - ``3323/0``
     - Water pressure at the tank bottom, kPa, application type ``water``,
       range 26 to 406 kPa.
   * - ``3323/1``
     - Ambient air pressure, kPa, application type ``ambient``, range 26 to
       126 kPa.
   * - ``3303/0``
     - Water temperature from the water sensor, Celsius, range −40 to 85 °C.
   * - ``3303/1``
     - Air temperature from the air sensor, Celsius, range −40 to 85 °C.
   * - ``3304/0``
     - Air humidity from the BME680, %RH, range 0 to 100 (Thingy:91 only).
   * - ``42769/0``
     - Waterlevel Sampler Config (custom object, single instance).

The sensor ranges follow the LPS28DFW full-scale modes in
``boards/native_sim_native_64.overlay``: 4060 hPa for the water sensor
(``lps28dfw@5c``) and 1260 hPa for the air sensor (``lps28dfw@5d``). On the
Thingy:91, ``boards/thingy91_nrf9160_ns.overlay`` uses the 4060 hPa mode for
the water sensor and the BME680 as air sensor.

The device reads the sensors at each sampling interval and updates the
resources. At each report interval, and only while it is registered, it sends
these resources with the LwM2M Send operation:

.. list-table::
   :header-rows: 1
   :widths: 30 20 50

   * - Resource
     - Boards
     - Value
   * - ``3323/0/5700``, ``3323/1/5700``
     - all
     - Water and air pressure, kPa.
   * - ``3303/0/5700``, ``3303/1/5700``
     - all
     - Water and air temperature, °C.
   * - ``3/0/9``
     - all
     - Battery level, %.
   * - ``3304/0/5700``
     - Thingy:91
     - Air humidity, %RH.
   * - ``3/0/7/0``
     - Thingy:91
     - Battery voltage, mV.
   * - ``4/0/2``, ``4/0/3``, ``4/0/11``
     - Thingy:91
     - Radio signal strength (RSRP, dBm), link quality (RSRQ, dB) and
       signal-to-noise ratio (SNR, dB).

After each full registration, the device sends ``42769/0/0``, ``42769/0/1``
and ``42769/0/2``; on the Thingy:91, the same Send carries ``4/0/0``.
After each write to object 42769, the device sends ``42769/0/0``, ``42769/0/1`` and
``42769/0/2``. The firmware reads ``4/0/2``, ``4/0/3`` and ``4/0/11`` from the modem
registers after registration and after each acknowledged Send, while the
radio is already active, so it causes no extra radio wake-ups.

Architecture
............

The application uses two active objects. Each is a thread that waits on a
zbus message subscriber and owns its state, so the objects share no
variables:

- **Sensors (``src/sensors.c``):** Reads both sensors at the sampling
  interval and publishes each sample on ``sample_chan``.
- **LwM2M (``src/lwm2m_client.c``):** Owns the registration client,
  writes the samples to the IPSO objects and sends them at the report
  interval.

``src/channels.c`` defines the zbus channels:

.. list-table::
   :header-rows: 1
   :widths: 18 30 52

   * - Channel
     - Publisher
     - Content
   * - ``sample_chan``
     - Sensors
     - Last sample: pressures and temperatures of both sensors.
   * - ``cfg_chan``
     - Object 42769
     - Sampling interval, report interval, pressure offset.
   * - ``net_chan``
     - ``src/network.c``
     - L4 connectivity from the connection manager.
   * - ``reg_chan``
     - Registration client callback
     - Registration state.
   * - ``cmd_chan``
     - Shell, Send callback
     - Shell requests (``send``, ``start``, ``stop``), first acknowledged Send,
       remaining cached samples.

A shorter interval in object 42769 takes effect immediately. A longer
interval takes effect after the next sample or report.

Sampling
........

For each sample, the sensors active object reads each sensor several times
and uses the median:

- **Water sensor (LPS28DFW):** The devicetree sets the sensor to power-down
  and 64× hardware averaging. For each sample, the firmware sets the output
  data rate to ``CONFIG_WATERLEVEL_BURST_HZ`` (25 Hz), reads
  ``CONFIG_WATERLEVEL_WATER_OVERSAMPLES`` (10) values in approximately
  0.5 s and sets the sensor back to power-down.
- **Air sensor:** ``CONFIG_WATERLEVEL_AIR_OVERSAMPLES`` readings (5 by
  default, 1 on the Thingy:91). The BME680 has no runtime data rate, so each
  reading is a forced measurement with the oversampling of the driver Kconfig
  options. After initialisation, the firmware disables the BME680 gas heater
  over I2C to prevent self-heating and save power.

A sample is valid if more than half of the readings succeed. The sensor
nodes have ``zephyr,deferred-init``. The sensors active object initialises
them once at startup; if initialisation fails, the delivery watchdog resets
the device when no data is delivered.

Persistence
...........

The device stores the object 42769 values with the Zephyr settings subsystem
on NVS (key ``wl/cfg``) and loads them at boot. On the Thingy:91, the
partition manager adds the ``settings_storage`` partition. On native_sim,
the flash simulator keeps the values in ``flash.bin`` in the working
directory. The device ignores stored values outside the valid range.

.. _firmware-recovery:

Watchdogs and Recovery
......................

A device in the field must recover without physical access. These mechanisms
are implemented:

- **Task watchdog:** Each active object has a task watchdog channel with a
  timeout of ``CONFIG_WATERLEVEL_WDT_TIMEOUT_MS`` (180 s) and feeds it at
  least every 60 s. On the Thingy:91, the nRF9160 hardware watchdog is the
  fallback of the task watchdog.
- **Delivery watchdog:** A task watchdog channel that only an acknowledged
  LwM2M Send feeds. If the device delivers no data for
  ``CONFIG_WATERLEVEL_DELIVERY_TIMEOUT_H`` (24 h), it resets. The reset
  clears a stuck modem, network stack or registration state.

No configuration value can disable a watchdog. The device rejects sampling
intervals outside 1 to 86400 s and report intervals above half of
``CONFIG_WATERLEVEL_DELIVERY_TIMEOUT_H`` (43200 s at the default 24 h), so a
remote write cannot stop recovery or cause false delivery-watchdog resets.
On the Thingy:91, ``CONFIG_RESET_ON_FATAL_ERROR`` also resets the device on
a fatal kernel error.

For long LTE or server outages (hours to days), the LwM2M active object uses
this strategy:

#. A network connect attempt ends after
   ``CONFIG_WATERLEVEL_NET_CONNECT_TIMEOUT_S`` (600 s). The connection
   manager then takes the interface down, so the modem is offline.
#. The registration client stops after its own retries and reports a network
   error.
#. After a failed network connect or a network error, the device stops the
   registration client, takes the network down and tries again after a
   back-off. The back-off starts at ``CONFIG_WATERLEVEL_BACKOFF_MIN_S``
   (60 s) and doubles after each failure up to
   ``CONFIG_WATERLEVEL_BACKOFF_MAX_S`` (24 h). A registration sets it back
   to the minimum.
#. The device counts boots without an acknowledged Send (settings key
   ``wlrec/boots``). From the third such boot, the back-off starts at the
   maximum, so the device makes one attempt at boot and then one attempt each
   24 h. An acknowledged Send sets the counter to 0.
#. The delivery watchdog resets the device after 24 h without delivered data.

The device continues to sample during an outage. The LwM2M engine cache
(``CONFIG_LWM2M_RESOURCE_DATA_CACHE_SUPPORT``) keeps each sample of the
water pressure, air pressure, air temperature and air humidity resources
with its Unix timestamp, ``CONFIG_WATERLEVEL_CACHE_ENTRIES`` samples per
resource (default 120, 2 h at 60 s, about 7.7 KB). Water temperature,
battery and cellular resources are not cached and are sent once per report
interval with their latest value. When the cache is full, the oldest sample
is dropped. Each Send carries the cached samples as SenML CBOR time series,
so the server stores them with their sampling time:

- The device sends only while it is registered and the network is up.
- After a registration, the device sends the cached samples immediately.
- A message holds at most ``CONFIG_LWM2M_COAP_MAX_MSG_SIZE`` bytes (950 on the
  Thingy:91). The engine splits more samples into several messages. For each
  split it logs the errors ``unable to encode senml cbor msg`` or
  ``CONFIG_LWM2M_RW_SENML_CBOR_RECORDS too small``, which are harmless. When
  the cache holds more samples per resource than fit in one composite
  ``CONFIG_LWM2M_RW_SENML_CBOR_RECORDS`` pass (more than 18 on the Thingy:91),
  the firmware sends the live resources once and drains each cached resource in
  its own Send so the engine split limit stays within 950 bytes. If samples
  remain after the engine message pool (10 messages) is used up, the device
  flushes the remaining cached resources 1 s after the next acknowledgement.
- Block-wise transfer is off. In Queue Mode, the engine buffers a Send until the
  registration update is complete and then sends it without a split into blocks,
  so the modem refuses a message above 1 kB (``err 22``).
- The cache rejects samples before the first time sync (timestamp before
  November 2023). These values are only in the next Send, without timestamp.

- If a Send fails, the device puts its samples back into the cache and sends
  them again after the next registration. If only the acknowledgement was
  lost, the server receives these samples twice, with the same timestamps.

On the Thingy:91, a message without acknowledgement times out after 155 s to
233 s (``CONFIG_COAP_INIT_ACK_TIMEOUT_MS=5000``, 4 retransmissions). This
gives the modem time to connect in weak coverage. The cache is in RAM, so a
reset loses it.

- **Firmware update rollback:** MCUboot boots a new image in test mode.
  The device confirms the image only after the first acknowledged Send
  (``boot_write_img_confirmed()``) and then sets ``5/0/3=0`` and
  ``5/0/5=1``, which the server receives through Observe. If a watchdog
  resets the device before confirmation, MCUboot reverts to the previous
  image.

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
     - 1..43200 s
     - Interval between two Send operations (capped at half of
       ``CONFIG_WATERLEVEL_DELIVERY_TIMEOUT_H``). Default
       ``CONFIG_WATERLEVEL_REPORT_INTERVAL``.
   * - 2
     - Pressure Zero Offset
     - RW
     - Float
     - Pa
     - Calibration offset that the device adds to the water pressure
       (``3323/0``) before it reports the value. Default 0.

The device rejects values outside 1..86400 s for resource 0 and above half
of the delivery timeout for resource 1. It sends
the three resources of object 42769 after each registration and after each
write, so the server shows the values that the device uses. The values are
persistent (see Persistence above).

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
     - Server URI in ``0/0/0``. The security mode is NoSec, or certificate
       with ``CONFIG_LWM2M_DTLS_SUPPORT`` (Thingy:91).
   * - ``CONFIG_LWM2M_APP_AUTOSTART``
     - ``y``
     - Start the registration at boot.
   * - ``CONFIG_LWM2M_APP_WAIT_FOR_NETWORK``
     - ``y`` with ``CONFIG_NRF_MODEM_LIB``
     - Start the autostart registration only after the connection manager
       reports the network as connected.
   * - ``CONFIG_LWM2M_APP_FIRMWARE_VERSION``
     - ``v`` and root ``VERSION`` file
     - Value of ``3/0/3``.
   * - ``CONFIG_WATERLEVEL_SEC_TAG``
     - ``42769``
     - Modem security tag of the device credentials for LwM2M DTLS and HTTPS
       FOTA, see :ref:`firmware-credentials`.
   * - ``CONFIG_WATERLEVEL_SAMPLING_INTERVAL``
     - ``60``
     - Default of ``42769/0/0`` in seconds, range 1 to 86400.
   * - ``CONFIG_WATERLEVEL_REPORT_INTERVAL``
     - ``900``
     - Default of ``42769/0/1`` in seconds, range 1 to 86400.
   * - ``CONFIG_WATERLEVEL_WATER_OVERSAMPLES``
     - ``10``
     - Readings of the water sensor per sample.
   * - ``CONFIG_WATERLEVEL_AIR_OVERSAMPLES``
     - ``5``
     - Readings of the air sensor per sample.
   * - ``CONFIG_WATERLEVEL_BURST_HZ``
     - ``25``
     - Output data rate during a burst of readings.
   * - ``CONFIG_WATERLEVEL_WDT_TIMEOUT_MS``
     - ``180000``
     - Task watchdog timeout of each active object.
   * - ``CONFIG_LWM2M_APP_ID_FROM_IMEI``
     - ``y`` with ``CONFIG_NRF_MODEM_LIB``
     - Endpoint ``urn:imei:<IMEI>`` and serial number ``3/0/2`` from
       the modem.
   * - ``CONFIG_WATERLEVEL_NET_CONNECT_TIMEOUT_S``
     - ``600``
     - End of a network connect attempt.
   * - ``CONFIG_WATERLEVEL_BACKOFF_MIN_S``
     - ``60``
     - First retry delay after a failed connection.
   * - ``CONFIG_WATERLEVEL_BACKOFF_MAX_S``
     - ``86400``
     - Maximum retry delay.
   * - ``CONFIG_WATERLEVEL_DELIVERY_TIMEOUT_H``
     - ``24``
     - Reset after this time without an acknowledged Send, range 1 to
       720 h.
   * - ``CONFIG_WATERLEVEL_CACHE_ENTRIES``
     - ``120``
     - Cached samples per resource (16 B each) for the next Send.
   * - ``CONFIG_WATERLEVEL_SIM``
     - ``y`` with ``CONFIG_EMUL``
     - Simulation profile (``src/sim.c``) and the simulation shell
       commands.
   * - ``CONFIG_WATERLEVEL_SIM_TICK_MS``
     - ``1000``
     - Update period of the automatic simulation profile in milliseconds.

``boards/native_sim_native_64.conf`` sets the sampling interval to 10 s and the
report interval to 30 s for local simulation. Hardware builds use the Kconfig
defaults (60 s and 900 s).

``boards/native_sim_native_64.conf`` enables the native simulator offloaded
sockets (NSOS), so the client uses host sockets and needs no TAP interface or
root privileges.

Shell Commands
--------------

The ``waterlevel`` command controls the app. The Zephyr ``lwm2m`` shell is
also enabled. The commands ``auto``, ``set-pressure``, ``set-depth`` and
``set-battery`` are available only with ``CONFIG_WATERLEVEL_SIM``.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Command
     - Function
   * - ``waterlevel start [endpoint [server-uri]]``
     - Start the registration. Without arguments, the client uses
       ``CONFIG_LWM2M_APP_ID`` and the current ``0/0/0``.
   * - ``waterlevel stop``
     - Stop the client and the network, without retries, until
       ``waterlevel start`` or a restart.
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
     - Show the simulation values, the last sample, the values of object
       42769, the registration state and the number of cached samples.
   * - ``waterlevel send``
     - Send the report resources now. Fails if the client is not
       registered.
   * - ``waterlevel cred <clear|append|store>``
     - Upload a certificate to the modem (Thingy:91 only).
       ``scripts/provision_nrf9160.py`` uses this command.

Example: set a fixed depth and a sampling interval of 2 s.

.. code-block:: console

   uart:~$ waterlevel set-depth 2.5
   uart:~$ lwm2m write /42769/0/0 -u32 2
   uart:~$ waterlevel status

.. _firmware-thingy91:

Thingy:91
---------

``boards/thingy91_nrf9160_ns.conf`` configures the board:

- **Network:** LTE-M only, sockets offloaded to the nRF9160 modem. Tested with
  modem firmware 1.3.6 and a 1NCE SIM card.
- **Server:** ``coaps://dashboard.flownexus.org:5684``, endpoint
  ``urn:imei:<IMEI>`` (``CONFIG_LWM2M_APP_ID_FROM_IMEI``). If the
  modem cannot read the IMEI, the endpoint is ``waterlevel-thingy91``, which
  the server rejects because it does not match the device certificate.
- **Transport security:** Datagram Transport Layer Security (DTLS) 1.2 with
  X.509 certificates and Connection ID (CID), offloaded to the modem. This
  needs modem firmware 1.3.5 or later. The
  client does not start with a ``coap://`` server URI or an IP address,
  because the LwM2M engine verifies the server certificate only for a DNS
  host name.
- **Logs and shell:** UART0 at 115200 baud, on the first USB serial port of
  the Thingy:91 (``/dev/serial/by-id/usb-Nordic_Semiconductor_Thingy*-if01``).
  The ``/dev/ttyACM*`` numbers change when a J-Link probe is connected.
- **Modem shell:** ``at <command>`` sends an AT command to the modem, for
  example ``at AT+CEREG?``. ``at events_enable`` prints the modem
  notifications.

- **Low power:** LTE PSM (requested periodic TAU 3 h, active time 10 s),
  Release Assistance Indication (AS-RAI via ``CONFIG_LWM2M_CLIENT_UTILS_RAI``),
  LwM2M Queue Mode (``UQ``, online for 10 s after the last message), and a
  registration lifetime of 3600 s. In Queue Mode, the client sends a
  registration update before the first message after a sleep period. The DTLS
  socket stays open during sleep
  (``CONFIG_LWM2M_RD_CLIENT_STOP_POLLING_AT_IDLE``), so the CID session
  continues without a new handshake.
  ``CONFIG_PM_DEVICE_RUNTIME`` suspends ``i2c2`` between transfers.
  ``network.c`` disables the ADP5360 3.3 V ``BUCKBOOST`` regulator on
  ``LTE_LC_EVT_MODEM_SLEEP_ENTER`` and on ``network_disconnect()``, and enables
  it again on modem sleep exit and before LTE transfers.
- **Unused peripherals:** ``spi3`` with the ADXL362 and ADXL372
  accelerometers is disabled.
- **Field build:** ``overlay-lowpower.conf`` removes UART, shell, and
  logging, and silences the TF-M log:

  .. code-block:: console

     host:~/workspace/waterlevel_monitor$ make build-thingy91 THINGY91_BUILD=build/thingy91-lp THINGY91_ARGS=-Dfirmware_EXTRA_CONF_FILE=overlay-lowpower.conf

  The field build has no shell, so provision the device credentials with the
  normal build first. They stay in the modem when you flash the field build.

- **Board controller (nRF52840):** The factory connectivity bridge keeps the
  nRF52840 awake for Bluetooth Low Energy (BLE) and adds about 55 µA in sleep.
  Building NCS ``connectivity_bridge`` for ``thingy91/nrf52840`` with BLE and
  USB mass storage disabled (``-DCONFIG_BRIDGE_BLE_ENABLE=n
  -DCONFIG_BRIDGE_MSC_ENABLE=n -DCONFIG_FILE_SYSTEM=n
  -DCONFIG_FAT_FILESYSTEM_ELM=n -DCONFIG_DISK_ACCESS=n -DCONFIG_LOG=n
  -DCONFIG_BOOTLOADER_MCUBOOT=n``) puts the nRF52840 into System OFF when USB
  is unplugged, while keeping USB UART working when USB is connected. Flash it
  with SW2 set to nRF52.

- **Battery:** The board initialises the ADP5360 fuel gauge. The firmware
  reads the level and voltage with the NCS ``adp536x`` library at each
  sample.
- **Device time:** The NCS ``date_time`` library gets the network time
  from the modem after the LTE attach.
- **Watchdog:** The nRF9160 hardware watchdog (``wdt0``, alias
  ``watchdog0``) is the fallback of the task watchdog, with a 10 s minimum
  timeout and 2 s fallback delay so flash page erases during FOTA do not
  trigger a reset.
- **FOTA:** ``src/fota.c`` implements LwM2M object ``5/0`` over HTTPS Pull
  using NCS ``fota_download`` and ``dfu_target_mcuboot`` (1536 B range
  requests, 5 socket retries, auto-schedule disabled until ``5/0/2``). State
  and result are reported through LwM2M Observe on ``5/0``, so the flownexus
  server must support Observe. The download uses the device credentials, so
  the firmware host must have a certificate from the deployment PKI
  (``flownexus_fw_require_mtls: true``). With a Let's Encrypt certificate on
  the firmware host, the download fails. Upload
  ``build/thingy91/firmware/zephyr/zephyr.signed.bin`` to flownexus.

The NCS connectivity monitoring code also tries to write the modem firmware
version to ``3/0/3``. The application keeps its own version there, so the
log shows ``res instance data pointer is read-only [3/0/3/0]`` once after
the LTE attach.

MCUboot verifies the application with an ECDSA P-256 key
(``firmware/sysbuild.conf``). Create the private key once, outside the
repository, and keep a backup: without this key, devices in the field accept
no further update.

.. code-block:: console

   host:~/workspace/waterlevel_monitor$ uv run ../flownexus/devtools/pki.py init-mcuboot-key --out ~/flownexus-pki/mcuboot/waterlevel-ecdsa-p256.pem

Build and sign the firmware. ``WL_MCUBOOT_KEY`` selects a different key file.

.. code-block:: console

   host:~/workspace/waterlevel_monitor$ make build-thingy91

.. warning::

   A plain ``west build`` signs with the public MCUboot development key. Do
   not use such a build in the field, because anybody can sign an update for
   it.

The build contains MCUboot (``mcuboot/zephyr/zephyr.hex``) and the signed
application with TF-M (``firmware/zephyr/zephyr.signed.hex``). Flash them
with J-Link through an external 1.8 V SWD probe, for example the debug output
of a Nordic development kit, connected to the SWD connector of the Thingy:91.
Set switch SW2 of the Thingy:91 to nRF91. If the probe is a development kit,
make sure that it connects to the Thingy:91 and not to its own chip: the word
at ``0x00FF0140`` (``FICR.SIPINFO``) reads ``0x00009160`` on the Thingy:91.

For the first flash, flash both MCUboot and the signed application. Do this
also once on devices with firmware up to v1.2.0: their MCUboot contains the
RSA development key and rejects images with an ECDSA signature, so they cannot
update over FOTA.

.. code-block:: console

   host:~/workspace/waterlevel_monitor$ west flash -d build/thingy91 -r jlink -- --speed=1000

For later updates, flash only the signed application:

.. code-block:: console

   host:~/workspace/waterlevel_monitor$ west flash -d build/thingy91 -r jlink --domain firmware -- --speed=1000

.. _firmware-credentials:

Device Credentials
..................

The modem security tag ``CONFIG_WATERLEVEL_SEC_TAG`` holds one credential set
for LwM2M DTLS and HTTPS FOTA:

- **Device key:** Generated in the modem (``AT%KEYGEN``). It cannot be read.
- **Device certificate chain:** Device certificate with the common name
  ``urn:imei:<IMEI>`` and the Intermediate CA of the deployment.
- **Root CA:** Trust anchor for Leshan and the firmware host.

``scripts/provision_nrf9160.py`` provisions a device over the USB shell. It
needs the CA directory of the flownexus deployment, a flownexus checkout next
to this repository (or ``--flownexus-dir``) and the build with shell. If a
single Thingy:91 is attached, ``--port`` can be omitted:

.. code-block:: console

   host:~/workspace/waterlevel_monitor$ uv run scripts/provision_nrf9160.py --ca-dir ~/flownexus-pki/ca

To point a self-hosted build at your own ``FLOWNEXUS_DASHBOARD_HOST`` instead
of the default ``dashboard.flownexus.org``, pass ``CONFIG_LWM2M_APP_SERVER``
when building:

.. code-block:: console

   host:~/workspace/waterlevel_monitor$ make build-thingy91 THINGY91_ARGS='-DCONFIG_LWM2M_APP_SERVER="coaps://<FLOWNEXUS_DASHBOARD_HOST>:5684"'

The script does these steps:

#. Check the modem firmware (1.3.5 or later) and read the IMEI. If the tag
   already holds a device key, the script stops, unless ``--force`` is set.
#. Stop the LwM2M client, set the modem offline and delete the old
   credentials.
#. Generate the key and sign the certificate signing request (CSR) with
   ``flownexus/devtools/pki.py``.
#. Write the certificate chain and the Root CA, then restart the device.

The script also writes the certificates to ``devices/`` next to the CA
directory. If it fails after step 2, run it again with ``--force``. For the PKI
and its files, see `Device Security
<https://docs.flownexus.org/security/device_security.html>`_.

Power Consumption
.................

The figures are from a plaintext CoAP build. They do not include the DTLS
overhead.

Current consumption was measured on the battery input at 3.7 V with a Nordic
Power Profiler Kit II (PPK2) in source meter mode, with the SWD probe and USB
disconnected, and with an indoor LTE-M signal (1NCE SIM, RSRP −117 dBm).

.. figure:: images/power_measurement_setup.jpg
   :width: 65%

   Thingy:91 supplied by a Nordic PPK2 at 3.7 V for current measurements

.. list-table:: Measured current by operating phase (field build + low-power nRF52840 bridge)
   :header-rows: 1
   :widths: 45 25 30

   * - Phase
     - Measured value
     - Notes
   * - Deep PSM sleep floor
     - 9.8 µA
     - 7.6 µA continuous plus 2.1 µA from 500 ms LwM2M engine polls (down from
       176.2 µA before runtime PM, 3.3 V gating and nRF52840 System OFF)
   * - Sensor sample burst (every 60 s)
     - ~0.05–0.08 mAs (~1 µA avg)
     - 10 LPS28DFW readings (median), 1 BME680 reading, and ADP5360 fuel gauge
   * - Periodic wake, Send, AS-RAI, and DRX
     - 195.3 mAs (54.3 µAh)
     - 5.7 s RRC Connected with AS-RAI (vs. ~21 s without RAI) plus 16 s active
       time at RSRP −117 dBm

The steady-state average current and expected battery life on the Thingy:91
1440 mAh LiPo cell (assuming 80 % usable capacity, 1150 mAh, to account for
temperature and ageing) depend on the report interval ``42769/0/1``:

.. list-table:: Expected battery life at 60 s sampling interval (measured at RSRP −117 dBm)
   :header-rows: 1
   :widths: 30 20 25 25

   * - Report interval
     - Average current
     - Nominal (1440 mAh)
     - Usable 80 % (1150 mAh)
   * - 900 s (15 min, default)
     - 228 µA
     - ~264 days (~8.7 months)
     - ~210 days (~7 months)
   * - 1800 s (30 min)
     - 119 µA
     - ~504 days (~16.6 months)
     - ~400 days (~13 months)
   * - 3600 s (60 min)
     - 65 µA
     - ~925 days (~2.5 years)
     - ~740 days (~2.0 years)

Stronger outdoor LTE-M reception reduces uplink transmit energy and extends
battery life beyond these indoor measurements.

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

The repository is a west manifest repository. It imports the nRF Connect SDK
(NCS) v3.4.3 and only the modules that the firmware needs. Set up a
workspace:

.. code-block:: console

   host:~$ mkdir workspace && cd workspace
   host:~/workspace$ git clone https://github.com/flownexus-lwm2m/waterlevel_monitor
   host:~/workspace$ west init -l waterlevel_monitor
   host:~/workspace$ west update
   host:~/workspace$ west patch apply

``west patch apply`` applies the patches in ``zephyr/patches.yml`` to
the workspace. The patch for the ``lps2xdf`` driver is a backport of
upstream Zephyr commit ``c80298d51a8``. Without it, the driver reports
only half of the fractional part in the 4060 hPa mode, so the water pressure
is up to 0.5 kPa too low. Run ``west patch apply`` again after each
``west update``.

Build and start the client:

.. code-block:: console

   host:~/workspace$ west build -p -b native_sim/native/64 waterlevel_monitor/firmware
   host:~/workspace$ build/firmware/zephyr/zephyr.exe

With autostart, the client registers at ``coap://127.0.0.1:5683`` as
``waterlevel-monitor``. The shell UART uses a pseudoterminal, and the boot log
shows its path.

Run all Twister tests:

.. code-block:: console

   host:~/workspace$ west twister -T waterlevel_monitor/firmware -p native_sim/native/64

The Twister tests are:

- **waterlevel.client.build:** Builds the client only.
- **waterlevel.client.boot:** Checks that both sensors are ready and that the
  first sample has plausible values.
- **waterlevel.client.shell:** Runs ``test_shell.yml`` without autostart, with
  the shell on stdin and stdout.
- **waterlevel.client.cache:** Checks offline caching and ring-buffer wrap.
- **waterlevel.client.outage:** Checks the connection back-off sequence
  against a closed port.
- **waterlevel.drivers.lps28dfw_emul:** Reads values back through the sensor
  API after it sets them in the emulator.
- **waterlevel.persistence:** Checks object 42769 validation, NVS persistence,
  corrupt-record handling, reset and the recovery boot counter.
