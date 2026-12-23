# Dot Tag for PSP. Requires the pspdev toolchain (https://pspdev.github.io): make
# Output: EBOOT.PBP. Copy it with ludport.cfg to ms0:/PSP/GAME/DOTTAG/ on the PSP, or open it in PPSSPP.
# This sample compiles the library's sources in directly. With the library installed (make -f Makefile.psp install
# in the parent folder) a game needs only OBJS = main.o and LIBS = -lludport -lpspwlan.
TARGET = dottag
OBJS = main.o ../ludport_session.o ../ludport_client.o ../ludport_values.o ../ludport_psp.o
INCDIR = ..
CFLAGS = -O2 -G0 -Wall -Wextra -Werror -std=c99
# pspnet, pspnet_apctl, pspnet_inet, pspnet_resolver and psputility are linked by build.mak and psp-gcc;
# listing them here too puts their import stubs out of order and the EBOOT fails to load its network functions.
LIBS = -lpspwlan
# make SECURE=1 adds the secure connection (connection=secure in ludport.cfg). Build the library first:
#   cd .. && sh third_party/fetch.sh && make -f Makefile.secure PSP=1
# make SECURE=1 EMULATOR_TEST=1 links the test-only library that also connects in PPSSPP (build it with
# make -f Makefile.secure PSP=1 EMULATOR_TEST=1). Its screen says TEST BUILD; never give that EBOOT to players.
ifeq ($(SECURE),1)
CFLAGS += -DLUDPORT_SECURE
OBJS += ../ludport_json.o # what the saves are written in
SECURE_LIB := ../build-psp/libludport_secure.a
ifeq ($(EMULATOR_TEST),1)
CFLAGS += -DLUDPORT_EMULATOR_TEST_BUILD
SECURE_LIB := ../build-psp-emulator-test/libludport_secure.a
endif
LIBS := $(SECURE_LIB) -lpsprtc $(LIBS)
endif
EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = Dot Tag (Ludport)
PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
