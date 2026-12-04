# SiteSentry fork: host-side unit tests. Needs only gcc, make and openssl; no camera, no Docker.
#   make -C Custom/Services/SiteSentry/test        build and run every test
# Pure files under test are compiled exactly as they are for the camera, with the host gcc.

ROOT      := ../../../..
SS        := ..
MBED      := $(ROOT)/Custom/Common/Lib/MbedTLS
CJSON_DIR := $(ROOT)/Custom/Common/Lib/cJSON
B         := build
CFLAGS    := -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter
PORT      := 48443

.PHONY: all test clean tls arming proto osd osdsites checkin samples clip clipmp4 live play playsites rtmps chains wake wakee2e venc image awb imagesites rec recfs recmp4 recsites super super9013 super9014 super9016 slot cardfault fmtbig wakestall osdorder sdfmt psram psram9016 psramsites stacksites
all: test
test: arming proto osd osdsites checkin clip clipmp4 live play playsites wake venc image awb imagesites rec recfs recmp4 recsites super super9013 super9014 super9016 slot cardfault fmtbig wakestall osdorder sdfmt psram psram9016 psramsites stacksites tls chains rtmps wakee2e

$(B):
	@mkdir -p $(B)

# ---------- mbedTLS as the camera builds it (us-v4.3.1-7) ----------
# The camera's own configuration file (config-ccm-psk-tls1_2.h) and the -DMBEDTLS_* flags from
# Appli/Makefile, through host_mbedtls/ss_host_mbedtls_config.h, which swaps only the STM32
# hardware parts for mbedTLS's software. The camera's port/ecdsa_alt.c and port/ecdh_alt.c are
# compiled as they are (their P-256 PKA calls go to host_mbedtls/host_pka_p256.c). Every program
# that includes mbedTLS headers must use MBED_CFG, so all see the same structures.
CAM_MBED_DEFS := $(shell sed -n 's/^C_DEFS += \(-DMBEDTLS_[A-Z0-9_]*\)[[:space:]]*$$/\1/p' $(ROOT)/Appli/Makefile)
MBED_CFG  := -DMBEDTLS_CONFIG_FILE='"ss_host_mbedtls_config.h"' $(CAM_MBED_DEFS) -Ihost_mbedtls \
             -I$(MBED)/configs -Ihost_shim/Hal -I$(MBED)/include -I$(MBED)/library -I$(MBED)/port
MBED_CONF_DEPS := host_mbedtls/ss_host_mbedtls_config.h $(MBED)/configs/config-ccm-psk-tls1_2.h \
             $(ROOT)/Custom/Common/Lib/mmx108/morselib/include/mm_mbedtls_config.h $(ROOT)/Appli/Makefile
