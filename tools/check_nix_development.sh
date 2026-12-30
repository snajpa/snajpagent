#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu

# Require the selected dependencies so configure cannot silently reduce coverage.
./configure --debug --require-av --require-pdf --require-ssh --require-vnc --require-audio-device
for setting in WITH_VM WITH_SPICE WITH_SSH WITH_VNC WITH_AV WITH_PDF WITH_AUDIO_DEVICE; do
    grep -Eq "^$setting [?:]?= 1$" config.mk
done
pkg-config --exists mbedcrypto libpng
test "$WITH_RESIDENT_VOICE" = 1
test -r "$RESIDENT_SPEECH_LIB"
make -j"${NIX_BUILD_CORES:-2}" BUILD_VERSION=nix-development \
    all tests/test_tools tests/test_skills tests/test_store tests/test_miniaudio_resampling
./snajpagent -V
./tests/test_tools
./tests/test_skills
./tests/test_miniaudio_resampling
python3 tests/test_toolbox.py ./snajpagent
SNAJPAGENT_TEST_TOOLBOX=1 python3 tests/test_running.py
python3 tests/skills.py RuntimeSkills
python3 tests/skills.py Skills
make BUILD_VERSION=nix-development nixcheck stylecheck
