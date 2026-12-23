# Ludport Secure Test for PSP: hardware measurements for the secure connection (see main.c and SECURE.md).
# Build the library first: cd ../.. && sh third_party/fetch.sh && make -f Makefile.secure PSP=1
# Then: make   (EBOOT.PBP)
TARGET = securetest
LIB = ../..
SECURE_BUILD = $(LIB)/build-psp
# EMULATOR_TEST=1: link the test-only library that also connects in PPSSPP (never for players; see SECURE.md).
ifeq ($(EMULATOR_TEST),1)
SECURE_BUILD = $(LIB)/build-psp-emulator-test
endif
OBJS = main.o $(LIB)/ludport_client.o $(LIB)/ludport_values.o $(LIB)/ludport_json.o $(LIB)/ludport_psp.o \
  $(SECURE_BUILD)/bench-bench.o $(SECURE_BUILD)/bench-bench_certs.o $(SECURE_BUILD)/entropy_record.o
INCDIR = $(LIB) $(LIB)/secure $(LIB)/third_party/mbedtls/include $(LIB)/third_party/mbedtls/tf-psa-crypto/include \
  $(LIB)/third_party/mbedtls/tf-psa-crypto/drivers/builtin/include
CFLAGS = -O2 -G0 -Wall -Wextra -Werror -std=c99 -DMBEDTLS_CONFIG_FILE='"ludport_mbedtls_config.h"' \
  -DTF_PSA_CRYPTO_CONFIG_FILE='"ludport_crypto_config.h"'
# As in Dot Tag: never list pspnet, pspnet_inet, pspnet_apctl, pspnet_resolver or psputility here.
LIBS = $(SECURE_BUILD)/libludport_secure.a -lpsprtc -lpsppower -lpspwlan
EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = Ludport Secure Test
PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
