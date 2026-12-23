# Ludport Codes for PSP: move/recover a player with codes (saved data screens). Requires the secure library:
#   cd .. && sh third_party/fetch.sh && make -f Makefile.secure PSP=1 && make -C psp SECURE=1
#   cd psp/codes && make        -> EBOOT.PBP ("Ludport Codes")
# Copy EBOOT.PBP and ludport.cfg to ms0:/PSP/GAME/LUDCODES/ (or memstick/PSP/GAME/LUDCODES/ in PPSSPP).
TARGET = ludportcodes
LIB = ../..
OBJS = main.o $(LIB)/ludport_client.o $(LIB)/ludport_values.o $(LIB)/ludport_json.o $(LIB)/ludport_psp.o
INCDIR = $(LIB)
CFLAGS = -O2 -G0 -Wall -Wextra -Werror -std=c99 -DLUDPORT_SECURE
# pspnet, pspnet_apctl, pspnet_inet, pspnet_resolver and psputility are linked by build.mak and psp-gcc;
# listing them here too puts their import stubs out of order and the EBOOT fails to load its network functions.
LIBS = $(LIB)/build-psp/libludport_secure.a -lpsprtc -lpspwlan -lpspgu
# make EMULATOR_TEST=1 links the test-only library that also connects in PPSSPP (build it with
# make -f Makefile.secure PSP=1 EMULATOR_TEST=1). Its screen says TEST BUILD; never give that EBOOT to players.
ifeq ($(EMULATOR_TEST),1)
CFLAGS += -DLUDPORT_EMULATOR_TEST_BUILD
LIBS := $(LIB)/build-psp-emulator-test/libludport_secure.a -lpsprtc -lpspwlan -lpspgu
endif
EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = Ludport Codes
PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
