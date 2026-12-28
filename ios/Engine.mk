# SPDX-License-Identifier: GPL-2.0-only
WITH_SPICE = 0
WITH_VM = 1
override BUILD_INPUTS := $(IOS_BUILD)/.build-inputs
override VERSION_INPUT := $(IOS_BUILD)/.build-version
include Makefile

IOS_OBJECTS = $(patsubst src/%.o,$(IOS_BUILD)/%.o,$(filter-out src/top.o,$(COMMON_OBJ)))
$(BUILD_INPUTS) $(VERSION_INPUT): | $(IOS_BUILD)
$(IOS_BUILD):
	@mkdir -p $@
$(IOS_OBJECTS): $(BUILD_INPUTS) ios/Engine.mk
$(filter $(addprefix $(IOS_BUILD)/,$(VERSION_OBJS)),$(IOS_OBJECTS)): $(VERSION_INPUT)
$(IOS_BUILD)/engine.a: $(IOS_OBJECTS)
	$(AR) rcs $@ $^

$(IOS_BUILD)/web.o: build/web.html.inc build/web.js.inc
$(IOS_BUILD)/vnc.o: build/vnc.py.inc
$(IOS_BUILD)/%.o: src/%.c
	@mkdir -p $(@D)
	$(CC) $(OBJECT_CPPFLAGS) $(JANSSON_CFLAGS) $(CURL_CFLAGS) $(CFLAGS) $(DEPFLAGS) \
		-DSNAJPAGENT_IOS=1 -Isrc -Ibuild -c $< -o $@
-include $(IOS_OBJECTS:.o=.d)

# Run the app pipes with the process-free engine on a development Mac.
$(IOS_BUILD)/driver: tests/ios_driver.c $(IOS_BUILD)/engine.a
	$(CC) $(CFLAGS) -Isrc -o $@ $^ $(LDLIBS) $(CURL_LIBS)
