#!/bin/sh
# Links a tiny ARM object with the REAL NavHAL board scripts (flat linker.ld and
# the bootloader slot boot/app.ld) plus vaios's vector_base.ld, and checks that
# __vaios_vector_base is where .isr_vector landed at each origin, that it equals
# the flash origin, and that a misaligned table fails the link. Also the weak
# reference port_hw.c makes to it: an image linked WITHOUT the fragment must
# still link, with the reference resolving to 0 (which v_port_vector_base
# refuses, so the NULL guard is skipped), and WITH it to the table address.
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

# The reference as port_hw.c declares it, stored where its value can be read back
# from the linked image: a relocation against the symbol, resolved by the linker.
cat >"$tmp/w.c" <<'C'
extern const char __vaios_vector_base[] __attribute__((weak));
__attribute__((section(".vbtest"), used))
const unsigned long g_vector_base_seen = (unsigned long)__vaios_vector_base;
C
"$gcc" -mcpu=cortex-m4 -mthumb -c "$tmp/w.c" -o "$tmp/w.o"
objdump=${ARM_OBJDUMP:-arm-none-eabi-objdump}
seen() { # <elf> -> the stored word as 8 hex digits (big-endian order)
  "$objdump" -s -j .vbtest "$1" | awk '/^ [0-9a-f]+ /{print $2}' | head -1 |
    sed 's/\(..\)\(..\)\(..\)\(..\)/\4\3\2\1/'
}
wlink() { # <out> [fragment]
  out=$1; shift
  "$gcc" -mcpu=cortex-m4 -mthumb -nostdlib -nostartfiles -Wl,--entry=reset \
    -T "$board/linker.ld" -L "$navhal/src/arch/armv7e-m/link" "$@" \
    "$tmp/t.o" "$tmp/w.o" -o "$out"
}
if wlink "$tmp/nofrag.elf"; then
  got=$(seen "$tmp/nofrag.elf")
  if [ "$got" = "00000000" ]; then echo "ok   no fragment: links, reference is 0x$got (guard skipped)"
  else echo "FAIL no fragment: reference is 0x$got want 0x00000000"; fail=1; fi
else echo "FAIL no fragment: link failed (the reference must be weak)"; fail=1; fi
if wlink "$tmp/frag.elf" -T "$root/portable/armv7e-m/vector_base.ld"; then
  got=$(seen "$tmp/frag.elf")
  if [ "$got" = "08000000" ]; then echo "ok   fragment: reference is 0x$got"
  else echo "FAIL fragment: reference is 0x$got want 0x08000000"; fail=1; fi
else echo "FAIL fragment: link failed"; fail=1; fi
# A strong (non-weak) reference is what a consumer used to hit: undefined at link.
cat >"$tmp/s.c" <<'C'
extern const char __vaios_vector_base[];
const unsigned long g_strong = (unsigned long)__vaios_vector_base;
C
"$gcc" -mcpu=cortex-m4 -mthumb -c "$tmp/s.c" -o "$tmp/s.o"
if "$gcc" -mcpu=cortex-m4 -mthumb -nostdlib -nostartfiles -Wl,--entry=reset \
     -T "$board/linker.ld" -L "$navhal/src/arch/armv7e-m/link" \
     "$tmp/t.o" "$tmp/s.o" -o "$tmp/strong.elf" 2>/dev/null; then
  echo "FAIL control: a strong reference linked without the symbol"; fail=1
else echo "ok   control: a strong reference without the symbol is a link error"; fi
exit $fail
