# SPDX-License-Identifier: GPL-2.0-only
PREFIX = /usr/local
MANPREFIX = $(PREFIX)/share/man
CC = cc
CPPFLAGS = -D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=700 -D_FILE_OFFSET_BITS=64
DEBUG ?= 0
ifeq ($(DEBUG),0)
CFLAGS = -std=c11 -Os -g -Wall -Wextra -Wpedantic -Werror
else ifeq ($(DEBUG),1)
CFLAGS = -std=c11 -Og -g -fno-omit-frame-pointer -Wall -Wextra -Wpedantic -Werror
else
$(error DEBUG must be 0 (production) or 1 (debug))
endif
STRIP ?= strip
OBJCOPY ?= objcopy
DSYMUTIL ?= dsymutil
LDFLAGS =
# Pinned builds pass applet archives here. No downloads in a bare make.
TOOLBOX_LIBS ?=
override CPPFLAGS += -DSNAJPAGENT_TOOLBOX=$(if $(strip $(TOOLBOX_LIBS)),1,0)
JANSSON_CFLAGS = $(shell pkg-config --cflags jansson 2>/dev/null)
JANSSON_LIBS = $(shell pkg-config --libs jansson 2>/dev/null || printf '%s' '-l:libjansson.so.4')
YAML_CFLAGS ?= $(shell pkg-config --cflags yaml-0.1)
YAML_LIBS ?= $(shell pkg-config --libs yaml-0.1)
override CPPFLAGS += $(YAML_CFLAGS)
LDLIBS = $(JANSSON_LIBS)
override LDLIBS += $(YAML_LIBS)
ZLIB_LIBS ?= $(shell pkg-config --libs zlib)
override LDLIBS += $(ZLIB_LIBS)
ZSTD_CFLAGS ?= $(shell pkg-config --cflags libzstd)
ZSTD_LIBS ?= $(shell pkg-config --libs libzstd)
override CPPFLAGS += $(ZSTD_CFLAGS)
override LDLIBS += $(ZSTD_LIBS)
CURL_CFLAGS =
CURL_LIBS = -lcurl
WITH_VM ?= 0
ifneq ($(WITH_VM),0)
ifneq ($(WITH_VM),1)
$(error WITH_VM must be 1 or 0)
endif
endif
override CPPFLAGS += -DSNAJPAGENT_VM=$(WITH_VM)
VTERM_CFLAGS ?= $(shell $(PKG_CONFIG) --cflags snajpagent-vterm)
VTERM_LIBS ?= $(shell $(PKG_CONFIG) --libs snajpagent-vterm)
PKG_CONFIG ?= pkg-config
WIREGUARD_ARCHIVE ?=
IPMITOOL_ARCHIVE ?=
WITH_WIREGUARD = $(if $(strip $(WIREGUARD_ARCHIVE)),1,0)
override CPPFLAGS += -DSNAJPAGENT_WIREGUARD=$(WITH_WIREGUARD)
WITH_SSH ?= auto
SSH_CFLAGS ?= $(shell $(PKG_CONFIG) --cflags libssh)
SSH_LIBS ?= $(shell $(PKG_CONFIG) --libs libssh)
ifeq ($(WITH_SSH),auto)
SSH_ENABLED := $(shell $(PKG_CONFIG) --atleast-version=0.12.2 libssh && printf 1 || printf 0)
else ifneq ($(filter $(WITH_SSH),0 1),)
SSH_ENABLED := $(WITH_SSH)
else
$(error WITH_SSH must be auto, 1 or 0)
endif
ifeq ($(SSH_ENABLED),1)
override LDLIBS += $(SSH_LIBS)
endif
override CPPFLAGS += -DSNAJPAGENT_SSH=$(SSH_ENABLED)
WITH_VNC ?= auto
VNC_CFLAGS ?= $(shell $(PKG_CONFIG) --cflags libpng zlib 2>/dev/null) $(shell $(PKG_CONFIG) --cflags mbedcrypto 2>/dev/null)
VNC_LIBS ?= $(shell $(PKG_CONFIG) --libs libpng zlib) $(shell $(PKG_CONFIG) --libs mbedcrypto 2>/dev/null || printf '%s' -lmbedcrypto)
ifeq ($(WITH_VNC),auto)
VNC_ENABLED := $(shell $(PKG_CONFIG) --exists libpng zlib mbedcrypto && printf 1 || printf 0)
else ifneq ($(filter $(WITH_VNC),0 1),)
VNC_ENABLED := $(WITH_VNC)
else
$(error WITH_VNC must be auto, 1 or 0)
endif
ifeq ($(VNC_ENABLED),1)
override LDLIBS += $(VNC_LIBS)
endif
override CPPFLAGS += -DSNAJPAGENT_VNC=$(VNC_ENABLED)
WITH_TLS ?= auto
TLS_CFLAGS ?= $(shell $(PKG_CONFIG) --cflags mbedtls 2>/dev/null)
TLS_LIBS ?= $(shell $(PKG_CONFIG) --libs mbedtls mbedx509 mbedcrypto 2>/dev/null || printf '%s' '-lmbedtls -lmbedx509 -lmbedcrypto')
ifeq ($(WITH_TLS),auto)
TLS_ENABLED := $(shell $(PKG_CONFIG) --atleast-version=3.6 mbedtls && printf 1 || printf 0)
else ifneq ($(filter $(WITH_TLS),0 1),)
TLS_ENABLED := $(WITH_TLS)
else
$(error WITH_TLS must be auto, 1 or 0)
endif
ifeq ($(TLS_ENABLED),1)
override CPPFLAGS += $(TLS_CFLAGS)
override LDLIBS += $(TLS_LIBS)
endif
override CPPFLAGS += -DSNAJPAGENT_TLS=$(TLS_ENABLED)
WITH_IPMI = $(if $(strip $(IPMITOOL_ARCHIVE)),1,0)
override CPPFLAGS += -DSNAJPAGENT_IPMI=$(WITH_IPMI)
ifeq ($(WITH_IPMI),1)
override LDLIBS += -lm
ifneq ($(TLS_ENABLED),1)
$(error IPMITOOL_ARCHIVE requires WITH_TLS=1)
endif
endif
WITH_SPICE ?= 1
ifeq ($(WITH_SPICE),1)
SPICE_CFLAGS ?= $(shell $(PKG_CONFIG) --cflags mbedcrypto 2>/dev/null)
SPICE_LIBS ?= -lmbedcrypto
override CPPFLAGS += $(SPICE_CFLAGS)
override LDLIBS += $(SPICE_LIBS)
else ifneq ($(WITH_SPICE),0)
$(error WITH_SPICE must be 1 or 0)
endif
override CPPFLAGS += -DSNAJPAGENT_SPICE=$(WITH_SPICE)
WITH_AV ?= 0
ifeq ($(WITH_AV),1)
AV_CFLAGS ?= $(shell pkg-config --cflags libavformat libavcodec libavutil libswresample libswscale)
AV_LIBS ?= $(shell pkg-config --libs libavformat libavcodec libavutil libswresample libswscale)
else ifeq ($(WITH_AV),0)
AV_CFLAGS =
AV_LIBS =
else
$(error WITH_AV must be 1 (linked audio/video) or 0 (custom lean build))
endif
override CPPFLAGS += -DSNAJPAGENT_AV=$(WITH_AV) $(AV_CFLAGS)
override LDLIBS += $(AV_LIBS)
WITH_PDF ?= 0
HAVE_POPPLER_NEW_API ?= 0
HAVE_POPPLER_SUBSTREAM_UNIQUE_PTR ?= 0
ifeq ($(WITH_PDF),1)
CXX ?= c++
CXXFLAGS ?= $(filter-out -std=c11,$(CFLAGS)) -std=c++20
PDF_CFLAGS ?= $(patsubst -I%,-isystem %,$(shell pkg-config --cflags poppler libpng))
PDF_LIBS ?= $(shell pkg-config --libs poppler libpng) -lstdc++
PDF_OBJ = src/pdf.o
else ifeq ($(WITH_PDF),0)
PDF_CFLAGS =
PDF_LIBS =
PDF_OBJ = src/pdf_stub.o
else
$(error WITH_PDF must be 1 (linked PDF) or 0 (custom lean build))
endif
override CPPFLAGS += -DSNAJPAGENT_PDF=$(WITH_PDF)
override LDLIBS += $(PDF_LIBS)
ifeq ($(WITH_SPICE),1)
ifeq ($(WITH_PDF),1)
SPICE_PNG_CFLAGS = $(PDF_CFLAGS)
else
SPICE_PNG_CFLAGS ?= $(shell $(PKG_CONFIG) --cflags libpng)
SPICE_PNG_LIBS ?= $(shell $(PKG_CONFIG) --libs libpng)
override LDLIBS += $(SPICE_PNG_LIBS)
endif
endif
WITH_AUDIO_DEVICE ?= 0
ifeq ($(WITH_AUDIO_DEVICE),1)
RTC_CFLAGS ?=
RTC_LIBS ?= -ldatachannel -lopus
override CPPFLAGS += $(RTC_CFLAGS)
override LDLIBS += $(RTC_LIBS)
AEC_CFLAGS ?= $(shell pkg-config --cflags speexdsp)
AEC_LIBS ?= $(shell pkg-config --libs speexdsp)
override CPPFLAGS += $(AEC_CFLAGS)
override LDLIBS += $(AEC_LIBS)
MINIAUDIO_CFLAGS ?= $(shell pkg-config --cflags miniaudio 2>/dev/null)
AUDIO_DEVICE_LIBS ?= $(if $(filter Windows Windows_NT,$(TARGET_OS)),-lole32 -lwinmm,$(if $(filter Darwin,$(TARGET_OS)),-framework CoreFoundation -framework CoreAudio -framework AudioToolbox,$(if $(filter FreeBSD OpenBSD NetBSD,$(TARGET_OS)),-lm,-ldl -lm)))
AUDIO_DEVICE_OBJ = src/miniaudio.o
else ifeq ($(WITH_AUDIO_DEVICE),0)
MINIAUDIO_CFLAGS =
AUDIO_DEVICE_LIBS =
AUDIO_DEVICE_OBJ =
else
$(error WITH_AUDIO_DEVICE must be 1 or 0 (custom lean build))
endif
override CPPFLAGS += -DSNAJPAGENT_AUDIO_DEVICE=$(WITH_AUDIO_DEVICE) $(MINIAUDIO_CFLAGS)
override LDLIBS += $(AUDIO_DEVICE_LIBS)

