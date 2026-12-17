.RECIPEPREFIX = >
CC     ?= gcc
CFLAGS ?= -O2
CFLAGS += -Wall -Wextra -std=gnu99
ifeq ($(shell uname -m),aarch64)
CFLAGS += -mcpu=cortex-a53
endif
FF  ?= third/ffmpeg-arm64
SRC  = main.c stitch.c still.c watch.c play.c level.c volkeys.c linemix.c send.c qr.c hud.c gl.c log.c
FFLIBS = $(FF)/lib/libavformat.a $(FF)/lib/libavcodec.a $(FF)/lib/libswresample.a $(FF)/lib/libswscale.a $(FF)/lib/libavutil.a

stitch: $(SRC) $(wildcard *.h)
> $(CC) $(CFLAGS) $(shell sdl2-config --cflags) -I$(FF)/include -o $@ $(SRC) $(FFLIBS) $(shell sdl2-config --libs) -ldl -lpthread -lm

# the Brick Pro's own system: copy the Apps folder onto the SD card
trimui: stitch
> rm -rf dist && mkdir -p dist/Apps/STITCH/output
> cp -r stitch README.txt licenses trimui/launch.sh trimui/config.json trimui/icon.png trimui/controls.cfg dist/Apps/STITCH/
> cp trimui/output-readme.txt dist/Apps/STITCH/output/README.txt
> chmod +x dist/Apps/STITCH/stitch dist/Apps/STITCH/launch.sh

# the joining on its own, from the command line (for the tests)
stitchtest: test/stitchtest.c stitch.c level.c stitch.h level.h
> $(CC) $(CFLAGS) -I$(FF)/include -o $@ test/stitchtest.c stitch.c level.c $(FFLIBS) -lpthread -lm

# the SEND page on its own (test/send-test.py uses it)
sendtest: test/sendtest.c send.c qr.c send.h qr.h
> $(CC) $(CFLAGS) -o $@ test/sendtest.c send.c qr.c -lpthread

# plays a video without a screen and says how well it kept up
watchtest: test/watchtest.c watch.c still.c watch.h still.h pic.h
> $(CC) $(CFLAGS) -I$(FF)/include -o $@ test/watchtest.c watch.c still.c $(FFLIBS) -lpthread -lm

clean:
> rm -rf stitch dist stitchtest sendtest watchtest

.PHONY: trimui clean
