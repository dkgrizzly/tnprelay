PREFIX  ?= /usr/local
DESTDIR ?=
BINDIR  ?= $(PREFIX)/bin
SBINDIR ?= $(PREFIX)/sbin
SYSCONFDIR ?= /etc/panologic
XORG_MODDIR ?= $(PREFIX)/lib/xorg/modules

CC      ?= cc
AR      ?= ar
CFLAGS  ?= -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE \
           -Wall -Wextra -Werror -O2 -g -Iinclude
LDFLAGS ?=
LDLIBS  ?=

XSERVER_DIR := third_party/xserver
XORG_CFLAGS := -std=gnu11 -pthread -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
               -O2 -g -fPIC \
               -Iinclude \
               -Isrc/xpano/xorg_compat \
               -isystem $(XSERVER_DIR)/include \
               -isystem $(XSERVER_DIR)/hw/xfree86/common \
               -isystem $(XSERVER_DIR)/hw/xfree86/os-support \
               -isystem $(XSERVER_DIR)/hw/xfree86/os-support/bus \
               -isystem $(XSERVER_DIR)/hw/xfree86/ramdac \
               -isystem $(XSERVER_DIR)/hw/xfree86/parser \
               -isystem $(XSERVER_DIR)/hw/xfree86/ddc \
               -isystem $(XSERVER_DIR)/hw/xfree86/i2c \
               -isystem $(XSERVER_DIR)/hw/xfree86/modes \
               -isystem $(XSERVER_DIR)/fb \
               -isystem $(XSERVER_DIR)/mi \
               -isystem $(XSERVER_DIR)/miext/damage \
               -isystem $(XSERVER_DIR)/miext/shadow \
               -isystem $(XSERVER_DIR)/present \
               -isystem $(XSERVER_DIR)/composite \
               -isystem $(XSERVER_DIR)/xfixes \
               -isystem $(XSERVER_DIR)/render \
               -isystem $(XSERVER_DIR)/randr \
               -isystem $(XSERVER_DIR)/Xext \
               -isystem $(XSERVER_DIR)/Xi \
               $(shell pkg-config --cflags pixman-1 xproto 2>/dev/null)

BUILD   := build
OBJDIR  := $(BUILD)/obj

LIBTNP_SRCS := \
	src/libtnp/codec.c \
	src/libtnp/session.c \
	src/libtnp/discover.c \
	src/libtnp/led.c \
	src/libtnp/edid.c \
	src/libtnp/video.c \
	src/libtnp/usb.c \
	src/libtnp/audio.c

PANOD_SRCS := \
	src/panod/main.c \
	src/panod/log.c \
	src/panod/config.c \
	src/panod/devices.c \
	src/panod/argv.c \
	src/panod/discover.c \
	src/panod/supervisor.c

HAVE_PIPEWIRE := $(shell pkg-config --exists libpipewire-0.3 && echo 1 || echo 0)
PW_CFLAGS     := $(if $(filter 1,$(HAVE_PIPEWIRE)),$(shell pkg-config --cflags libpipewire-0.3),)
PW_LIBS       := $(if $(filter 1,$(HAVE_PIPEWIRE)),$(shell pkg-config --libs libpipewire-0.3) -lm,)

HAVE_ZLIB    := $(shell pkg-config --exists zlib && echo 1 || echo 0)
HAVE_LIBPNG  := $(shell pkg-config --exists libpng && echo 1 || echo 0)
HAVE_LIBJPEG := $(shell pkg-config --exists libjpeg && echo 1 || echo 0)
HAVE_OPENSSL := $(shell pkg-config --exists openssl && echo 1 || echo 0)
HAVE_FREERDP3 := $(shell pkg-config --exists freerdp3 freerdp-client3 winpr3 && echo 1 || echo 0)
HAVE_SPICE    := $(shell pkg-config --exists spice-client-glib-2.0 && echo 1 || echo 0)
HAVE_USBREDIR := $(shell pkg-config --exists libusbredirparser-0.5 && echo 1 || echo 0)
HAVE_X11      := $(shell pkg-config --exists x11 && echo 1 || echo 0)

SPICE_CFLAGS := \
	$(if $(filter 1,$(HAVE_SPICE)),$(shell pkg-config --cflags spice-client-glib-2.0),) \
	$(if $(filter 1,$(HAVE_USBREDIR)),-DHAVE_USBREDIR $(shell pkg-config --cflags libusbredirparser-0.5),) \
	$(if $(filter 1,$(HAVE_OPENSSL)),-DHAVE_OPENSSL $(shell pkg-config --cflags openssl),)
