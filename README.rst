Waterlevel Monitor
==================

Example customer app for flownexus_. A Zephyr Lightweight M2M (LwM2M) client
reports the water and air pressure of a tank. A Django app in flownexus
calculates depth, fill level and volume, and shows them at
``/apps/waterlevel/``.

.. image:: doc/source/images/waterlevel_overview.webp
   :alt: Waterlevel Monitor tank overview showing fill gauges, 24-hour trend charts, and low-level and battery indicators

- ``firmware/``: Zephyr LwM2M client for ``native_sim/native/64`` with an
  LPS28DFW emulator, and for the Nordic Thingy:91 (``thingy91/nrf9160/ns``)
  over LTE-M.
- ``lwm2m-models/``: object 42769 (Waterlevel Sampler Config). The ID is in
  the OMA test range and is not for production.
- ``waterlevel_monitor/``: flownexus customer app (Django).

Quick Start
-----------

Set up a west workspace next to a flownexus checkout, start flownexus with
the app, then build and start the client in a second terminal:

.. code-block:: console

   $ mkdir workspace && cd workspace
   $ git clone https://github.com/flownexus-lwm2m/flownexus
   $ git clone https://github.com/flownexus-lwm2m/waterlevel_monitor
   $ west init -l waterlevel_monitor && west update
   $ make -C flownexus server-run CUSTOMER_APPS=../waterlevel_monitor

   $ west build -p -b native_sim/native/64 waterlevel_monitor/firmware
   $ build/firmware/zephyr/zephyr.exe

Open http://127.0.0.1:8000/apps/waterlevel/tanks/. After the first report, the
device is listed under **Unassigned pressure devices**: select **Add as tank**.

Documentation
-------------

https://flownexus-lwm2m.github.io/waterlevel_monitor/

The sources are in ``doc/``. Build them with:

.. code-block:: console

   $ make docs-html

.. _flownexus: https://docs.flownexus.org/
