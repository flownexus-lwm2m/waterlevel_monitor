# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Jonas Remmert
#
# Configuration file for the Sphinx documentation builder.
# https://www.sphinx-doc.org/en/master/usage/configuration.html

import subprocess

project = "Waterlevel Monitor"

try:
    version = (
        subprocess.check_output(["git", "describe", "--tags", "--dirty"], stderr=subprocess.DEVNULL)
        .decode("utf-8")
        .strip()
    )
except (subprocess.CalledProcessError, FileNotFoundError):
    version = "unknown"

release = version

extensions = [
    "mgram.sphinx",
    "sphinx_copybutton",
]

mgram_theme = "diagrams/theme.toml"


def mgram_ref_resolver(app, fromdocname, ref):
    docname, _, anchor = ref.partition("#")
    if docname not in app.env.all_docs:
        return None
    uri = app.builder.get_relative_uri(fromdocname, docname)
    return f"{uri}#{anchor}" if anchor else uri

copybutton_prompt_text = r"(?:host|uart):[^$]*\$ "
copybutton_prompt_is_regexp = True

html_theme = "sphinx_book_theme"
html_title = "Waterlevel Monitor"
html_static_path = ["_static"]
html_favicon = "_static/flownexus_favicon.svg"
html_css_files = ["custom.css"]
html_show_copyright = False
html_show_sphinx = False

html_theme_options = {
    "repository_url": "https://github.com/flownexus-lwm2m/waterlevel_monitor",
    "repository_branch": "main",
    "path_to_docs": "doc/source/",
    "use_repository_button": True,
    "use_issues_button": True,
    "use_edit_page_button": True,
    "use_download_button": False,
    "navigation_with_keys": False,
    "navbar_persistent": [],
    "footer_content_items": [],
    "logo": {
        "image_light": "_static/flownexus_logo_dark.svg",
        "image_dark": "_static/flownexus_logo_light.svg",
    },
}
