.. SPDX-License-Identifier: Apache-2.0
   Copyright (c) 2026 Jonas Remmert

Waterlevel Monitor
==================

.. meta::
   :description: flownexus customer app example that shows the water level of
      tanks from two LPS28DFW pressure sensors per device.

Waterlevel Monitor is an example customer app for `flownexus`_. It calculates
the water level of a tank from the hydrostatic pressure at the tank bottom and
the ambient air pressure, and shows it in the flownexus web interface at
``/apps/waterlevel/``.

The repository contains these parts:

- **Firmware (``firmware/``):** Zephyr Lightweight M2M (LwM2M) client for
  ``native_sim`` and the Nordic Thingy:91. On ``native_sim``, two emulated
  ST LPS28DFW sensors supply the water and air pressure. On the Thingy:91, an
  external LPS28DFW supplies the water pressure and the on-board BME680 the
  air pressure.
- **Object model (``lwm2m-models/``):** OMA XML file of the custom sampler
  configuration object 42769.
- **Server app (``waterlevel_monitor/``):** Django app that flownexus loads
  through the ``flownexus.apps`` entry point.

Architecture
------------

.. mgram:: diagrams/architecture_stack.mgram
   :theme: diagrams/theme_stack.toml
   :caption: Waterlevel Monitor architecture stack (telemetry uplink on the
      highlighted left column, downlink in the middle; select a component to
      open its page)

Data flows from the device to the app as follows:

#. The device sends ``3323/0/5700`` (water pressure), ``3323/1/5700`` (air
   pressure), ``3303/0/5700`` (water temperature), ``3303/1/5700`` (air
   temperature) and ``3/0/9`` (battery level) with the LwM2M Send operation
   in SenML CBOR at each report interval.
#. Leshan receives the Send and forwards the values to the Django ingest API.
#. Django stores the values as flownexus resources. It stores only resources
   with a known object model, so Leshan and Django both load
   ``lwm2m-models/42769-1_0.xml``.
#. The app reads the latest and historical values from the flownexus models
   and calculates depth, fill level and volume at request time.

Writes from the tank page to the device go through the flownexus operation
queue and Leshan to object 42769.

The app does not change flownexus. It uses only the customer app contract:
entry point, ``CustomerAppConfig``, ``ui/base.html``, the flownexus services
for access control and queued writes, and live updates. See `Customer Apps
<https://docs.flownexus.org/developer/customer_apps.html>`_ in the flownexus
documentation.

.. toctree::
   :hidden:

   firmware
   testing
   hardware
   server_app
   deployment

.. _flownexus: https://docs.flownexus.org/
