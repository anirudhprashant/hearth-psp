# Hearth native MP4 companion player (Sony official sceMp4 + sceMpegAvcResource pipeline)
TARGET = hearth_player
OBJS = player.o mp4_imports.o

CFLAGS = -O2 -G0 -Wall -Wno-unused-parameter -Wno-stringop-truncation -Wno-format-truncation
ASFLAGS = $(CFLAGS)

LIBS = -lintrafont -lm -lpspgu -lpsppower -lpspaudio -lpspsystemctrl_user -lpspkubridge

BUILD_PRX = 1
PSP_FW_VERSION = 660

EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = Hearth Player

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak

.PHONY: test
test:
	mkdir -p test-build
	$(MAKE) clean
	$(MAKE) CFLAGS="$(CFLAGS) -DPLAYER_TEST"
	cp -f EBOOT.PBP test-build/EBOOT.PBP
	$(MAKE) clean
	$(MAKE)
