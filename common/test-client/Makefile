CC             ?= cc
WAYLAND_SCANNER ?= wayland-scanner
PKG_CONFIG     ?= pkg-config

BUILD    ?= build
CFLAGS ?= -O2 -g -Wall -Wextra -Wno-unused-parameter
CFLAGS += $(shell $(PKG_CONFIG) --cflags wayland-client)
LDLIBS += $(shell $(PKG_CONFIG) --libs wayland-client)

PROTOCOLS = \
	xdg-shell-client-protocol \
	wlr-virtual-pointer-unstable-v1 \
	wlr-layer-shell-unstable-v1 \
	ext-foreign-toplevel-list-v1 \
	ext-image-capture-source-v1 \
	ext-image-copy-capture-v1

PROTO_HEADERS = $(addprefix $(BUILD)/,$(addsuffix .h,$(PROTOCOLS)))
PROTO_OBJECTS = $(addprefix $(BUILD)/,$(addsuffix .o,$(PROTOCOLS)))

all: $(BUILD)/ultrabolic-test-client $(BUILD)/ultrabolic-vpointer $(BUILD)/ultrabolic-window-capture $(BUILD)/ultrabolic-layer

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.h: protocols/%.xml | $(BUILD)
	$(WAYLAND_SCANNER) client-header $< $@

$(BUILD)/%.c: protocols/%.xml | $(BUILD)
	$(WAYLAND_SCANNER) private-code $< $@

$(BUILD)/%.o: $(BUILD)/%.c | $(BUILD)
	$(CC) $(CFLAGS) -I$(BUILD) -c $< -o $@

$(BUILD)/test_pattern.o: test_pattern.c $(BUILD)/xdg-shell-client-protocol.h | $(BUILD)
	$(CC) $(CFLAGS) -I$(BUILD) -c $< -o $@

$(BUILD)/vpointer.o: vpointer.c $(BUILD)/wlr-virtual-pointer-unstable-v1.h | $(BUILD)
	$(CC) $(CFLAGS) -I$(BUILD) -c $< -o $@

$(BUILD)/window_capture.o: window_capture.c $(BUILD)/ext-foreign-toplevel-list-v1.h $(BUILD)/ext-image-capture-source-v1.h $(BUILD)/ext-image-copy-capture-v1.h | $(BUILD)
	$(CC) $(CFLAGS) -I$(BUILD) -c $< -o $@

$(BUILD)/layer_surface.o: layer_surface.c $(BUILD)/wlr-layer-shell-unstable-v1.h | $(BUILD)
	$(CC) $(CFLAGS) -I$(BUILD) -c $< -o $@

$(BUILD)/ultrabolic-test-client: $(BUILD)/test_pattern.o $(BUILD)/xdg-shell-client-protocol.o
	$(CC) $^ -o $@ $(LDLIBS)

$(BUILD)/ultrabolic-vpointer: $(BUILD)/vpointer.o $(BUILD)/wlr-virtual-pointer-unstable-v1.o
	$(CC) $^ -o $@ $(LDLIBS)

$(BUILD)/ultrabolic-window-capture: $(BUILD)/window_capture.o $(BUILD)/ext-foreign-toplevel-list-v1.o $(BUILD)/ext-image-capture-source-v1.o $(BUILD)/ext-image-copy-capture-v1.o
	$(CC) $^ -o $@ $(LDLIBS)

$(BUILD)/ultrabolic-layer: $(BUILD)/layer_surface.o $(BUILD)/wlr-layer-shell-unstable-v1.o $(BUILD)/xdg-shell-client-protocol.o
	$(CC) $^ -o $@ $(LDLIBS)

clean:
	rm -rf $(BUILD)

.PHONY: all clean
