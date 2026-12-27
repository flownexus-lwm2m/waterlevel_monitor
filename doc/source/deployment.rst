.. SPDX-License-Identifier: Apache-2.0
   Copyright (c) 2026 Jonas Remmert

.. _deployment:

Deployment
==========

.. meta::
   :description: Run the Waterlevel Monitor with flownexus locally, run the
      tests, and deploy it to production with the flownexus Ansible role.

The app runs inside the flownexus Django image. The repository contains no
container build: flownexus installs the app into its Django image, locally
with ``make server-run`` and in production with the Ansible role. Both use
the same Containerfile. The app declares no Python dependencies, because it
uses only packages that flownexus already pins.

Local Stack
-----------

Run the command in the flownexus checkout. ``CUSTOMER_APPS`` is the path to
this checkout, relative to the flownexus checkout:

.. code-block:: console

   host:~/workspace/flownexus$ make server-run CUSTOMER_APPS=../waterlevel_monitor

The stack has these properties:

- **Web interface:** ``http://127.0.0.1:8000/apps/waterlevel/``.
  ``DJANGO_BIND=0.0.0.0`` publishes Django on all interfaces.
- **Login:** user ``admin``, password ``admin``.
- **LwM2M:** Leshan listens on UDP port 5683 on all interfaces. The
  firmware default server URI ``coap://127.0.0.1:5683`` matches.
- **Object models:** flownexus mounts ``lwm2m-models/`` into Leshan and
  Django. The Django ``migrate`` step syncs the models.
- **Source:** The build copies the working tree, so uncommitted changes are
  included. Restart ``make server-run`` after a change. For fast UI iteration
  without container rebuilds, run
  ``make run-mock CUSTOMER_APPS=../waterlevel_monitor`` in the flownexus
  checkout instead (editable install with auto-reload).

Build and start the simulated firmware in a second terminal, in the west
workspace:

.. code-block:: console

   host:~/workspace$ west build -p -b native_sim/native/64 waterlevel_monitor/firmware
   host:~/workspace$ build/zephyr/zephyr.exe

The device registers at Leshan and shows under **Manage tanks**
(``/apps/waterlevel/tanks/``) as an unassigned pressure device. Select
**Add as tank** to create a tank for it. See :ref:`firmware` for the workspace
setup and the shell commands.

Tests
-----

The Python checks run in a flownexus checkout with the app installed in
editable mode. ``FLOWNEXUS_DIR`` names the checkout (default
``../flownexus``). Unless ``POSTGRES_HOST`` is set, ``make test`` starts the
flownexus TimescaleDB test database automatically:

.. code-block:: console

   host:~/workspace/waterlevel_monitor$ make lint
   host:~/workspace/waterlevel_monitor$ make test

- **make lint:** ``ruff check`` and ``ruff format --check``.
- **make test-unit:** Calculation tests only. They need no database.
- **make test:** All tests against the flownexus TimescaleDB test database
  on ``127.0.0.1:5439``. ``POSTGRES_HOST``, ``POSTGRES_PORT``,
  ``POSTGRES_DB``, ``POSTGRES_USER`` and ``POSTGRES_PASSWORD`` override the
  connection.

Production
----------

For production, use the flownexus Ansible deployment. The variable
``flownexus_customer_apps`` is a list of Git repositories and refs of
customer apps that the deployment installs into the flownexus Django image:

.. code-block:: yaml

   flownexus_customer_apps:
     - repo: https://github.com/flownexus-lwm2m/waterlevel_monitor.git
       ref: <commit or tag>

Set ``ref`` to a tag or a commit for a reproducible deployment. The host
builds a Django image with the app from the pinned flownexus image, and Leshan
and Django mount the ``lwm2m-models/`` files of the app. No file of this
repository changes between the local stack and production. In a GitHub
deployment, set the repository variable ``FLOWNEXUS_CUSTOMER_APPS`` to the
same list as JSON. See `Customer Apps
<https://docs.flownexus.org/admin/deployment.html#admin-customer-apps>`_ and
`Configuration <https://docs.flownexus.org/reference/configuration.html>`_ in
the flownexus documentation. For flashing and provisioning a Thingy:91 against
your own deployment, see :ref:`firmware-credentials`.

.. note::

   flownexus supports ``flownexus_customer_apps`` after v0.9.0.

Documentation
-------------

Build this documentation:

.. code-block:: console

   host:~/workspace/waterlevel_monitor$ make docs-html
