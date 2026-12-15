# The MPC 600 S. Run from the repository root:
#   make -f os/Makefile           bin/mpc-os and bin/mpc-os.zip
#   make -f os/Makefile test      host tests
#   make -f os/Makefile desktop   build, then copy the zip to the Desktop folder
BUILD = build/os
BIN = bin
WARN = -Wall -Wextra -std=c11
FLAGS = -D_DEFAULT_SOURCE $(WARN) -I os -I os/stems
ZIGDEV = zig cc -target aarch64-linux-musl
ZIGHOST = zig cc
ifeq ($(shell uname -s),Darwin)
# panel.c uses Linux device headers even when only the input decoder is exercised.
ZIGLIB := $(shell zig env | sed -n 's/.*lib_dir[^/]*\(\/[^"]*\)".*/\1/p')
ZIGHOST += -include tools/macos-host/ktypes.h -idirafter tools/macos-host -idirafter $(ZIGLIB)/libc/include/any-linux-any -idirafter $(ZIGLIB)/libc/include/aarch64-linux-any
HOST_HDR = $(wildcard tools/macos-host/*.h)
endif

PANEL = os/panel.c os/files.c
# The ASR-10's effect programs and tables are Ensoniq's and are not in the public repository. With
# os/asr_gen.inc and the files that go with it in os/, they are built in (HAVE_ASR); without, the
# Effects pages have our own effects only. See os/asr.c.
ifneq ($(wildcard os/asr_gen.inc),)
ASR_SRC = os/asr_hall.c $(sort $(wildcard os/asr_r[0-9][0-9].c))
FLAGS += -DHAVE_ASR
endif
COMMON = os/esp.c os/asr.c $(ASR_SRC) os/engine.c os/reader.c os/wav.c os/snd.c os/os.c os/navigation.c os/lcd.c os/seq.c os/seq_snapshot.c os/seq_screen.c os/s600.c os/record.c os/recorder.c os/zones.c os/undo.c os/eq.c os/midi.c os/stems/umx.c os/onset.c os/fx.c os/fxpage.c os/rack.c os/mute.c os/help.c os/master.c os/song.c os/step.c os/warp.c os/prefs.c os/disk.c os/export.c os/arpedit.c os/multi.c os/seqimport.c os/mpcsave.c os/xl.c os/xpm.c
OS_HDR = $(wildcard os/*.h) $(wildcard os/*.inc) $(wildcard os/stems/*.h)
DEV_SRC = $(COMMON) os/alsa_out.c os/power_key.c os/midi_out.c os/usbmode_hw.c os/main.c $(PANEL)
TEST_SRC = $(COMMON) os/test.c $(PANEL)

# Where `make desktop` copies the zip: set DESKTOP in os/local.mk (not in git), or on the command line.
-include os/local.mk
DESKTOP ?= $(BUILD)/desktop

.PHONY: all test desktop

all: $(BIN)/mpc-os.zip

$(BIN)/mpc-os: $(DEV_SRC) $(OS_HDR)
	mkdir -p $(BIN)
	$(ZIGDEV) -static -O2 -s $(FLAGS) -o $@ $(DEV_SRC) -lm -lpthread

$(BIN)/mpc-os.zip: $(BIN)/mpc-os tools/make_autorun.py
	python3 tools/make_autorun.py mpc-os $< $(BUILD)/pkg
	cp $(BUILD)/pkg/mpc-os.zip $@

$(BUILD)/os-test: $(TEST_SRC) $(OS_HDR) $(HOST_HDR)
	mkdir -p $(BUILD)
	$(ZIGHOST) -g -O1 $(FLAGS) -o $@ $(TEST_SRC) -lm

test: $(BUILD)/os-test
	./$(BUILD)/os-test $(SHOT_DIR)

$(BIN)/ctl-dump: os/probe/ctl_dump.c
	mkdir -p $(BIN)
	$(ZIGDEV) -static -O2 -s $(WARN) -D_DEFAULT_SOURCE -o $@ $<

$(BIN)/mpc-probe.zip: $(BIN)/ctl-dump os/probe/mpc-probe tools/make_autorun.py
	python3 tools/make_autorun.py mpc-probe os/probe/mpc-probe $(BUILD)/probe $(BIN)/ctl-dump
	cp $(BUILD)/probe/mpc-probe.zip $@

# The sample-rate probe: what the card accepts besides 44.1 kHz. mpc-rateprobe plays silence only;
# mpc-rateloop also plays a test signal for a line-out to line-in cable.
$(BIN)/rate-probe: os/probe/rate_probe.c os/probe/pcm.h
	mkdir -p $(BIN)
	$(ZIGDEV) -static -O2 -s $(WARN) -D_DEFAULT_SOURCE -o $@ $< -lm

$(BIN)/mpc-rateprobe.zip: $(BIN)/rate-probe os/probe/mpc-rateprobe tools/make_autorun.py
	python3 tools/make_autorun.py mpc-rateprobe os/probe/mpc-rateprobe $(BUILD)/rateprobe $(BIN)/rate-probe
	cp $(BUILD)/rateprobe/mpc-rateprobe.zip $@

$(BIN)/mpc-rateloop.zip: $(BIN)/rate-probe os/probe/mpc-rateprobe tools/make_autorun.py
	python3 tools/make_autorun.py mpc-rateloop os/probe/mpc-rateprobe $(BUILD)/rateloop $(BIN)/rate-probe
	cp $(BUILD)/rateloop/mpc-rateloop.zip $@

# The level probe: a tone out, the level coming back and the knobs' reported positions, on the display.
$(BIN)/level-probe: os/probe/level_probe.c os/probe/pcm.h os/panel.c os/lcd.c $(OS_HDR)
	mkdir -p $(BIN)
	$(ZIGDEV) -static -O2 -s $(FLAGS) -o $@ os/probe/level_probe.c os/panel.c os/lcd.c -lm -lpthread

$(BIN)/mpc-levels.zip: $(BIN)/level-probe os/probe/mpc-levels tools/make_autorun.py
	python3 tools/make_autorun.py mpc-levels os/probe/mpc-levels $(BUILD)/levels $(BIN)/level-probe
	cp $(BUILD)/levels/mpc-levels.zip $@

# The USB individual-outs test: an 18-channel USB audio gadget playing a tone on each channel.
$(BIN)/mpc-usbouts: os/probe/usbaudio_test.c
	mkdir -p $(BIN)
	$(ZIGDEV) -static -O2 -s $(WARN) -D_DEFAULT_SOURCE -o $@ $< -lm

$(BIN)/mpc-usbouts.zip: $(BIN)/mpc-usbouts tools/make_autorun.py
	python3 tools/make_autorun.py mpc-usbouts $< $(BUILD)/usbouts
	cp $(BUILD)/usbouts/mpc-usbouts.zip $@

desktop: $(BIN)/mpc-os.zip
	mkdir -p "$(DESKTOP)"
	cp $(BIN)/mpc-os.zip "$(DESKTOP)/mpc-os.zip"

.PHONY: test-ui
test-ui: $(BUILD)/os-test
	mkdir -p $(BUILD)/ui $(BUILD)/ui-xl
	./$(BUILD)/os-test $(BUILD)/ui
	MPC_TEST_LAYOUT=1 ./$(BUILD)/os-test $(BUILD)/ui-xl
	python3 tools/check_ui.py $(BUILD)/ui