SPICE_LIBS := \
	$(if $(filter 1,$(HAVE_SPICE)),$(shell pkg-config --libs spice-client-glib-2.0),) \
	$(if $(filter 1,$(HAVE_USBREDIR)),$(shell pkg-config --libs libusbredirparser-0.5),) \
	$(if $(filter 1,$(HAVE_OPENSSL)),$(shell pkg-config --libs openssl),)

X11_CFLAGS := $(if $(filter 1,$(HAVE_X11)),$(shell pkg-config --cflags x11),)
X11_LIBS   := $(if $(filter 1,$(HAVE_X11)),$(shell pkg-config --libs x11),)

LOGIN_IMG_CFLAGS := \
	$(if $(filter 1,$(HAVE_LIBPNG)),-DHAVE_LIBPNG $(shell pkg-config --cflags libpng),) \
	$(if $(filter 1,$(HAVE_LIBJPEG)),-DHAVE_LIBJPEG $(shell pkg-config --cflags libjpeg),)
LOGIN_IMG_LIBS := \
	$(if $(filter 1,$(HAVE_LIBPNG)),$(shell pkg-config --libs libpng),) \
	$(if $(filter 1,$(HAVE_LIBJPEG)),$(shell pkg-config --libs libjpeg),)

FREERDP_CFLAGS := $(if $(filter 1,$(HAVE_FREERDP3)),$(shell pkg-config --cflags freerdp3 freerdp-client3 winpr3),)
FREERDP_LIBS   := $(if $(filter 1,$(HAVE_FREERDP3)),$(shell pkg-config --libs freerdp3 freerdp-client3 winpr3),)

VNC_CFLAGS := \
	$(if $(filter 1,$(HAVE_ZLIB)),-DHAVE_ZLIB $(shell pkg-config --cflags zlib),) \
	$(if $(filter 1,$(HAVE_LIBJPEG)),-DHAVE_LIBJPEG $(shell pkg-config --cflags libjpeg),) \
	$(if $(filter 1,$(HAVE_OPENSSL)),-DHAVE_OPENSSL $(shell pkg-config --cflags openssl),)
VNC_LIBS := \
	$(if $(filter 1,$(HAVE_ZLIB)),$(shell pkg-config --libs zlib),) \
	$(if $(filter 1,$(HAVE_LIBJPEG)),$(shell pkg-config --libs libjpeg),) \
	$(if $(filter 1,$(HAVE_OPENSSL)),$(shell pkg-config --libs openssl),)

PANOTEST_SRCS := src/panotest/main.c
PANOSIM_SRCS  := src/panosim/main.c
XPANO_SRCS    := src/xpano/main.c
PANOAUDIO_OBJ := $(OBJDIR)/src/panoaudio/main.o

PANOVNC_LIB_SRCS := \
	src/panovnc/des.c \
	src/panovnc/keymap.c \
	src/panovnc/rfb_io.c \
	src/panovnc/rfb_decode.c
PANOVNC_MAIN_OBJ := $(OBJDIR)/src/panovnc/main.o
PANOVNC_LIB_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(PANOVNC_LIB_SRCS))

PANORDP_LIB_SRCS := \
	src/panordp/keymap.c \
	src/panordp/util.c \
	src/panordp/audio.c
UI_GFX_OBJ       := $(OBJDIR)/src/common/ui_gfx.o
LOGIN_UI_OBJ     := $(OBJDIR)/src/common/login_ui.o
PANORDP_MAIN_OBJ := $(OBJDIR)/src/panordp/main.o

PANOCHOOSER_SRCS := \
	src/panochooser/main.c \
	src/panochooser/config.c \
	src/panochooser/chooser_ui.c
PANOCHOOSER_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(PANOCHOOSER_SRCS))
PANOSAVER_OBJ    := $(OBJDIR)/src/panosaver/main.o

LDM_GREETER_SRCS := \
	src/lightdm-greeter/main.c \
	src/lightdm-greeter/ldm_proto.c \
	src/lightdm-greeter/sessions.c
LDM_GREETER_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(LDM_GREETER_SRCS))
PANORDP_LIB_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(PANORDP_LIB_SRCS))

