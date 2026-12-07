#!/usr/bin/env bash
# Build Zephyr samples/hello_world for the cluster testbench.
# The image is the upstream qemu_riscv64 board with a 2 MiB SRAM overlay.
# It is not the SMC Zephyr port: that port needs CLINT, PLIC, UART and the
# SMC register map, which this cluster does not implement.
#
# Run this file. Do not source it: a failing check calls exit, which closes
# the interactive shell that sourced the script.
if [[ "${BASH_SOURCE[0]}" != "$0" ]]; then
  echo "error: run ${BASH_SOURCE[0]}, do not source it" >&2
  return 1
fi
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ZEPHYR_BASE="${ZEPHYR_BASE:-/localdev/pdroy/zephyr-4.3.0}"
VENV="${ZEPHYR_VENV:-/tmp/zephyr-venv}"
TOOLS="${ZEPHYR_TOOLS:-/tmp/tools/bin}"
CROSS="${CROSS_COMPILE:-/home/pdroy/.local/bin/riscv64-unknown-elf-}"

[[ -d "$ZEPHYR_BASE/samples/hello_world" ]] || {
  echo "error: ZEPHYR_BASE ($ZEPHYR_BASE) does not contain samples/hello_world" >&2
  exit 1
}
[[ -x "${CROSS}gcc" ]] || { echo "error: ${CROSS}gcc not found" >&2; exit 1; }
[[ -x "$VENV/bin/python" ]] || { echo "error: venv $VENV is missing" >&2; exit 1; }
[[ -x "$TOOLS/dtc" && -x "$TOOLS/gperf" ]] || {
  echo "error: dtc and gperf must be on $TOOLS" >&2
  exit 1
}

export PATH="$VENV/bin:$TOOLS:$PATH"
export ZEPHYR_BASE
export ZEPHYR_TOOLCHAIN_VARIANT=cross-compile
export CROSS_COMPILE="$CROSS"

if [[ ! -d "$ZEPHYR_BASE/.west" && ! -d /tmp/.west ]]; then
  (cd "$ZEPHYR_BASE" && west init -l .)
fi

# GCC 8 accepts rv64imac but rejects the _zicsr/_zifencei march suffix.
# On that compiler those instructions are already part of the base ISA.
if ! "${CROSS}gcc" -march=rv64imac_zicsr_zifencei -x c -c /dev/null -o /dev/null >/dev/null 2>&1; then
  echo "note: toolchain has no zicsr march suffix; building as rv64imac"
  sed -i '/string(CONCAT riscv_march ${riscv_march} "_zicsr")/d; /string(CONCAT riscv_march ${riscv_march} "_zifencei")/d' \
    "$ZEPHYR_BASE/cmake/compiler/gcc/target_riscv.cmake"
fi

BDIR="$HERE/build"
cmake -G "Unix Makefiles" -S "$ZEPHYR_BASE/samples/hello_world" -B "$BDIR" \
  -DBOARD=qemu_riscv64 \
  -DEXTRA_DTC_OVERLAY_FILE="$HERE/ram.overlay" \
  -DEXTRA_CONF_FILE="$HERE/hello.conf"
cmake --build "$BDIR" -j"$(nproc)"
echo "ELF $BDIR/zephyr/zephyr.elf"
