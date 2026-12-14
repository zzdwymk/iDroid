#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
cd "$(dirname "$0")/../.."
out=build/dns-host-tests
mkdir -p "$out"
"${CXX:-g++}" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread \
  tests/host/dnsresolvertest.cpp -o "$out/dnsresolvertest"
"${CC:-cc}" -std=c11 -O1 -g -Wall -Wextra -Werror \
  tests/host/dnsreplytest.c -o "$out/dnsreplytest"
"$out/dnsresolvertest"
"$out/dnsreplytest"