PANOSPICE_UTIL_OBJ := $(OBJDIR)/src/panospice/spice_util.o
PANOSPICE_CHAN_OBJ := $(OBJDIR)/src/panospice/spice_usb_chan.o
PANOSPICE_BRDG_OBJ := $(OBJDIR)/src/panospice/usb_bridge.o
PANOSPICE_MAIN_OBJ := $(OBJDIR)/src/panospice/main.o

LIBTNP_OBJS   := $(patsubst %.c,$(OBJDIR)/%.o,$(LIBTNP_SRCS))
PANOD_OBJS    := $(patsubst %.c,$(OBJDIR)/%.o,$(PANOD_SRCS))
PANOTEST_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(PANOTEST_SRCS))
PANOSIM_OBJS  := $(patsubst %.c,$(OBJDIR)/%.o,$(PANOSIM_SRCS))
XPANO_OBJS    := $(patsubst %.c,$(OBJDIR)/%.o,$(XPANO_SRCS))
PANO_DRV_OBJ       := $(OBJDIR)/src/xpano/pano_drv.o
PANO_INPUT_DRV_OBJ := $(OBJDIR)/src/xpano/pano_input_drv.o

TEST_CODEC_OBJ  := $(OBJDIR)/tests/test_codec.o
TEST_CONFIG_OBJ := $(OBJDIR)/tests/test_config.o
TEST_VDC_OBJ    := $(OBJDIR)/tests/test_vdc.o
TEST_USB_OBJ    := $(OBJDIR)/tests/test_usb.o
TEST_AUDIO_OBJ  := $(OBJDIR)/tests/test_audio.o
TEST_VNC_OBJ     := $(OBJDIR)/tests/test_vnc.o
TEST_RDP_OBJ     := $(OBJDIR)/tests/test_rdp.o
TEST_SPICE_OBJ   := $(OBJDIR)/tests/test_spice.o
TEST_CHOOSER_OBJ := $(OBJDIR)/tests/test_chooser.o
TEST_GREETER_OBJ := $(OBJDIR)/tests/test_greeter.o
PANOD_LIB_OBJS   := $(filter-out $(OBJDIR)/src/panod/main.o,$(PANOD_OBJS))

LIBTNP          := $(BUILD)/libtnp.a
PANOD           := $(BUILD)/panod
PANOTEST        := $(BUILD)/panotest
PANOSIM         := $(BUILD)/panosim
XPANO           := $(BUILD)/Xpano
PANO_AUDIO      := $(BUILD)/pano-audio
PANOVNC         := $(BUILD)/panovnc
PANORDP         := $(BUILD)/panordp
PANOSPICE       := $(BUILD)/panospice
PANOCHOOSER     := $(BUILD)/panochooser
PANOSAVER       := $(BUILD)/panosaver
LIGHTDM_GREETER := $(BUILD)/lightdm-pano-greeter
PANO_DRV        := $(BUILD)/xorg/drivers/pano_drv.so
PANO_INPUT_DRV  := $(BUILD)/xorg/input/panoinput_drv.so
TEST_CODEC      := $(BUILD)/test_codec
TEST_CONFIG     := $(BUILD)/test_config
TEST_VDC        := $(BUILD)/test_vdc
TEST_USB        := $(BUILD)/test_usb
TEST_AUDIO      := $(BUILD)/test_audio
TEST_VNC        := $(BUILD)/test_vnc
TEST_RDP        := $(BUILD)/test_rdp
TEST_SPICE      := $(BUILD)/test_spice
TEST_CHOOSER    := $(BUILD)/test_chooser
TEST_GREETER    := $(BUILD)/test_greeter

.PHONY: all test install clean

all: $(LIBTNP) $(PANOD) $(PANOTEST) $(PANOSIM) $(XPANO) $(PANOVNC) $(PANOCHOOSER) $(PANO_DRV) $(PANO_INPUT_DRV) $(if $(filter 1,$(HAVE_PIPEWIRE)),$(PANO_AUDIO),) $(if $(filter 1,$(HAVE_FREERDP3)),$(PANORDP),) $(if $(filter 1,$(HAVE_SPICE)),$(PANOSPICE),) $(if $(filter 1,$(HAVE_X11)),$(PANOSAVER) $(LIGHTDM_GREETER),)

