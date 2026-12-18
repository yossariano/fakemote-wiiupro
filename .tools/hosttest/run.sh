#!/bin/bash
# Host tests of source/bt_ds4.c and source/input_device.c with ASan/UBSan
set -e
cd "$(dirname "$0")"
R=../..
clang -g -O1 -std=gnu11 -Wall -Wno-c23-extensions -fsanitize=address,undefined -fno-sanitize-recover=undefined \
  -I$R/include -I$R/embedded-game-controller/embedded-game-controller -I$R/embedded-game-controller/cios-lib \
  -DBT_DS4_TEST_TONE -DFAKEMOTE_DS4_SPEAKER test.c $R/source/bt_ds4.c $R/source/sbc_enc.c -lz -o test
./test
clang -g -O1 -std=gnu11 -Wall -Wno-c23-extensions -fsanitize=address,undefined -fno-sanitize-recover=undefined \
  -I$R/include -I$R/embedded-game-controller/embedded-game-controller -I$R/embedded-game-controller/cios-lib \
  pro_test.c $R/source/bt_ds4.c $R/source/sbc_enc.c -o pro_test
./pro_test
clang -g -O1 -std=gnu11 -Wall -Wno-c23-extensions -fsanitize=address,undefined -fno-sanitize-recover=undefined \
  -I$R/include -I$R/embedded-game-controller/embedded-game-controller -I$R/embedded-game-controller/cios-lib \
  input_test.c $R/source/input_device.c $R/source/button_map.c -o input_test
./input_test
clang -g -O1 -std=gnu11 -Wall -Wno-c23-extensions -Wno-implicit-enum-enum-cast -Wno-unused-function \
  -fsanitize=address,undefined -fno-sanitize-recover=undefined \
  -D__packed='__attribute__((packed))' -D'le16toh(x)=(x)' -D'htole16(x)=(x)' -include stddef.h \
  -I$R/include -I$R/embedded-game-controller/embedded-game-controller -I$R/embedded-game-controller/cios-lib \
  sync_test.c $R/source/fake_wiimote.c $R/source/fake_wiimote_mgr.c $R/source/hci_state.c \
  $R/source/injmessage.c $R/source/wiimote_crypto.c $R/source/button_map.c -o sync_test
./sync_test
clang -g -O1 -std=gnu11 -Wall -Wno-c23-extensions -fsanitize=address,undefined -fno-sanitize-recover=undefined \
  -I$R/include -I$R/embedded-game-controller/embedded-game-controller -I$R/embedded-game-controller/cios-lib \
  conf_test.c $R/source/conf.c -o conf_test
./conf_test
