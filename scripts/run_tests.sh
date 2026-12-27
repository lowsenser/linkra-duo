#!/usr/bin/env bash
# All host tests of the firmware logic (ASan/UBSan) and the web tests in one go.
# Used locally and by CI (.github/workflows/ci.yml).
#
#   scripts/run_tests.sh            host tests + web tests
#   scripts/run_tests.sh host       only host tests
#   scripts/run_tests.sh web        only web tests
#
# ArduinoJson headers: $ARDUINOJSON_SRC, else the PlatformIO copy in .pio/libdeps.
set -euo pipefail
cd "$(dirname "$0")/.."

what="${1:-all}"
CXX="${CXX:-c++}"
CXXFLAGS="${CXXFLAGS:--std=c++17 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined}"
AJ="${ARDUINOJSON_SRC:-.pio/libdeps/linkra-s3-breadboard/ArduinoJson/src}"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT

run() {   # name, then compiler arguments
    local name="$1"; shift
    echo "== $name"
    # shellcheck disable=SC2086
    $CXX $CXXFLAGS "$@" -o "$OUT/$name"
    "$OUT/$name"
}

if [[ "$what" == all || "$what" == host ]]; then
    if [[ ! -f "$AJ/ArduinoJson.h" ]]; then
        echo "ArduinoJson fehlt unter $AJ – erst 'pio run' oder ARDUINOJSON_SRC setzen." >&2
        exit 1
    fi
    run wmbus_test         -I src tests/wmbus_test.cpp src/rf/wmbus.cpp
    run rf_event_gate_test tests/rf_event_gate_test.cpp
    run ha_discovery_test  -I "$AJ" tests/ha_discovery_test.cpp src/integration/ha_discovery.cpp
    run auth_core_test     tests/auth_core_test.cpp src/auth/auth_core.cpp
    run update_logic_test  -I "$AJ" tests/update_logic_test.cpp src/core/update_logic.cpp
    run rf_logic_test      -I "$AJ" tests/rf_logic_test.cpp src/rf/rf_logic.cpp
    run rf_capture_test    tests/rf_capture_test.cpp src/rf/capture_logic.cpp
    run iq_logic_test      tests/iq_logic_test.cpp src/rf/iq_logic.cpp
    echo "== nexus_test"
    R=lib/rtl_433_ESP_433
    ${CC:-cc} -std=gnu11 -w -g -O1 -fsanitize=address,undefined -I "$R/include" tests/nexus_test.c \
        "$R"/src/rtl_433/devices/nexus.c "$R"/src/rtl_433/{bitbuffer,bit_util,data,decoder_util,abuf,list}.c -lm -o "$OUT/nexus_test"
    "$OUT/nexus_test"
    echo "== twin_sensor_test"
    ${CC:-cc} -std=gnu11 -w -g -O1 -fsanitize=address,undefined -I "$R/include" tests/twin_sensor_test.c \
        "$R"/src/rtl_433/devices/{nexus,bresser_3ch}.c \
        "$R"/src/rtl_433/{pulse_slicer,bitbuffer,bit_util,data,decoder_util,abuf,list}.c -lm -o "$OUT/twin_sensor_test"
    "$OUT/twin_sensor_test"
    run breadcrumb_test    tests/breadcrumb_test.cpp src/core/breadcrumb_logic.cpp
fi

if [[ "$what" == all || "$what" == web ]]; then
    echo "== web"
    (cd web && npm test --silent)
fi

echo "Alle Tests bestanden."