$(LIBTNP): $(LIBTNP_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(OBJDIR)/src/libtnp/%.o: src/libtnp/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -fPIC -MMD -MP -c -o $@ $<

$(PANO_DRV_OBJ): src/xpano/pano_drv.c
	@mkdir -p $(dir $@)
	$(CC) $(XORG_CFLAGS) -MMD -MP -c -o $@ $<

$(PANO_DRV): $(PANO_DRV_OBJ) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) -shared -fPIC -pthread -o $@ $(PANO_DRV_OBJ) $(LIBTNP)

$(PANO_INPUT_DRV_OBJ): src/xpano/pano_input_drv.c
	@mkdir -p $(dir $@)
	$(CC) $(XORG_CFLAGS) -MMD -MP -c -o $@ $<

$(PANO_INPUT_DRV): $(PANO_INPUT_DRV_OBJ)
	@mkdir -p $(dir $@)
	$(CC) -shared -fPIC -o $@ $(PANO_INPUT_DRV_OBJ)

$(XPANO): $(XPANO_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(XPANO_OBJS) $(LDLIBS)

$(PANOD): $(PANOD_OBJS) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(PANOD_OBJS) $(LIBTNP) $(LDLIBS)

$(PANOTEST): $(PANOTEST_OBJS) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(PANOTEST_OBJS) $(LIBTNP) $(LDLIBS)

$(PANOSIM): $(PANOSIM_OBJS) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(PANOSIM_OBJS) $(LIBTNP) $(LDLIBS)

$(TEST_CODEC): $(TEST_CODEC_OBJ) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TEST_CODEC_OBJ) $(LIBTNP) $(LDLIBS)

$(TEST_CONFIG): $(TEST_CONFIG_OBJ) $(PANOD_LIB_OBJS) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TEST_CONFIG_OBJ) $(PANOD_LIB_OBJS) $(LIBTNP) $(LDLIBS)

$(TEST_VDC): $(TEST_VDC_OBJ) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TEST_VDC_OBJ) $(LIBTNP) $(LDLIBS)

$(PANOAUDIO_OBJ): src/panoaudio/main.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(PW_CFLAGS) -MMD -MP -c -o $@ $<

$(PANO_AUDIO): $(PANOAUDIO_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(PANOAUDIO_OBJ) $(PW_LIBS)

$(TEST_USB): $(TEST_USB_OBJ) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TEST_USB_OBJ) $(LIBTNP) $(LDLIBS)

$(TEST_AUDIO): $(TEST_AUDIO_OBJ) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TEST_AUDIO_OBJ) $(LIBTNP) $(LDLIBS) -lm

$(UI_GFX_OBJ): src/common/ui_gfx.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LOGIN_IMG_CFLAGS) -MMD -MP -c -o $@ $<

$(LOGIN_UI_OBJ): src/common/login_ui.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(OBJDIR)/src/panovnc/%.o: src/panovnc/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(VNC_CFLAGS) -MMD -MP -c -o $@ $<

$(PANOVNC): $(PANOVNC_MAIN_OBJ) $(PANOVNC_LIB_OBJS) $(LOGIN_UI_OBJ) $(UI_GFX_OBJ) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(PANOVNC_MAIN_OBJ) $(PANOVNC_LIB_OBJS) $(LOGIN_UI_OBJ) $(UI_GFX_OBJ) $(LIBTNP) $(LDLIBS) $(VNC_LIBS) $(LOGIN_IMG_LIBS) -lm

$(TEST_VNC_OBJ): tests/test_vnc.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(VNC_CFLAGS) -MMD -MP -c -o $@ $<

$(TEST_VNC): $(TEST_VNC_OBJ) $(PANOVNC_LIB_OBJS) $(LOGIN_UI_OBJ) $(UI_GFX_OBJ) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TEST_VNC_OBJ) $(PANOVNC_LIB_OBJS) $(LOGIN_UI_OBJ) $(UI_GFX_OBJ) $(LIBTNP) $(LDLIBS) $(VNC_LIBS) $(LOGIN_IMG_LIBS) -lm

$(PANORDP_MAIN_OBJ): src/panordp/main.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -pthread -Wno-deprecated-declarations $(FREERDP_CFLAGS) -MMD -MP -c -o $@ $<

