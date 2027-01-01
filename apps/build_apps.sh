#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
OUT_DIR="$ROOT_DIR/storage_img"
mkdir -p "$OUT_DIR"

export IDF_PATH="${IDF_PATH:-/Users/n/esp/esp-idf-5.5.6}"
export IDF_PYTHON_ENV_PATH="${IDF_PYTHON_ENV_PATH:-/Users/n/.espressif/python_env/idf5.5_py3.9_env}"
export PATH="$IDF_PYTHON_ENV_PATH/bin:$PATH"
# Find riscv32-esp-elf-gcc from ESP-IDF tools
CC="$(find /Users/n/.espressif/tools/riscv32-esp-elf -name riscv32-esp-elf-gcc -type f 2>/dev/null | head -n 1)"
READELF="${CC%-gcc}-readelf"
STRIP="${CC%-gcc}-strip"

if [[ -z "${CC:-}" ]]; then
    echo "ERROR: riscv32-esp-elf-gcc not found!" >&2
    exit 1
fi

CFLAGS=(
    -march=rv32imc_zicsr_zifencei
    -mabi=ilp32
    -Os
    -fPIC
    -fvisibility=hidden
    -ffunction-sections
    -fdata-sections
    -Wall -Wextra -Wno-unused-parameter
    -I"$ROOT_DIR/main"
    -I"$IDF_PATH/components/esp_rom/include"
    -I"$IDF_PATH/components/esp_rom/esp32c3/include"
    -I"$IDF_PATH/components/esp_rom/esp32c3"
)

LDFLAGS=(
    -shared
    -nostartfiles
    -nodefaultlibs
    -Wl,--hash-style=sysv
    -Wl,-Bsymbolic
    -Wl,--gc-sections
    -Wl,-e,folo_app_main
    -Wl,-z,max-page-size=16
)

build_elf() {
    local name="$1"
    local src="$2"
    echo "Building ${name}.elf with $CC ..."
    rm -f "$OUT_DIR/${name}.elf"
    "$CC" "${CFLAGS[@]}" "${LDFLAGS[@]}" -o "$OUT_DIR/${name}.elf" "$src"
    "$STRIP" --strip-unneeded "$OUT_DIR/${name}.elf"
    ls -lh "$OUT_DIR/${name}.elf"
    echo "=== ${name}.elf Undefined External Symbols ==="
    "$READELF" --dyn-syms -W "$OUT_DIR/${name}.elf" | grep " UND " || true
    echo "=== ${name}.elf Relocations ==="
    "$READELF" -rW "$OUT_DIR/${name}.elf" | head -n 30
}

rm -f "$OUT_DIR/m5code.elf"
build_elf "M5CODE"  "$ROOT_DIR/apps/m5code/m5code.c"
build_elf "GALLERY" "$ROOT_DIR/apps/gallery/gallery.c"
build_elf "TIMER"   "$ROOT_DIR/apps/timer/timer.c"
