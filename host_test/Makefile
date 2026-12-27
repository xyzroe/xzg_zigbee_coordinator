# Host unit tests / harness for xzg_zigbee_coordinator (no IDF). `make test`, `make harness`.
C = ..
CJ ?= $(firstword $(wildcard ../../../managed_components/espressif__cjson/cJSON $(HOME)/xzg_development/XZG_esp-idf/managed_components/espressif__cjson/cJSON))
CFLAGS += -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -g -I$(C)/include -I$(C)/adapter -I$(C)/core -I$(C)/transport -I. -I$(CJ) -DZB_HOST=1
B = build
all: test
$(B):
	mkdir -p $(B)
$(B)/test_codec: test_codec.c $(C)/adapter/mt.c $(C)/core/zclf.c | $(B)
	$(CC) $(CFLAGS) -o $@ $^ -lm
$(B)/test_ezsp: test_ezsp.c $(C)/adapter/ash.c | $(B)
	$(CC) $(CFLAGS) -o $@ $^
$(B)/test_radio_fw: test_radio_fw.c $(wildcard $(C)/radio/*.c) $(C)/adapter/mt.c $(C)/adapter/zboss_frame.c | $(B)
	$(CC) $(CFLAGS) -I$(C)/radio -fsanitize=address,undefined -o $@ $^
$(B)/test_flash_ti: test_flash_ti.c $(wildcard $(C)/radio/*.c) $(C)/adapter/mt.c $(C)/adapter/zboss_frame.c | $(B)
	$(CC) $(CFLAGS) -I$(C)/radio -fsanitize=address,undefined -o $@ $^
$(B)/test_flash_gecko: test_flash_gecko.c $(wildcard $(C)/radio/*.c) $(C)/adapter/mt.c $(C)/adapter/zboss_frame.c | $(B)
	$(CC) $(CFLAGS) -I$(C)/radio -fsanitize=address,undefined -o $@ $^
$(B)/test_flash_esp: test_flash_esp.c $(wildcard $(C)/radio/*.c) $(C)/adapter/mt.c $(C)/adapter/zboss_frame.c | $(B)
	$(CC) $(CFLAGS) -I$(C)/radio -fsanitize=address,undefined -o $@ $^
$(B)/test_radio: test_radio.c $(wildcard $(C)/radio/*.c) $(C)/adapter/mt.c $(C)/adapter/zboss_frame.c | $(B)
	$(CC) $(CFLAGS) -I$(C)/radio -fsanitize=address,undefined -o $@ $^
$(B)/test_zboss: test_zboss.c $(C)/adapter/zboss_frame.c | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ $^
$(B)/test_zboss_drv: test_zboss_drv.c $(C)/adapter/zboss.c $(C)/adapter/zboss_frame.c port_posix.c | $(B)
	$(CC) $(CFLAGS) -Ihost -I$(C)/src -pthread -fsanitize=address,undefined -o $@ $^
$(B)/test_network: test_network.c $(C)/core/network.c | $(B)
	$(CC) $(CFLAGS) -Istub -I$(C)/src -o $@ $^
$(B)/test_trace: test_trace.c $(C)/core/zb_trace.c | $(B)
	$(CC) $(CFLAGS) -Ihost -o $@ $^
$(B)/test_attrs: test_attrs.c $(C)/src/zb_attrs.c $(C)/core/zclf.c port_posix.c $(B)/cjson_g.o | $(B)
	$(CC) $(HCFLAGS) $(GSAN) -o $@ $^ -lm
$(B)/test_clusters: test_clusters.c $(C)/zcl/zcl_names.c | $(B)
	$(CC) $(CFLAGS) -o $@ $^
$(B)/test_avail: test_avail.c $(C)/src/zb_avail.c $(C)/library/zb_fmt.c $(C)/library/zb_blob.c $(CJ)/cJSON.c | $(B)
	$(CC) $(CFLAGS) -Istub -I$(C)/src -o $@ $^ -lm
# groups: core/groups.c + devdb + discovery builders against stubbed core calls (the test answers the ZCL requests)
GJ ?= $(firstword $(wildcard $(CJ)/cJSON.c $(HOME)/xzg_development/XZG_esp-idf/managed_components/espressif__cjson/cJSON/cJSON.c))
GSAN = -fsanitize=address,undefined
$(B)/cjson_g.o: $(GJ) | $(B)
	$(CC) $(CFLAGS) -w $(GSAN) -c -o $@ $<
$(B)/test_groups: test_groups.c $(C)/core/groups.c $(C)/core/devdb.c $(C)/core/zclf.c $(C)/library/zb_fmt.c $(C)/library/zb_blob.c $(C)/mqtt/disc_ha.c \
        $(C)/mqtt/disc_homed.c $(C)/mqtt/zb_mqtt.c $(C)/zcl/zcl.c $(wildcard $(C)/handlers/*.c) port_posix.c $(B)/cjson_g.o | $(B)
	$(CC) $(HCFLAGS) $(GSAN) -DZB_GROUP_REQ_TIMEOUT_MS=60 -DZB_GROUP_RESTORE_DELAY_MS=40 -DZB_GROUP_TICK_MS=20 -o $@ $^ -lm
# atomic save of the device records / groups.json (devdb + groups against stubbed core calls): a save is cut at every step
$(B)/test_atomic: test_atomic.c $(C)/core/groups.c $(C)/core/devdb.c $(C)/core/zclf.c $(C)/library/zb_fmt.c $(C)/library/zb_blob.c port_posix.c $(B)/cjson_g.o | $(B)
	$(CC) $(HCFLAGS) $(GSAN) -o $@ $^ -lm
$(B)/test_interview: test_interview.c $(C)/core/interview.c $(C)/core/zdo.c $(C)/core/zclf.c | $(B)
	$(CC) $(CFLAGS) -Istub -I$(C)/src -fsanitize=address,undefined -o $@ $^ -lm
# OTA Upgrade server: frame builders + session against stubbed core calls
$(B)/test_ota: test_ota.c $(C)/core/ota.c $(C)/core/ota_hdr.c $(C)/core/zclf.c | $(B)
	$(CC) $(CFLAGS) -Istub -I$(C)/src -fsanitize=address,undefined -o $@ $^ -lm
$(B)/test_power: test_power.c | $(B)
	$(CC) $(CFLAGS) -o $@ $^
test: $(B)/test_codec $(B)/test_trace $(B)/test_attrs $(B)/test_power $(B)/test_avail $(B)/test_network $(B)/test_ezsp $(B)/test_zboss $(B)/test_radio $(B)/test_zboss_drv $(B)/test_groups $(B)/test_interview $(B)/test_clusters $(B)/test_set $(B)/test_boot $(B)/test_atomic $(B)/test_ota $(B)/test_radio_fw $(B)/test_flash_ti $(B)/test_flash_gecko $(B)/test_flash_esp
	$(B)/test_radio_fw
	$(B)/test_flash_ti
	$(B)/test_flash_gecko
	$(B)/test_flash_esp
	$(B)/test_ota
	$(B)/test_atomic
	$(B)/test_set
	$(B)/test_boot
	$(B)/test_clusters
	$(B)/test_interview
	$(B)/test_ezsp
	$(B)/test_zboss
	$(B)/test_radio
	$(B)/test_zboss_drv
	$(B)/test_network
	$(B)/test_codec
	$(B)/test_trace
	$(B)/test_attrs
	$(B)/test_power
	$(B)/test_avail
	$(B)/test_groups
.PHONY: all test

CORE = $(C)/adapter/mt.c $(C)/adapter/zstack.c $(C)/adapter/ash.c $(C)/adapter/ezsp.c $(C)/adapter/zboss.c $(C)/adapter/zboss_frame.c $(C)/transport/zb_tcp.c $(C)/core/zclf.c $(C)/core/zdo.c $(C)/core/devdb.c $(C)/core/groups.c \
       $(C)/core/interview.c $(C)/core/network.c $(C)/core/zb_trace.c $(C)/core/ota.c $(C)/core/ota_hdr.c $(C)/src/zb_core.c $(C)/library/libclient.c $(C)/library/zb_fmt.c $(C)/library/zb_blob.c $(C)/library/zb_lru.c $(C)/library/zb_homed.c $(C)/library/zb_homed_tab.c $(C)/src/zb_glue.c $(C)/src/zb_diag.c $(C)/src/zb_attrs.c $(C)/src/zb_avail.c \
       $(C)/zcl/zcl.c $(wildcard $(C)/handlers/*.c) $(C)/mqtt/zb_mqtt.c $(C)/mqtt/disc_ha.c $(C)/mqtt/disc_homed.c port_posix.c $(CJ)/cJSON.c
HCFLAGS = $(CFLAGS) -Ihost -I$(C)/src -I$(C)/zcl -I$(C)/handlers -I../../main -pthread $(WEAKU)
# macOS ld rejects undefined weak symbols (zb_hook_ota is provided by the application, optional)
WEAKU = $(if $(filter Darwin,$(shell uname)),-Wl$(comma)-U$(comma)_zb_hook_ota)
comma := ,
$(B)/harness: harness.c $(CORE) | $(B)
	$(CC) $(HCFLAGS) -o $@ $^ -lm
harness: $(B)/harness
.PHONY: harness
# the whole stack with a fake adapter: a set from the web API / MQTT must end as an APS frame (test_set.c includes zb_core.c)
$(B)/test_set: test_set.c $(CORE) $(B)/cjson_g.o | $(B)
	$(CC) $(HCFLAGS) $(GSAN) -o $@ $(filter-out %/zb_core.c %/cJSON.c,$^) -lm

# more saved devices than the limit, and the traffic of the start with many devices (test_boot.c includes zb_core.c)
$(B)/test_boot: test_boot.c $(CORE) $(B)/cjson_g.o | $(B)
	$(CC) $(HCFLAGS) $(GSAN) -DPROBE_GAP_MS=20u -DPROBE_ROUND_MS=60u -DPROBE_ROUNDS=3 -DBIND_GAP_MS=40u -o $@ $(filter-out %/zb_core.c %/cJSON.c,$^) -lm

$(B)/test_libclient: test_libclient.c $(C)/library/libclient.c $(C)/library/zb_fmt.c $(C)/library/zb_blob.c $(C)/library/zb_lru.c $(C)/library/zb_homed.c $(C)/library/zb_homed_tab.c port_posix.c $(CJ)/cJSON.c | $(B)
	$(CC) $(HCFLAGS) -o $@ $^ -lm
libclient: $(B)/test_libclient
.PHONY: libclient
