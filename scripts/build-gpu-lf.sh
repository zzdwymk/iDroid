#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later

# Compatibility entry point retained from v0.6. LF is enforced by .gitattributes;
# delegate to the official builder, including current Vulkan adapter/shim inputs.
set -eu
exec bash "$(dirname "$0")/build-gpu.sh" "$@"
