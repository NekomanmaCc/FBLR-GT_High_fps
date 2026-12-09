# Cross-compile the mod (32-bit, like Main.exe).
#   Linux/WSL: sudo apt install gcc-mingw-w64-i686 && make
#   MSYS2 (mingw32 shell): pacman -S mingw-w64-i686-gcc && make CC=gcc
CC       = i686-w64-mingw32-gcc
CFLAGS  ?= -O2 -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type -Wno-array-bounds
LDFLAGS  = -s -shared -static-libgcc -Wl,--kill-at
LIBS     = -luser32 -lm
OUT      = build

all: $(OUT)/dinput8.dll

$(OUT)/dinput8.dll: src/fblr_high_fps.c src/fblr_resolve.h src/fblr_sigs.h | $(OUT)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ src/fblr_high_fps.c $(LIBS)

# native (Linux) test of the signature resolver against a Main.exe you own
test: $(OUT)/test_resolve
$(OUT)/test_resolve: tools/test_resolve.c src/fblr_resolve.h src/fblr_sigs.h | $(OUT)
	gcc -O2 -Wall -o $@ tools/test_resolve.c

dist: $(OUT)/dinput8.dll
	rm -rf $(OUT)/dist && mkdir -p $(OUT)/dist
	cp $(OUT)/dinput8.dll dist/FBLR-GT_High_fps.ini dist/README_en.txt dist/README_ja.txt $(OUT)/dist/
	cp LICENSE $(OUT)/dist/LICENSE.txt

$(OUT):
	mkdir -p $(OUT)

clean:
	rm -rf $(OUT)

.PHONY: all test dist clean
