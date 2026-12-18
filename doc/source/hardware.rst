.. SPDX-License-Identifier: Apache-2.0
   Copyright (c) 2026 Jonas Remmert

.. _hardware:

Hardware
========

.. meta::
   :description: Hardware prototype of the Waterlevel Monitor: Nordic
      Thingy:91 with an ST LPS28DFW pressure sensor in a waterproof housing.

The hardware prototype is a Nordic Thingy:91 with a connected ST LPS28DFW
pressure sensor. The firmware in this repository runs only on ``native_sim``
with emulated sensors, see :ref:`firmware`. It does not support the
hardware yet.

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