$(PANORDP): $(PANORDP_MAIN_OBJ) $(PANORDP_LIB_OBJS) $(LOGIN_UI_OBJ) $(UI_GFX_OBJ) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -pthread $(LDFLAGS) -o $@ $(PANORDP_MAIN_OBJ) $(PANORDP_LIB_OBJS) $(LOGIN_UI_OBJ) $(UI_GFX_OBJ) $(LIBTNP) $(LDLIBS) $(FREERDP_LIBS) $(LOGIN_IMG_LIBS) -lm

$(TEST_RDP_OBJ): tests/test_rdp.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(TEST_RDP): $(TEST_RDP_OBJ) $(PANORDP_LIB_OBJS) $(LOGIN_UI_OBJ) $(UI_GFX_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TEST_RDP_OBJ) $(PANORDP_LIB_OBJS) $(LOGIN_UI_OBJ) $(UI_GFX_OBJ) $(LDLIBS) $(LOGIN_IMG_LIBS) -lm

$(PANOSPICE_UTIL_OBJ): src/panospice/spice_util.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(PANOSPICE_CHAN_OBJ): src/panospice/spice_usb_chan.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(SPICE_CFLAGS) -MMD -MP -c -o $@ $<

$(PANOSPICE_BRDG_OBJ): src/panospice/usb_bridge.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(SPICE_CFLAGS) -MMD -MP -c -o $@ $<

$(PANOSPICE_MAIN_OBJ): src/panospice/main.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Wno-deprecated-declarations $(SPICE_CFLAGS) -MMD -MP -c -o $@ $<

$(PANOSPICE): $(PANOSPICE_MAIN_OBJ) $(PANOSPICE_UTIL_OBJ) $(PANOSPICE_CHAN_OBJ) $(PANOSPICE_BRDG_OBJ) $(PANORDP_LIB_OBJS) $(LOGIN_UI_OBJ) $(UI_GFX_OBJ) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(PANOSPICE_MAIN_OBJ) $(PANOSPICE_UTIL_OBJ) $(PANOSPICE_CHAN_OBJ) $(PANOSPICE_BRDG_OBJ) $(PANORDP_LIB_OBJS) $(LOGIN_UI_OBJ) $(UI_GFX_OBJ) $(LIBTNP) $(LDLIBS) $(SPICE_LIBS) $(LOGIN_IMG_LIBS) -lm

$(TEST_SPICE_OBJ): tests/test_spice.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(SPICE_CFLAGS) -MMD -MP -c -o $@ $<

$(TEST_SPICE): $(TEST_SPICE_OBJ) $(PANOSPICE_UTIL_OBJ) $(PANOSPICE_CHAN_OBJ) $(PANOSPICE_BRDG_OBJ) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TEST_SPICE_OBJ) $(PANOSPICE_UTIL_OBJ) $(PANOSPICE_CHAN_OBJ) $(PANOSPICE_BRDG_OBJ) $(LIBTNP) $(LDLIBS) $(SPICE_LIBS)