WITH_RESIDENT_VOICE = 0
ifeq ($(WITH_RESIDENT_VOICE),1)
ifneq ($(WITH_AUDIO_DEVICE),1)
$(error resident voice requires WITH_AUDIO_DEVICE=1)
endif
WHISPER_CFLAGS ?= $(shell pkg-config --cflags whisper)
WHISPER_LIBS ?= $(shell pkg-config --libs whisper)
RESIDENT_SPEECH_LIB ?= build/native-speech/release/libsnajpagent_speech.a
override CPPFLAGS += $(WHISPER_CFLAGS)
override LDLIBS += $(WHISPER_LIBS) $(RESIDENT_SPEECH_LIB) $(NATIVE_SPEECH_LIBS)
else ifneq ($(WITH_RESIDENT_VOICE),0)
$(error WITH_RESIDENT_VOICE must be 1 or 0)
endif
override CPPFLAGS += -DSNAJPAGENT_RESIDENT_VOICE=$(WITH_RESIDENT_VOICE)

WITH_OFFICE ?= 0
WITH_OFFICE_COMMANDS ?= 0
ifeq ($(WITH_OFFICE),1)
ifeq ($(WITH_OFFICE_COMMANDS),1)
$(error WITH_OFFICE=1 and WITH_OFFICE_COMMANDS=1 are mutually exclusive Office states)
endif
ifneq ($(WITH_PDF),1)
$(error WITH_OFFICE=1 requires WITH_PDF=1; disable both for a lean build)
endif
# Relative roots are resolved from the executable, not the conversion cwd.
# Supply OFFICE_CFLAGS/OFFICE_LIBS explicitly when compiling a relative bundle.
OFFICE_ROOT ?= /usr/lib/libreoffice
OFFICE_CFLAGS ?= $(shell pkg-config --cflags libarchive libxml-2.0 libpng) -I$(OFFICE_ROOT)/../../include
OFFICE_LIBS ?= $(shell pkg-config --libs libarchive libxml-2.0 libpng) -L$(OFFICE_ROOT)/program -Wl,-rpath,$(OFFICE_ROOT)/program -lsofficeapp
else ifeq ($(WITH_OFFICE),0)
OFFICE_CFLAGS =
OFFICE_LIBS =
else
$(error WITH_OFFICE must be 1 or 0 (custom lean build))
endif
ifneq ($(WITH_OFFICE_COMMANDS),0)
ifneq ($(WITH_OFFICE_COMMANDS),1)
$(error WITH_OFFICE_COMMANDS must be 1 or 0 (custom lean build))
endif
endif
override CPPFLAGS += -DSNAJPAGENT_OFFICE=$(WITH_OFFICE) -DSNAJPAGENT_OFFICE_COMMANDS=$(WITH_OFFICE_COMMANDS) -DSNAJPAGENT_OFFICE_ROOT='"$(OFFICE_ROOT)"' $(OFFICE_CFLAGS)
override LDLIBS += $(OFFICE_LIBS)
