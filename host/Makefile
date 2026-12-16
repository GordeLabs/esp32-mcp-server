# Builds the host simulator from the same core sources as the firmware.
CJSON_URL = https://raw.githubusercontent.com/DaveGamble/cJSON/v1.7.18
CORE = ../firmware/main/core
CFLAGS ?= -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -fsanitize=address,undefined
CFLAGS += -I$(CORE) -Ithird_party -I.

SRC = main.c hal_fake.c $(CORE)/config.c $(CORE)/device.c $(CORE)/mcp.c $(CORE)/parts.c third_party/cJSON.c

esp32-mcp-sim: $(SRC) third_party/cJSON.h
	$(CC) $(CFLAGS) -o $@ $(SRC) -lm

third_party/cJSON.h third_party/cJSON.c:
	mkdir -p third_party
	curl -fsSL $(CJSON_URL)/cJSON.c -o third_party/cJSON.c
	curl -fsSL $(CJSON_URL)/cJSON.h -o third_party/cJSON.h

clean:
	rm -f esp32-mcp-sim

.PHONY: clean
