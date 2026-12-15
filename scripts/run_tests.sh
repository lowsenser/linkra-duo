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
    run breadcrumb_test    tests/breadcrumb_test.cpp src/core/breadcrumb_logic.cpp
fi

if [[ "$what" == all || "$what" == web ]]; then
    echo "== web"
    (cd web && npm test --silent)
fi

echo "Alle Tests bestanden."
