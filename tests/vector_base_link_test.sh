#!/bin/sh
# Links a tiny ARM object with the REAL NavHAL board scripts (flat linker.ld and
# the bootloader slot boot/app.ld) plus vaios's vector_base.ld, and checks that
# __vaios_vector_base is where .isr_vector landed at each origin, that it equals
# the flash origin, and that a misaligned table fails the link.
#   usage: vector_base_link_test.sh <vaios-root>     (exit 77 = skipped)
set -eu
root=${1:?vaios root}
navhal=$root/extern/NavHAL
gcc=${ARM_GCC:-arm-none-eabi-gcc}
nm=${ARM_NM:-arm-none-eabi-nm}
command -v "$gcc" >/dev/null 2>&1 || { echo "skip: no $gcc"; exit 77; }
board=$navhal/src/board/nucleo_f401re
[ -f "$board/boot/app.ld" ] || { echo "skip: NavHAL has no boot/app.ld"; exit 77; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cat >"$tmp/t.s" <<'ASM'
  .syntax unified
  .section .isr_vector,"a"
  .align 2
  .word 0x20018000, reset
  .space 0x1c0
  .text
  .thumb_func
  .global reset
reset: b reset
ASM
"$gcc" -mcpu=cortex-m4 -mthumb -c "$tmp/t.s" -o "$tmp/t.o"

link() { # <board script> <out>
  "$gcc" -mcpu=cortex-m4 -mthumb -nostdlib -nostartfiles -Wl,--entry=reset \
    -T "$1" -L "$navhal/src/arch/armv7e-m/link" \
    -T "$root/portable/armv7e-m/vector_base.ld" "$tmp/t.o" -o "$2"
}
sym() { "$nm" "$1" | awk '$3=="__vaios_vector_base"{print $1}'; }

fail=0
check() { # <name> <script> <expected hex>
  link "$2" "$tmp/$1.elf" || { echo "FAIL $1: link"; fail=1; return; }
  got=$(sym "$tmp/$1.elf")
  if [ "$got" = "$3" ]; then echo "ok   $1: __vaios_vector_base=0x$got"
  else echo "FAIL $1: __vaios_vector_base=0x$got want 0x$3"; fail=1; fi
}
check flat "$board/linker.ld" 08000000
check slot "$board/boot/app.ld" 08020200

# A slot origin that is not 512-byte aligned must be refused at link time.
sed 's/0x08020200/0x08020100/' "$board/boot/app.ld" >"$tmp/bad.ld"
if link "$tmp/bad.ld" "$tmp/bad.elf" 2>/dev/null; then
  echo "FAIL misaligned: link succeeded"; fail=1
else echo "ok   misaligned: link refused"; fi
exit $fail
