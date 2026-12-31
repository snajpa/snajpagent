# SPDX-License-Identifier: GPL-2.0-only
# Use library entry points, not the general-purpose CLI, shell or file commands.
IPMI_DIR = build/ipmitool
IPMI_OBJS = $(addprefix $(IPMI_DIR)/lib/,helper.o ipmi_sdr.o ipmi_sel.o ipmi_sol.o \
    ipmi_pef.o ipmi_lanp.o ipmi_fru.o ipmi_chassis.o ipmi_mc.o log.o dimm_spd.o \
    ipmi_sensor.o ipmi_user.o ipmi_quantaoem.o ipmi_channel.o ipmi_strings.o ipmi_oem.o ipmi_picmg.o \
    ipmi_sdradd.o ipmi_dcmi.o hpm2.o ipmi_vita.o ipmi_time.o)
IPMI_OBJS += $(addprefix $(IPMI_DIR)/src/plugins/,ipmi_intf.o lan/lan.o lan/auth.o \
    lanplus/lanplus.o lanplus/lanplus_strings.o lanplus/lanplus_crypt.o lanplus/lanplus_dump.o)
ifeq ($(TARGET_OS),Linux)
IPMI_OBJS += $(IPMI_DIR)/src/plugins/open/open.o
endif
IPMI_HEADERS = -isystem $(IPMI_DIR)/include -isystem $(IPMI_DIR)/src/plugins/lanplus
IPMI_NATIVE = $(addprefix src/,ipmi.o ipmi_crypto.o)
COMMON_SRC += src/ipmi.c src/ipmi_crypto.c
IPMI_ADAPTERS = $(IPMI_NATIVE) $(addprefix tests/.fixture-obj/,$(IPMI_NATIVE)) \
    $(addprefix tests/.transport-obj/,$(IPMI_NATIVE))
ifeq ($(TARGET_OS),Windows)
IPMI_WINDOWS = native/ipmi/windows.py native/ipmi/windows_sol.h
$(IPMI_OBJS): override CPPFLAGS += -Isrc
endif
$(IPMI_DIR)/.prepared: $(IPMI_WINDOWS) $(IPMITOOL_ARCHIVE) native/ipmi/ipmi.mk
	mkdir -p $(IPMI_DIR)
	tar -xf "$(IPMITOOL_ARCHIVE)" -C $(IPMI_DIR) --strip-components=1
ifneq ($(IPMI_WINDOWS),)
	python3 native/ipmi/windows.py $(IPMI_DIR)
endif
	touch $@

$(IPMI_DIR)/lib/ipmi_sel.o: override CPPFLAGS += -Dindex=strchr
$(IPMI_OBJS): $(IPMI_DIR)/.prepared native/ipmi/config.h native/ipmi/openssl/md5.h \
        native/ipmi/openssl/rand.h $(BUILD_INPUTS)
	$(CC) -Inative/ipmi $(COMMON_CPPFLAGS) $(CFLAGS) $(IPMI_HEADERS) -w -std=gnu11 \
	    -D_DEFAULT_SOURCE -D_GNU_SOURCE -include native/ipmi/config.h -fno-strict-aliasing \
	    -ffunction-sections -fdata-sections -c $(@:.o=.c) -o $@

$(IPMI_ADAPTERS): $(IPMI_DIR)/.prepared native/ipmi/config.h
$(IPMI_ADAPTERS): override CPPFLAGS += $(IPMI_HEADERS) -include native/ipmi/config.h
$(FIXTURE_BIN) tests/snajpagent-transport tests/test_provider_transport: $(IPMI_OBJS)
