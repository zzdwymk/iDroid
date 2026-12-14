#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later OR LGPL-3.0-or-later

# Compatibility entry point: use the official mechanical preparation step.
set -eu
exec bash "$(dirname "$0")/prepare.sh" "$@"