$(PANOCHOOSER): $(PANOCHOOSER_OBJS) $(OBJDIR)/src/panod/argv.o $(UI_GFX_OBJ) $(LIBTNP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(PANOCHOOSER_OBJS) $(OBJDIR)/src/panod/argv.o $(UI_GFX_OBJ) $(LIBTNP) $(LDLIBS) $(LOGIN_IMG_LIBS) -lm

$(TEST_CHOOSER): $(TEST_CHOOSER_OBJ) $(OBJDIR)/src/panochooser/config.o $(OBJDIR)/src/panochooser/chooser_ui.o $(OBJDIR)/src/panod/argv.o $(UI_GFX_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TEST_CHOOSER_OBJ) $(OBJDIR)/src/panochooser/config.o $(OBJDIR)/src/panochooser/chooser_ui.o $(OBJDIR)/src/panod/argv.o $(UI_GFX_OBJ) $(LDLIBS) $(LOGIN_IMG_LIBS) -lm

$(PANOSAVER_OBJ): src/panosaver/main.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(X11_CFLAGS) -MMD -MP -c -o $@ $<

$(PANOSAVER): $(PANOSAVER_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(PANOSAVER_OBJ) $(LDLIBS) $(X11_LIBS)

$(OBJDIR)/src/lightdm-greeter/main.o: src/lightdm-greeter/main.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(X11_CFLAGS) $(LOGIN_IMG_CFLAGS) -MMD -MP -c -o $@ $<

$(LIGHTDM_GREETER): $(LDM_GREETER_OBJS) $(LOGIN_UI_OBJ) $(UI_GFX_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(LDM_GREETER_OBJS) $(LOGIN_UI_OBJ) $(UI_GFX_OBJ) $(LDLIBS) $(X11_LIBS) $(LOGIN_IMG_LIBS) -lm

$(TEST_GREETER): $(TEST_GREETER_OBJ) $(OBJDIR)/src/lightdm-greeter/ldm_proto.o $(OBJDIR)/src/lightdm-greeter/sessions.o $(UI_GFX_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TEST_GREETER_OBJ) $(OBJDIR)/src/lightdm-greeter/ldm_proto.o $(OBJDIR)/src/lightdm-greeter/sessions.o $(UI_GFX_OBJ) $(LDLIBS) $(LOGIN_IMG_LIBS) -lm

$(OBJDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

-include $(shell find $(OBJDIR) -name '*.d' 2>/dev/null)

test: all $(TEST_CODEC) $(TEST_CONFIG) $(TEST_VDC) $(TEST_USB) $(TEST_AUDIO) $(TEST_VNC) $(TEST_RDP) $(TEST_SPICE) $(TEST_CHOOSER) $(TEST_GREETER)
	./$(TEST_CODEC)
	./$(TEST_CONFIG)
	./$(TEST_VDC)
	./$(TEST_USB)
	./$(TEST_AUDIO)
	./$(TEST_VNC)
	./$(TEST_RDP)
	./$(TEST_SPICE)
	./$(TEST_CHOOSER)
	./$(TEST_GREETER)
	./tests/run_integration.sh

install: all
	install -d $(DESTDIR)$(SBINDIR) $(DESTDIR)$(BINDIR) $(DESTDIR)$(SYSCONFDIR) $(DESTDIR)$(XORG_MODDIR)/drivers $(DESTDIR)$(XORG_MODDIR)/input
	install -m 0755 $(PANOD) $(DESTDIR)$(SBINDIR)/panod
	install -m 0755 $(PANOTEST) $(DESTDIR)$(BINDIR)/panotest
	install -m 0755 $(PANOSIM) $(DESTDIR)$(BINDIR)/panosim
	install -m 0755 $(XPANO) $(DESTDIR)$(BINDIR)/Xpano
	install -m 0755 $(PANOVNC) $(DESTDIR)$(BINDIR)/panovnc
	install -m 0755 $(PANOCHOOSER) $(DESTDIR)$(BINDIR)/panochooser
	$(if $(filter 1,$(HAVE_X11)),install -m 0755 $(PANOSAVER) $(DESTDIR)$(BINDIR)/panosaver,)
	$(if $(filter 1,$(HAVE_X11)),install -m 0755 $(LIGHTDM_GREETER) $(DESTDIR)$(BINDIR)/lightdm-pano-greeter,)
	$(if $(filter 1,$(HAVE_FREERDP3)),install -m 0755 $(PANORDP) $(DESTDIR)$(BINDIR)/panordp,)
	$(if $(filter 1,$(HAVE_SPICE)),install -m 0755 $(PANOSPICE) $(DESTDIR)$(BINDIR)/panospice,)
	$(if $(filter 1,$(HAVE_PIPEWIRE)),install -m 0755 $(PANO_AUDIO) $(DESTDIR)$(BINDIR)/pano-audio,)
	install -m 0755 $(PANO_DRV) $(DESTDIR)$(XORG_MODDIR)/drivers/pano_drv.so
	install -m 0755 $(PANO_INPUT_DRV) $(DESTDIR)$(XORG_MODDIR)/input/panoinput_drv.so
	install -m 0644 etc/discovery.conf.example $(DESTDIR)$(SYSCONFDIR)/discovery.conf.example
	install -m 0644 etc/devices.conf.example $(DESTDIR)$(SYSCONFDIR)/devices.conf.example
	install -m 0644 etc/chooser.conf.example $(DESTDIR)$(SYSCONFDIR)/chooser.conf.example
	install -m 0644 etc/saver.conf.example $(DESTDIR)$(SYSCONFDIR)/saver.conf.example
	install -m 0644 etc/lightdm-pano-greeter.conf.example $(DESTDIR)$(SYSCONFDIR)/lightdm-pano-greeter.conf.example

clean:
	rm -rf $(BUILD)
