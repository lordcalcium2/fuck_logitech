CC_HOST    ?= gcc
CC_WIN     ?= x86_64-w64-mingw32-gcc
WINDRES    ?= x86_64-w64-mingw32-windres

CFLAGS_COMMON = -std=c11 -Wall -Wextra -Werror -O2
CFLAGS_WIN    = -std=c11 -Wall -Wextra -Werror -Os -ffunction-sections -fdata-sections -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0601 -municode -mwindows -s
LDFLAGS_WIN   = -municode -mwindows -s -static-libgcc -Wl,--gc-sections -lcomctl32 -lhid -lsetupapi -lshell32 -ladvapi32 -lgdi32 -luser32 -lole32

CORE_SRCS  = src/onboard.c src/hidpp.c src/backup_ini.c
WIN_SRCS   = $(CORE_SRCS) src/hid_win.c src/main_win.c
BUILD_DIR  = build

.PHONY: all win test clean

all: test win

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/resource.o: src/resource.rc src/resource.h src/app.manifest | $(BUILD_DIR)
	$(WINDRES) -I src src/resource.rc -O coff -o $@

win: $(BUILD_DIR)/g502dpi.exe

$(BUILD_DIR)/g502dpi.exe: $(WIN_SRCS) src/onboard.h src/hidpp.h src/backup_ini.h src/hid_win.h src/resource.h $(BUILD_DIR)/resource.o | $(BUILD_DIR)
	$(CC_WIN) $(CFLAGS_WIN) $(WIN_SRCS) $(BUILD_DIR)/resource.o -o $@ $(LDFLAGS_WIN)
	@ls -lh $@

test: $(BUILD_DIR)/test_g502
	./$(BUILD_DIR)/test_g502

$(BUILD_DIR)/test_g502: $(CORE_SRCS) tests/test_g502.c src/onboard.h src/hidpp.h src/backup_ini.h | $(BUILD_DIR)
	$(CC_HOST) $(CFLAGS_COMMON) -fsanitize=address,undefined -g $(CORE_SRCS) tests/test_g502.c -o $@

clean:
	rm -rf $(BUILD_DIR)