MBED_SRCS := $(wildcard $(MBED)/library/*.c)
MBED_OBJS := $(patsubst $(MBED)/library/%.c,$(B)/mbedtls/%.o,$(MBED_SRCS)) \
             $(B)/mbedtls/port_ecdsa_alt.o $(B)/mbedtls/port_ecdh_alt.o $(B)/mbedtls/host_pka_p256.o
MBED_LIBS := -lpthread

$(B)/mbedtls/%.o: $(MBED)/library/%.c $(MBED_CONF_DEPS) | $(B)
	@mkdir -p $(B)/mbedtls
	@$(CC) -std=gnu11 -O1 -w $(MBED_CFG) -c $< -o $@

# the camera's ECDSA and ECDH dispatch, compiled with warnings as errors as the App is
$(B)/mbedtls/port_%.o: $(MBED)/port/%.c $(MBED_CONF_DEPS) | $(B)
	@mkdir -p $(B)/mbedtls
	@$(CC) $(CFLAGS) $(MBED_CFG) -c $< -o $@

$(B)/mbedtls/host_pka_p256.o: host_mbedtls/host_pka_p256.c $(MBED_CONF_DEPS) | $(B)
	@mkdir -p $(B)/mbedtls
	@$(CC) $(CFLAGS) $(MBED_CFG) -c $< -o $@

# ---------- patch 3: TLS host name check ----------
$(B)/gen_ca.h: $(ROOT)/Custom/Services/Webhook/webhook_service.c | $(B)
	@sed -n '/^#define WEBHOOK_CA_ISRG_X1/,/^#define WEBHOOK_CA_CERT_MAX_SIZE/p' $< | grep -v WEBHOOK_CA_CERT_MAX_SIZE > $@

$(B)/tls_test: tls_test.c $(B)/gen_ca.h $(MBED_OBJS)
	@$(CC) $(CFLAGS) $(MBED_CFG) -I$(B) tls_test.c $(MBED_OBJS) $(MBED_LIBS) -o $@

$(B)/certs/ok: | $(B)
	@mkdir -p $(B)/certs && cd $(B)/certs && \
	openssl req -x509 -newkey rsa:2048 -nodes -keyout ca.key -out ca.pem -days 30 -subj "/CN=SiteSentry test CA" 2>/dev/null && \
	openssl req -x509 -newkey rsa:2048 -nodes -keyout other.key -out other.pem -days 30 -subj "/CN=Other CA" 2>/dev/null && \
	openssl req -newkey rsa:2048 -nodes -keyout srv.key -out srv.csr -subj "/CN=good.test" 2>/dev/null && \
	printf "subjectAltName=DNS:good.test\n" > ext.cnf && \
	openssl x509 -req -in srv.csr -CA ca.pem -CAkey ca.key -CAcreateserial -out srv.pem -days 30 -extfile ext.cnf 2>/dev/null && \
	touch ok

tls: $(B)/tls_test $(B)/certs/ok
	@echo "== TLS host name check (patch 3) =="
	@openssl s_server -accept $(PORT) -cert $(B)/certs/srv.pem -key $(B)/certs/srv.key -quiet -naccept 5 >/dev/null 2>&1 & \
	  sleep 1; $(B)/tls_test $(B)/certs/ca.pem $(B)/certs/other.pem $(PORT); r=$$?; kill %1 2>/dev/null; exit $$r

# ---------- certificate chains like the real public ones (us-v4.3.1-7) ----------
# chains.sh makes test CAs shaped like Let's Encrypt's (2024 and Generation Y) and Google Trust
# Services', and checks each served chain offline and in a TLS handshake through ss_rtmps.c;
# chain_test also checks the real public intermediates in public/ against the real built-in roots.
$(B)/chain_test: chain_test.c $(B)/gen_ca.h $(SS)/ss_rtmps.c $(SS)/ss_rtmps.h $(PROTO_DEPS) $(MBED_OBJS)
	@$(CC) $(CFLAGS) -DSS_HOST_TEST $(MBED_CFG) -I$(B) -I$(SS) -I$(CJSON_DIR) chain_test.c $(SS)/ss_rtmps.c \
	  $(PROTO_SRCS) $(MBED_OBJS) $(MBED_LIBS) -lm -o $@

chains: $(B)/chain_test
	@sh chains.sh $(abspath $(B)/chain_test) $(abspath $(B)/chains) $(abspath public)

# ---------- rtmps:// for live video (us-v4.3.1-6) ----------
# librtmp with the fork's TLS hook, CamThink's publisher and ss_rtmps.c, as on the camera; only
# the memory and tick calls come from host_shim/. rtmps_e2e.sh runs it against openssl s_server
# and against ffmpeg as an RTMP and RTMPS server (skipped without ffmpeg).
RTMPD     := $(ROOT)/Custom/Common/Lib/rtmpdump
RTMP_SRCS := $(addprefix $(RTMPD)/librtmp/,rtmp.c amf.c log.c parseurl.c hashswf.c)
RTMP_OBJS := $(patsubst $(RTMPD)/librtmp/%.c,$(B)/rtmp/%.o,$(RTMP_SRCS))

$(B)/rtmp/%.o: $(RTMPD)/librtmp/%.c $(RTMPD)/librtmp/rtmp.h | $(B)
	@mkdir -p $(B)/rtmp
	@$(CC) -std=gnu11 -O1 -w -Ihost_shim -include host_shim/Hal/mem.h -I$(RTMPD) -I$(RTMPD)/librtmp -c $< -o $@

$(B)/rtmps_test: rtmps_test.c $(SS)/ss_rtmps.c $(SS)/ss_rtmps.h $(ROOT)/Custom/Hal/Network/rtmp_push_client/rtmp_publisher.c $(RTMP_OBJS) $(MBED_OBJS)
	@$(CC) $(CFLAGS) -DSS_HOST_TEST -Ihost_shim -I$(SS) $(MBED_CFG) -I$(RTMPD) -I$(RTMPD)/librtmp \
	  -I$(ROOT)/Custom/Hal/Network/rtmp_push_client rtmps_test.c $(SS)/ss_rtmps.c $(SS)/ss_tls_why.c \
	  $(ROOT)/Custom/Hal/Network/rtmp_push_client/rtmp_publisher.c $(RTMP_OBJS) $(MBED_OBJS) $(MBED_LIBS) -o $@

rtmps: $(B)/rtmps_test
	@sh rtmps_e2e.sh $(B)/rtmps_test $(B)/rtmps

# ---------- patch 2: reply commands and acks ----------
PROTO_SRCS := $(SS)/ss_proto.c $(SS)/ss_arming.c $(SS)/ss_osd.c $(SS)/ss_power.c $(SS)/ss_live.c $(SS)/ss_wake.c $(SS)/ss_tls_why.c $(SS)/ss_venc.c $(SS)/ss_image.c $(SS)/ss_recmode.c $(SS)/ss_mp4.c $(SS)/ss_play.c $(SS)/ss_recindex.c $(SS)/ss_recmp4.c $(CJSON_DIR)/cJSON.c
PROTO_DEPS := $(PROTO_SRCS) $(SS)/ss_tls_why.h $(SS)/ss_proto.h $(SS)/ss_arming.h $(SS)/ss_osd.h $(SS)/ss_osd_assets.h $(SS)/ss_power.h $(SS)/ss_live.h $(SS)/ss_wake.h $(SS)/ss_venc.h $(SS)/ss_image.h $(SS)/ss_recmode.h $(SS)/ss_recindex.h $(SS)/ss_mp4.h $(SS)/ss_play.h $(SS)/ss_recfs.h $(SS)/ss_recmp4.h

$(B)/proto_test: proto_test.c $(PROTO_DEPS) | $(B)
	@$(CC) $(CFLAGS) -I$(SS) -I$(CJSON_DIR) proto_test.c $(PROTO_SRCS) -lm -o $@

proto: $(B)/proto_test
	@$(B)/proto_test

# ---------- patch 5: the arming rule ----------
$(B)/arming_test: arming_test.c tz_fixtures.h $(SS)/ss_arming.c $(SS)/ss_arming.h | $(B)
	@$(CC) $(CFLAGS) -I$(SS) arming_test.c $(SS)/ss_arming.c -o $@

arming: $(B)/arming_test
	@$(B)/arming_test

# ---------- check-ins: when the next one is due (bench fix, 9003) ----------
$(B)/checkin_test: checkin_test.c $(SS)/ss_checkin.c $(SS)/ss_checkin.h $(SS)/ss_power.c $(SS)/ss_power.h | $(B)
	@$(CC) $(CFLAGS) -I$(SS) checkin_test.c $(SS)/ss_checkin.c $(SS)/ss_power.c -o $@

checkin: $(B)/checkin_test
	@$(B)/checkin_test

# ---------- alarm clips: recorder, clip list, set_clips, MP4 muxer ----------
CLIP_SRCS := $(SS)/ss_clip.c $(PROTO_SRCS)
CLIP_DEPS := $(CLIP_SRCS) $(SS)/ss_clip.h $(SS)/ss_mp4.h $(PROTO_DEPS)

$(B)/clip_test: clip_test.c $(CLIP_DEPS) | $(B)
	@$(CC) $(CFLAGS) -I$(SS) -I$(CJSON_DIR) clip_test.c $(CLIP_SRCS) -lm -o $@

clip: $(B)/clip_test
	@$(B)/clip_test

# clips from a real H.264 stream, checked with ffprobe and decoded with ffmpeg (skipped without them)
clipmp4: $(B)/clip_test
	@sh clip_mp4.sh $(B)/clip_test $(B)/clip

# ---------- Recording mode (set_record_mode, upload_recording, us-v4.3.1-13) ----------
# rec: the pure rules (the commands, the recorder's state machine, the MP4 and side file, the index).
REC_SRCS  := $(PROTO_SRCS)
REC_DEPS  := $(REC_SRCS) $(SS)/ss_recmp4.h $(SS)/ss_recindex.h $(PROTO_DEPS)

$(B)/rec_test: rec_test.c $(REC_DEPS) | $(B)
	@$(CC) $(CFLAGS) -I$(SS) -I$(CJSON_DIR) rec_test.c $(REC_SRCS) -lm -o $@

rec: $(B)/rec_test
	@$(B)/rec_test

# recfs: the files on the card, against FileX itself (the camera's copy in Middlewares/ST/filex) on a
# RAM disk formatted FAT32 and exFAT, with power cuts at every few sector writes. FileX is built for
# the computer with the camera's 32-bit types (fx_host/fx_host_types.h) and no ThreadX
# (FX_STANDALONE_ENABLE); exFAT and the fault tolerance on, as Appli/Makefile has them (RECFS_NO_FT=1
# leaves the fault tolerance off at run time, to show why it is on). Warnings off for FileX, as for mbedTLS.
FILEX     := $(ROOT)/Middlewares/ST/filex
FX_FLAGS  := -DFX_STANDALONE_ENABLE -DFX_ENABLE_EXFAT=1 -DFX_ENABLE_FAULT_TOLERANT -DFX_FAULT_TOLERANT -include fx_host/fx_host_types.h -I$(FILEX)/common/inc -I$(FILEX)/ports/generic/inc
FX_SRCS   := $(wildcard $(FILEX)/common/src/fx_*.c) $(wildcard $(FILEX)/common/src/fxe_*.c)
FX_OBJS   := $(patsubst $(FILEX)/common/src/%.c,$(B)/filex/%.o,$(FX_SRCS))

$(B)/filex/%.o: $(FILEX)/common/src/%.c fx_host/fx_host_types.h | $(B)
	@mkdir -p $(B)/filex
	@$(CC) -std=gnu11 -O1 -w $(FX_FLAGS) -c $< -o $@

# 9014: damaged SD cards against FileX as 9013 and 9014 build it (fault tolerance on) and as 9012 and
# stock build it (FX_FLAGS without the fault tolerance), each card used in a child with a time limit
FX_FLAGS_NOFT := -DFX_STANDALONE_ENABLE -DFX_ENABLE_EXFAT=1 -include fx_host/fx_host_types.h -I$(FILEX)/common/inc -I$(FILEX)/ports/generic/inc
FX_OBJS_NOFT  := $(patsubst $(FILEX)/common/src/%.c,$(B)/filex_noft/%.o,$(FX_SRCS))
$(B)/filex_noft/%.o: $(FILEX)/common/src/%.c fx_host/fx_host_types.h | $(B)
	@mkdir -p $(B)/filex_noft
	@$(CC) -std=gnu11 -O1 -w $(FX_FLAGS_NOFT) -c $< -o $@
HAL       := $(ROOT)/Custom/Hal
$(B)/cardfault_test: cardfault_test.c $(HAL)/sd_guard.c $(HAL)/sd_guard.h $(FX_OBJS) | $(B)
	@$(CC) $(CFLAGS) $(FX_FLAGS) -I$(HAL) cardfault_test.c $(HAL)/sd_guard.c $(FX_OBJS) -o $@
$(B)/cardfault_noft_test: cardfault_test.c $(HAL)/sd_guard.c $(HAL)/sd_guard.h $(FX_OBJS_NOFT) | $(B)
	@$(CC) $(CFLAGS) $(FX_FLAGS_NOFT) -I$(HAL) cardfault_test.c $(HAL)/sd_guard.c $(FX_OBJS_NOFT) -o $@
# us-v4.3.1-20: the camera's exFAT format on full size cards (sparse files, a few MB each), and the
# check a format must pass before it is done (Custom/Hal/sd_verify.c)
$(B)/fmtbig_test: fmtbig_test.c $(HAL)/sd_verify.c $(HAL)/sd_verify.h $(HAL)/sd_guard.c $(HAL)/sd_guard.h $(FX_OBJS) | $(B)
	@$(CC) $(CFLAGS) $(FX_FLAGS) -I$(HAL) fmtbig_test.c $(HAL)/sd_verify.c $(HAL)/sd_guard.c $(FX_OBJS) -o $@
fmtbig: $(B)/fmtbig_test
	@FMTBIG_FILE=$(B)/fmtbig.img $(B)/fmtbig_test
cardfault: $(B)/cardfault_test $(B)/cardfault_noft_test
	@rm -rf $(B)/cardimg && mkdir -p $(B)/cardimg
	@CARDFAULT_SAVE=$(B)/cardimg $(B)/cardfault_test
	@CARDFAULT_LOAD=$(B)/cardimg $(B)/cardfault_noft_test

RECFS_SRCS := $(SS)/ss_recfs.c $(REC_SRCS)
$(B)/recfs_test: recfs_test.c recfs_fx.c recfs_fx.h $(SS)/ss_recfs.h $(RECFS_SRCS) $(REC_DEPS) $(FX_OBJS)
	@$(CC) $(CFLAGS) $(FX_FLAGS) -I$(SS) -I$(CJSON_DIR) recfs_test.c recfs_fx.c $(RECFS_SRCS) $(FX_OBJS) -lm -o $@

recfs: $(B)/recfs_test
	@$(B)/recfs_test

# ---------- play_recording (us-v4.3.1-18): the command, the state, seek, pacing, the card ----------
PLAY_SRCS := $(RECFS_SRCS)
$(B)/play_test: play_test.c recfs_fx.c recfs_fx.h $(SS)/ss_play.h $(SS)/ss_recfs.h $(PLAY_SRCS) $(REC_DEPS) $(FX_OBJS)
	@$(CC) $(CFLAGS) $(FX_FLAGS) -I$(SS) -I$(CJSON_DIR) play_test.c recfs_fx.c $(PLAY_SRCS) $(FX_OBJS) -lm -o $@

play: $(B)/play_test
	@$(B)/play_test

# the camera side: bounded waits, low priority, the burst rule, one owner of the push
playsites:
	@sh play_sites.sh $(ROOT)

# us-v4.3.1-19: the task stacks (9017's stack overflow in the format); stack_budget.py is the
# frame-by-frame check on the ARM build
stacksites:
	@sh stack_sites.sh $(ROOT)

# recmp4: recordings made from a real H.264 stream by the camera's recorder and writer on a FileX exFAT
# disk, the upload made from the card file as the camera sends it, and one cut short and recovered;
# checked with ffprobe, decoded with ffmpeg and compared frame for frame (skipped without them)
recmp4: $(B)/recfs_test
	@sh rec_mp4.sh $(B)/recfs_test $(B)/recmp4

# the camera side calls the writer only from its own task, never from the encoder's callback
recsites:
	@sh rec_sites.sh $(ROOT)

# ---------- the label on top of the AI boxes (us-v4.3.1-13) ----------
$(B)/osd_order_test: osd_order_test.c $(PROTO_DEPS) | $(B)
	@$(CC) $(CFLAGS) -I$(SS) -I$(CJSON_DIR) osd_order_test.c $(PROTO_SRCS) -lm -o $@

osdorder: $(B)/osd_order_test
	@$(B)/osd_order_test

# ---------- hang recovery (us-v4.3.1-13): stall detection, back-off, the report ----------
$(B)/super_test: super_test.c $(SS)/ss_super.c $(SS)/ss_super.h | $(B)
	@$(CC) $(CFLAGS) -I$(SS) -I$(CJSON_DIR) super_test.c $(SS)/ss_super.c $(CJSON_DIR)/cJSON.c -lm -o $@

super: $(B)/super_test
	@$(B)/super_test

# 9014: the firmware slot and automatic rollback, with the camera's own upgrade_manager.c (FSBL's too)
$(B)/slot_test: slot_test.c $(ROOT)/Custom/Core/System/upgrade_manager.c $(ROOT)/Custom/Core/System/upgrade_manager.h $(SS)/ss_super.c $(SS)/ss_super.h | $(B)
	@$(CC) $(CFLAGS) -Wno-format-truncation -Islot_shim -I$(ROOT)/Custom/Core/System -I$(ROOT)/Custom/Common/Inc -I$(SS) -I$(CJSON_DIR) slot_test.c \
	  $(ROOT)/Custom/Core/System/upgrade_manager.c $(SS)/ss_super.c $(CJSON_DIR)/cJSON.c -lm -o $@

slot: $(B)/slot_test
	@$(B)/slot_test

# 9014: the same restart loop checks run with 9013's watchdog rule must fail (the loop is reproduced)
$(B)/super9013_test: super_test.c $(SS)/ss_super.c $(SS)/ss_super.h | $(B)
	@$(CC) $(CFLAGS) -DSUPER_AS_9013 -I$(SS) -I$(CJSON_DIR) super_test.c $(SS)/ss_super.c $(CJSON_DIR)/cJSON.c -lm -o $@

super9013: $(B)/super9013_test
	@if $(B)/super9013_test > $(B)/super9013.log; then echo "FAIL: 9013's rule passed the restart loop checks"; exit 1; \
	else grep -c "FAIL" $(B)/super9013.log | xargs -I{} echo "9013's rule fails {} restart loop checks, as it must (the 2 Dec loop reproduced)"; fi

# 9015: the hung-from-start checks with 9014's rules must fail (the 2 Dec 9014 bench reproduced)
$(B)/super9014_test: super_test.c $(SS)/ss_super.c $(SS)/ss_super.h | $(B)
	@$(CC) $(CFLAGS) -DSUPER_AS_9014 -I$(SS) -I$(CJSON_DIR) super_test.c $(SS)/ss_super.c $(CJSON_DIR)/cJSON.c -lm -o $@

super9014: $(B)/super9014_test
	@if $(B)/super9014_test > $(B)/super9014.log; then echo "FAIL: 9014's rules passed the hung-from-start checks"; exit 1; \
	else grep -c "^  FAIL" $(B)/super9014.log | xargs -I{} echo "9014's rules fail {} hung-from-start checks, as they must (the 2 Dec 9014 bench reproduced)"; fi

# us-v4.3.1-17: decide() with 9016's turn-taking must fail (the 2 Dec 3000 ms warnings reproduced)
$(B)/super9016_test: super_test.c $(SS)/ss_super.c $(SS)/ss_super.h | $(B)
	@$(CC) $(CFLAGS) -DSUPER_AS_9016 -I$(SS) -I$(CJSON_DIR) super_test.c $(SS)/ss_super.c $(CJSON_DIR)/cJSON.c -lm -o $@

super9016: $(B)/super9016_test
	@if $(B)/super9016_test > $(B)/super9016.log; then echo "FAIL: 9016's decide() passed the once-per-start checks"; exit 1; \
	else grep -c "^  FAIL" $(B)/super9016.log | xargs -I{} echo "9016's decide() fails {} once-per-start checks, as it must (the 2 Dec warnings reproduced)"; fi

# us-v4.3.1-17: the web page and stale PSRAM (the 2 Dec web_server hard fault)
$(B)/psram_test: psram_test.c | $(B)
	@$(CC) $(CFLAGS) psram_test.c -o $@

$(B)/psram9016_test: psram_test.c | $(B)
	@$(CC) $(CFLAGS) -DPSRAM_AS_9016 psram_test.c -o $@

psram: $(B)/psram_test
	@$(B)/psram_test

psram9016: $(B)/psram9016_test
	@if $(B)/psram9016_test > $(B)/psram9016.log; then echo "FAIL: 9016's rules passed the PSRAM start-up checks"; exit 1; \
	else grep -c "^  FAIL" $(B)/psram9016.log | xargs -I{} echo "9016's rules fail {} PSRAM start-up checks, as they must (the 2 Dec fault's path reproduced)"; fi

psramsites:
	@sh psram_sites.sh $(ROOT)

# ---------- live video on demand (live_stream, us-v4.3.1-6) ----------
$(B)/live_test: live_test.c $(PROTO_DEPS) | $(B)
	@$(CC) $(CFLAGS) -I$(SS) -I$(CJSON_DIR) live_test.c $(PROTO_SRCS) -lm -o $@

live: $(B)/live_test
	@$(B)/live_test

# ---------- instant wake (set_wake, us-v4.3.1-8) ----------
$(B)/wake_test: wake_test.c $(PROTO_DEPS) | $(B)
	@$(CC) $(CFLAGS) -I$(SS) -I$(CJSON_DIR) wake_test.c $(PROTO_SRCS) -lm -o $@

wake: $(B)/wake_test
	@$(B)/wake_test

# ---------- live video quality (set_video, us-v4.3.1-10) ----------
# set_video, the profiles, the output buffer size, the QP-floor ladder (with a simulated encoder,
# CamThink's five-hour failure included) and sitesentry.video
$(B)/venc_test: venc_test.c $(PROTO_DEPS) | $(B)
	@$(CC) $(CFLAGS) -I$(SS) -I$(CJSON_DIR) venc_test.c $(PROTO_SRCS) -lm -o $@

venc: $(B)/venc_test
	@echo "== Live video quality (us-v4.3.1-10) =="
	@$(B)/venc_test

# ---------- image colour and exposure (set_image, us-v4.3.1-11) ----------
# set_image, the presets on the tuning the camera really uses, the copy in NVS, the setting applied
# to the tuning and sitesentry.image. Built against ST's ISP header (isp_shim/ stands in for the two
# board headers) and linked with ST's own automatic white balance and exposure control, unchanged
# (warnings off, as for the other vendor code), so the test shows on the camera's own numbers why
# the automatic white balance never starts and that exposure never goes past one frame. The tuning
# tables are cut out of the repository's headers as they are.
ISP       := $(ROOT)/Middlewares/ST/STM32_ISP_Library
ISP_INC   := -DSTM32N657xx -Iisp_shim -I$(ISP)/isp/Inc -I$(B)
CAM_IQ_H  := $(ROOT)/Appli/Core/Inc/isp_param_conf.h
IQ_CUT    = sed -n '/^static const ISP_IQParamTypeDef ISP_IQParamCacheInit_IMX335 = {/,/^};/p' $(1) | sed 's/ISP_IQParamCacheInit_IMX335/$(2)/' > $(3)

$(B)/iq_camera.inc: $(CAM_IQ_H) | $(B)
	@$(call IQ_CUT,$<,ISP_IQParamCacheInit_IMX335,$@)
	@grep -q 'referenceColorTemp' $@ || { echo "the camera's IMX335 tuning was not found in $<"; rm -f $@; exit 1; }
# us-v4.3.1-13: the OS04C10 tuning, the one the bench camera really runs (docs/SITESENTRY.md, 9013)
$(B)/iq_os04c10.inc: $(CAM_IQ_H) | $(B)
	@sed -n '/^static const ISP_IQParamTypeDef ISP_IQParamCacheInit_OS04C10 = {/,/^};/p' $< > $@
	@grep -q 'referenceColorTemp' $@ || { echo "the camera's OS04C10 tuning was not found in $<"; rm -f $@; exit 1; }
$(B)/iq_st_judge.inc: $(ISP)/isp_param_conf/imx335_JudgeII_isp_param_conf.h | $(B)
	@$(call IQ_CUT,$<,IQ_ST_JUDGE,$@)
$(B)/iq_st_minilbox.inc: $(ISP)/isp_param_conf/imx335_MiniLBox_isp_param_conf.h | $(B)
	@$(call IQ_CUT,$<,IQ_ST_MINILBOX,$@)

$(B)/isp_st/%.o: $(ISP)/isp/Src/%.c | $(B)
	@mkdir -p $(B)/isp_st
	@$(CC) -std=gnu11 -O1 -w $(ISP_INC) -c $< -o $@

IMAGE_IQ  := $(B)/iq_camera.inc $(B)/iq_st_judge.inc $(B)/iq_st_minilbox.inc
$(B)/image_test: image_test.c $(SS)/ss_image_isp.c $(SS)/ss_image_isp.h $(PROTO_DEPS) $(IMAGE_IQ) \
		$(B)/isp_st/isp_awb_algo.o $(B)/isp_st/isp_ae_algo.o isp_shim/isp_conf.h | $(B)
	@$(CC) $(CFLAGS) -I$(SS) -I$(CJSON_DIR) $(ISP_INC) image_test.c $(SS)/ss_image_isp.c $(PROTO_SRCS) \
		$(B)/isp_st/isp_awb_algo.o $(B)/isp_st/isp_ae_algo.o -lm -o $@

image: $(B)/image_test
	@echo "== Image colour and exposure (us-v4.3.1-11) =="
	@$(B)/image_test

# ---------- automatic white balance that starts (us-v4.3.1-12) ----------
# ST's own automatic white balance run frame by frame on the camera's tuning as wb auto gives it:
# ISP_Algo_AWB_Process (isp_algo.c), isp_awb_algo.c and ISP_SVC_Stats_EvaluateUp (cut out of
# isp_services.c as it is), all unchanged; only the ISP hardware is simulated (awb_test.c).
ISP_SVCS  := $(ISP)/isp/Src/isp_services.c
$(B)/isp_st/evaluate_up.c: $(ISP_SVCS) | $(B)
	@mkdir -p $(B)/isp_st
	@{ echo '#include "isp_services.h"'; sed -n '/^ISP_StatusTypeDef ISP_SVC_Stats_EvaluateUp(/,/^}/p' $<; } > $@
	@grep -q 'Revert gain' $@ || { echo "ISP_SVC_Stats_EvaluateUp was not found in $<"; rm -f $@; exit 1; }
$(B)/isp_st/evaluate_up.o: $(B)/isp_st/evaluate_up.c
	@$(CC) -std=gnu11 -O1 -w $(ISP_INC) -c $< -o $@
# ST's own conversion of a gain to the ISP's shift and multiplier registers and back (what
# ISP_SVC_ISP_SetGain writes and ISP_SVC_ISP_GetGain reads), cut out of isp_services.c as it is
$(B)/isp_st/gain_reg.c: $(ISP_SVCS) | $(B)
	@mkdir -p $(B)/isp_st
	@{ echo '#include "isp_services.h"'; \
	   sed -n '/^static void To_Shift_Multiplier(uint32_t Factor, uint8_t \*pShift, uint8_t \*pMultiplier)$$/,/^}/p' $<; \
	   sed -n '/^static uint32_t From_Shift_Multiplier(uint8_t Shift, uint8_t Multiplier)$$/,/^}/p' $<; \
	   echo 'uint32_t st_gain_through_registers(uint32_t f) { uint8_t s, m; To_Shift_Multiplier(f, &s, &m); return From_Shift_Multiplier(s, m); }'; } > $@
	@grep -q 'pMultiplier = ' $@ && grep -q 'ISP_GAIN_PRECISION_FACTOR) / 128' $@ || { echo "ST's gain register conversion was not found in $<"; rm -f $@; exit 1; }
$(B)/isp_st/gain_reg.o: $(B)/isp_st/gain_reg.c
	@$(CC) -std=gnu11 -O1 -w $(ISP_INC) -c $< -o $@

$(B)/awb_test: awb_test.c $(SS)/ss_image_isp.c $(SS)/ss_image_isp.h $(PROTO_DEPS) $(B)/iq_camera.inc $(B)/iq_st_judge.inc \
		$(B)/iq_os04c10.inc $(B)/isp_st/isp_awb_algo.o $(B)/isp_st/isp_algo.o $(B)/isp_st/evaluate_up.o \
		$(B)/isp_st/gain_reg.o isp_shim/isp_conf.h | $(B)
	@$(CC) $(CFLAGS) -I$(SS) -I$(CJSON_DIR) $(ISP_INC) awb_test.c $(SS)/ss_image_isp.c $(PROTO_SRCS) \
		$(B)/isp_st/isp_awb_algo.o $(B)/isp_st/isp_algo.o $(B)/isp_st/evaluate_up.o $(B)/isp_st/gain_reg.o -lm -o $@

awb: $(B)/awb_test
	@echo "== Automatic white balance on the camera's tuning (us-v4.3.1-12) =="
	@$(B)/awb_test

# the white balance list is changed only for the built-in tunings: never on the installer's custom one
imagesites:
	@sh image_sites.sh $(ROOT)

# the real connection: CamThink's MQTT client and TLS layer, the fork's ss_wake_mqtt.c and
# ss_wake.c, mbedTLS with the camera's configuration; only the RTOS calls are wake_shim/.
# wake_e2e.sh runs it against mosquitto over TLS with a test CA (skipped without mosquitto).
MQTTC     := $(ROOT)/Custom/Hal/Network/mqtt_client
PAHO      := $(ROOT)/Custom/Common/Lib/PahoMqtt
WAKE_CAM_SRCS := $(MQTTC)/ms_mqtt_client.c $(MQTTC)/mqtt_outbox.c $(ROOT)/Custom/Hal/Network/ms_network_port/ms_network.c \
             $(addprefix $(PAHO)/,MQTTPacket.c MQTTConnectClient.c MQTTSerializePublish.c MQTTDeserializePublish.c \
             MQTTSubscribeClient.c MQTTUnsubscribeClient.c)
WAKE_INC  := -Iwake_shim -I$(SS) -I$(MQTTC) -I$(ROOT)/Custom/Hal/Network/ms_network_port -I$(PAHO) -I$(CJSON_DIR)
WAKE_CAM_OBJS := $(patsubst %.c,$(B)/wakecam/%.o,$(notdir $(WAKE_CAM_SRCS)))

# CamThink's files as they are (warnings off, as for mbedTLS); the fork's with warnings as errors
$(B)/wakecam/%.o: $(MQTTC)/%.c $(MBED_CONF_DEPS) | $(B)
	@mkdir -p $(B)/wakecam
	@$(CC) -std=gnu11 -O1 -g -w $(WAKE_INC) $(MBED_CFG) -c $< -o $@
$(B)/wakecam/%.o: $(ROOT)/Custom/Hal/Network/ms_network_port/%.c $(MBED_CONF_DEPS) | $(B)
	@mkdir -p $(B)/wakecam
	@$(CC) -std=gnu11 -O1 -g -w $(WAKE_INC) $(MBED_CFG) -c $< -o $@
$(B)/wakecam/%.o: $(PAHO)/%.c | $(B)
	@mkdir -p $(B)/wakecam
	@$(CC) -std=gnu11 -O1 -g -w -I$(PAHO) -c $< -o $@

$(B)/wake_e2e: wake_e2e.c $(B)/gen_ca.h wake_shim/freertos_shim.c $(SS)/ss_wake_mqtt.c $(SS)/ss_wake_mqtt.h $(SS)/ss_wake.c $(SS)/ss_wake.h \
               $(SS)/ss_tls_why.c $(WAKE_CAM_OBJS) $(MBED_OBJS)
	@$(CC) $(CFLAGS) $(WAKE_INC) -I$(B) $(MBED_CFG) wake_e2e.c wake_shim/freertos_shim.c $(SS)/ss_wake_mqtt.c $(SS)/ss_wake.c \
	  $(SS)/ss_power.c $(SS)/ss_tls_why.c $(CJSON_DIR)/cJSON.c $(WAKE_CAM_OBJS) $(MBED_OBJS) $(MBED_LIBS) -lm -o $@

# us-v4.3.1-9: the same against NanoMQ 0.25.7, the portal's wake server (NANOMQ=<path to the
# nanomq binary>; skipped when it is not found)
NANOMQ    ?= $(shell command -v nanomq 2>/dev/null)

# us-v4.3.1-14: a wake server that accepts and then stalls (silent, or a byte every 4 s): the wake
# fails within the handshake's limit and a stop returns within SS_WAKE_STOP_MS (no broker needed)
wakestall: $(B)/wake_e2e
	@mkdir -p $(B)/wakestall
	@openssl req -x509 -newkey rsa:2048 -nodes -keyout $(B)/wakestall/ca.key -out $(B)/wakestall/ca.pem -days 30 -subj "/CN=stall test" 2>/dev/null
	@echo "== Instant wake: a server that accepts and says nothing =="
	@$(B)/wake_e2e stall $(B)/wakestall/ca.pem silent
	@echo "== Instant wake: a server that sends a byte every 4 s =="
	@$(B)/wake_e2e stall $(B)/wakestall/ca.pem trickle

wakee2e: $(B)/wake_e2e
	@sh wake_e2e.sh $(abspath $(B)/wake_e2e) $(abspath $(B)/wake)
	@sh wake_nanomq.sh $(abspath $(B)/wake_e2e) $(abspath $(B)/nanomq) "$(NANOMQ)"

# ---------- the on-screen display (OSD) and the power override ----------
# -O2 here so the cost printed is close to the camera's own build (-O2 as well)
$(B)/osd_test: osd_test.c tz_fixtures.h $(PROTO_DEPS) | $(B)
	@$(CC) $(CFLAGS) -O2 -I$(SS) -I$(CJSON_DIR) osd_test.c $(PROTO_SRCS) -lm -o $@

osd: $(B)/osd_test
	@$(B)/osd_test

# the label is drawn only on pipe 1, never on the AI's pipe 2
osdsites:
	@sh osd_sites.sh $(ROOT)

$(B)/osd_sample: osd_sample.c $(SS)/ss_osd.c $(SS)/ss_osd.h $(SS)/ss_osd_assets.h $(SS)/ss_arming.c | $(B)
	@$(CC) $(CFLAGS) -O2 -I$(SS) osd_sample.c $(SS)/ss_osd.c $(SS)/ss_arming.c -o $@

# sample photos with the OSD drawn by the camera's code: make samples PHOTO=x.jpg OUT=dir
samples: $(B)/osd_sample
	@python3 osd_samples.py $(PHOTO) $(OUT)

clean:
	rm -rf $(B)

# ---------- us-v4.3.1-16: format_sd, the card guard's format mark, sitesentry.sd ----------
$(B)/sdfmt_test: sdfmt_test.c $(SS)/ss_sdfmt.c $(SS)/ss_sdfmt.h $(HAL)/sd_guard.c $(HAL)/sd_guard.h $(REC_DEPS) | $(B)
	@$(CC) $(CFLAGS) -I$(SS) -I$(HAL) -I$(CJSON_DIR) sdfmt_test.c $(SS)/ss_sdfmt.c $(HAL)/sd_guard.c $(REC_SRCS) -lm -o $@

sdfmt: $(B)/sdfmt_test
	@$(B)/sdfmt_test
