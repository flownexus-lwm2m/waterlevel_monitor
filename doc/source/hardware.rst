.. SPDX-License-Identifier: Apache-2.0
   Copyright (c) 2026 Jonas Remmert

.. _hardware:

Hardware
========

.. meta::
   :description: Hardware prototype of the Waterlevel Monitor: Nordic
      Thingy:91 with an ST LPS28DFW pressure sensor in a waterproof housing.

The hardware prototype is a Nordic Thingy:91 with a connected ST LPS28DFW
pressure sensor. The firmware supports it as board ``thingy91/nrf9160/ns``,
see :ref:`firmware-thingy91`. A new device needs MCUboot over SWD and its
device credentials over USB, see :ref:`firmware-credentials`.

.. figure:: images/hardware_assembled.jpg
   :width: 70%

   Assembled system

Pressure Sensor
---------------

The pressure sensor is in a waterproof housing, so it can operate under
water. It connects to the Thingy:91 over I2C through a 5-wire cable. The
wires are named PE and 1 to 4.

.. list-table:: Pinout of the pressure sensor cable
   :header-rows: 1
   :widths: 20 80

   * - Pin
     - Function
   * - PE
     - GND
   * - 1
     - I2C SDA
   * - 2
     - I2C SCL
   * - 3
     - Interrupt
   * - 4
     - VCC 1.8 V

The sensor is on the Thingy:91 sensor bus ``i2c2`` of the nRF9160, together
with the on-board sensors:

.. list-table:: Connection to the nRF9160
   :header-rows: 1
   :widths: 20 30 50

   * - Cable pin
     - nRF9160
     - Function
   * - 1
     - P0.11
     - ``i2c2`` SDA
   * - 2
     - P0.12
     - ``i2c2`` SCL
   * - 3
     - (not used)
     - The firmware polls the sensor and does not use the interrupt.

The LPS28DFW has the I2C address 0x5C. Because of the long cable,
``i2c2`` runs at 100 kHz. The on-board BME680 (address 0x76) on the same bus
measures the ambient air pressure in the vented housing.

.. figure:: images/pressure_sensor_housing.jpg
   :width: 25%

   Pressure sensor in the waterproof housing

.. figure:: images/pressure_sensor_cable.jpg
   :width: 25%

   Cable connection of the pressure sensor

Mounting
--------

.. figure:: images/hardware_mounted.jpg
   :width: 50%

   Assembled system, ready for mounting
