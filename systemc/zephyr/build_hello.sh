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

# Auto-detect paths from environment or PATH when not explicitly set.
VENV="${ZEPHYR_VENV:-${VIRTUAL_ENV:-}}"
if [[ -z "$VENV" ]] && command -v west >/dev/null 2>&1; then
  VENV="$(cd "$(dirname "$(command -v west)")/.." && pwd)"
fi

TOOLS="${ZEPHYR_TOOLS:-}"
if [[ -z "$TOOLS" ]] && command -v dtc >/dev/null 2>&1; then
  TOOLS="$(dirname "$(command -v dtc)")"
fi

CROSS="${CROSS_COMPILE:-}"
if [[ -z "$CROSS" ]] && command -v riscv64-unknown-elf-gcc >/dev/null 2>&1; then
  CROSS="$(command -v riscv64-unknown-elf-gcc)"
  CROSS="${CROSS%gcc}"
fi

ZEPHYR_BASE="${ZEPHYR_BASE:-}"
if [[ -z "$ZEPHYR_BASE" ]] && command -v west >/dev/null 2>&1; then
  TOPDIR="$(west topdir 2>/dev/null || true)"
  if [[ -n "$TOPDIR" && -d "$TOPDIR/zephyr" ]]; then
    ZEPHYR_BASE="$TOPDIR/zephyr"
  fi
fi

[[ -n "$ZEPHYR_BASE" && -d "$ZEPHYR_BASE/samples/hello_world" ]] || {
  echo "error: ZEPHYR_BASE (${ZEPHYR_BASE:-unset}) does not contain samples/hello_world; export ZEPHYR_BASE=/path/to/zephyr" >&2
  exit 1
}
[[ -n "$CROSS" && -x "${CROSS}gcc" ]] || {
  echo "error: ${CROSS:-riscv64-unknown-elf-}gcc not found; export CROSS_COMPILE=/path/to/riscv64-unknown-elf- or add it to PATH" >&2
  exit 1
}
[[ -n "$VENV" && -x "$VENV/bin/python" ]] || {
  echo "error: Zephyr Python venv (${VENV:-unset}) is missing; export ZEPHYR_VENV=/path/to/zephyr-venv or activate it" >&2
  exit 1
}
[[ -n "$TOOLS" && -x "$TOOLS/dtc" && -x "$TOOLS/gperf" ]] || {
  echo "error: dtc and gperf not found in ${TOOLS:-PATH}; export ZEPHYR_TOOLS=/path/to/tools/bin or add them to PATH" >&2
  exit 1
}

export PATH="$VENV/bin:$TOOLS:$PATH"
export ZEPHYR_BASE
export ZEPHYR_TOOLCHAIN_VARIANT=cross-compile
export CROSS_COMPILE="$CROSS"

if [[ ! -d "$ZEPHYR_BASE/.west" ]]; then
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
