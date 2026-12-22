# Host unit tests for the firmware's pure-C parts. Usage: make -C hardware/tests
SRC = ../hid_bridge/src
CFLAGS = -std=c11 -Wall -Wextra -g -fsanitize=address,undefined

# mbedtls 3.x (4.x dropped the ECP API): Homebrew's mbedtls@3, an older Homebrew mbedtls, or the system one (apt libmbedtls-dev)
BREW := $(shell brew --prefix 2>/dev/null)
MBEDTLS := $(firstword $(wildcard $(BREW)/opt/mbedtls@3 $(BREW)/opt/mbedtls) /usr)

test: test_main.c $(SRC)/bplist/bplist.c $(SRC)/video/gop.c $(SRC)/airplay/keystream.c $(SRC)/cli/cli_proto.c $(SRC)/hid/arbiter.c $(SRC)/hid/pace.c $(SRC)/hid/click_guard.c $(SRC)/log/logring.c $(SRC)/airplay/mdns.c $(SRC)/airplay/audio.c $(SRC)/heard/heard.c $(SRC)/net/lan_lock.c $(SRC)/ui/sw_model.c $(SRC)/ui/sw_face.c $(SRC)/ui/sw_text.c $(SRC)/ui/ima_adpcm.c $(SRC)/ui/sw_power.c $(SRC)/ui/sw_warn.c
	$(CC) $(CFLAGS) -Istubs -I$(MBEDTLS)/include -o $@ $^ -L$(MBEDTLS)/lib -lmbedcrypto -lm
	./test
	$(MAKE) fleet
	$(MAKE) gopread
	$(MAKE) livebatch
	$(MAKE) airplay

# The fleet link's state machine (src/fleet): needs cJSON (apt libcjson-dev, brew cjson); ESP-IDF has its own.
CJSON := $(firstword $(wildcard $(BREW)/opt/cjson) /usr)
fleet: test_fleet.c $(SRC)/fleet/fleet.c $(SRC)/ui/sw_model.c
	$(CC) $(CFLAGS) -I$(CJSON)/include/cjson -o test_fleet $^ -L$(CJSON)/lib -lcjson
	./test_fleet

# The stored-video reader the fleet link uploads for `snap` (src/video/gop_read.c)
gopread: test_gop_read.c $(SRC)/video/gop_read.c $(SRC)/video/gop.c
	$(CC) $(CFLAGS) -o test_gop_read $^
	./test_gop_read

# The live feed's batches (src/video/live_batch.c)
livebatch: test_live_batch.c $(SRC)/video/live_batch.c $(SRC)/video/gop_read.c $(SRC)/video/gop.c
	$(CC) $(CFLAGS) -o test_live_batch $^
	./test_live_batch

# The AirPlay receiver's answers (src/airplay/handlers.c): GET /info with audio on and off, a session's log lines
airplay: test_airplay.c $(SRC)/airplay/handlers.c $(SRC)/airplay/mdns.c $(SRC)/bplist/bplist.c
	$(CC) $(CFLAGS) -Wno-unused-parameter -Istubs -o test_airplay $^
	./test_airplay

clean:
	rm -f test test_fleet test_gop_read test_live_batch test_airplay

.PHONY: clean fleet gopread livebatch airplay

.PHONY: check-hid
check-hid:
	mkdir -p ../build/tests
	$(CXX) -std=c++11 -Wall -Wextra -g -fsanitize=address,undefined -o ../build/tests/test_hid test_hid_keys.cpp
	../build/tests/test_hid
	python3 test_build_targets.py
	$(CXX) -std=c++11 -Wall -Wextra -g -fsanitize=address,undefined -o ../build/tests/test_ptr_mode test_ptr_mode.cpp
	../build/tests/test_ptr_mode
	$(CXX) -std=c++11 -Wall -Wextra -g -fsanitize=address,undefined -o ../build/tests/test_board_usb test_board_support.cpp ../hid_bridge/board_support.cpp
	../build/tests/test_board_usb
	$(CXX) -std=c++11 -Wall -Wextra -g -fsanitize=address,undefined -DHID_TRANSPORT_BLE=1 -o ../build/tests/test_board_ble test_board_support.cpp ../hid_bridge/board_support.cpp
	../build/tests/test_board_ble
	$(CXX) -std=c++11 -Wall -Wextra -g -fsanitize=address,undefined -DHID_DUAL=1 -DHID_TRANSPORT_BLE=1 -o ../build/tests/test_board_dual test_board_support.cpp ../hid_bridge/board_support.cpp
	../build/tests/test_board_dual
	$(CXX) -std=c++11 -Wall -Wextra -g -fsanitize=address,undefined -DHID_TRANSPORT_BLE=1 -DM5_STOPWATCH=1 -o ../build/tests/test_board_stopwatch test_board_support.cpp ../hid_bridge/board_support.cpp
	../build/tests/test_board_stopwatch
