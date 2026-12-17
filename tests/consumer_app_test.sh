#!/bin/sh
# Builds tests/consumer_app, a firmware project that uses vaios the way a nav
# app does (its own project and executable, an app Kconfig, the board's linker
# script), against this checkout, and checks what a consumer relies on:
#
#   - VAIOS_APP_KCONFIG: empty, relative, absolute and the two mistakes (a
#     directory, a missing file; each must stop configure with a message naming
#     the variable, not a kconfiglib EISDIR).
#   - __vaios_vector_base reaches the image: from linking the vaios target; from
#     the app's own linker script; and not at all (the link must still succeed,
#     since the reference is weak, and vaios skips the NULL guard and says so).
#
#   usage: consumer_app_test.sh <vaios-root> [work-dir]     (exit 77 = skipped)
set -u
root=${1:?vaios root}
work=${2:-$(mktemp -d)}
gcc=${ARM_GCC:-arm-none-eabi-gcc}
nm=${ARM_NM:-arm-none-eabi-nm}
objdump=${ARM_OBJDUMP:-arm-none-eabi-objdump}
for t in "$gcc" "$nm" "$objdump" cmake python3; do
  command -v "$t" >/dev/null 2>&1 || { echo "skip: no $t"; exit 77; }
done
[ -f "$root/extern/NavHAL/CMakeLists.txt" ] || { echo "skip: NavHAL submodule not checked out"; exit 77; }
src=$root/tests/consumer_app
mkdir -p "$work"
fail=0
ok()  { echo "ok   $*"; }
bad() { echo "FAIL $*"; fail=1; }

configure() { # <dir> <args...>
  d=$1; shift
  cmake -S "$src" -B "$d" -DVAIOS_ROOT="$root" "$@" >"$d.log" 2>&1
}

# --- VAIOS_APP_KCONFIG ------------------------------------------------------
# Configure must succeed for: the default (the fixture's Kconfig), an absolute
# path, a path relative to the consumer's top source dir, and empty (no app tree).
configure "$work/k_abs" -DVAIOS_APP_KCONFIG:FILEPATH="$src/Kconfig" \
  && ok "VAIOS_APP_KCONFIG absolute" || { bad "VAIOS_APP_KCONFIG absolute"; tail -5 "$work/k_abs.log"; }
configure "$work/k_rel" -DVAIOS_APP_KCONFIG:STRING=Kconfig \
  && ok "VAIOS_APP_KCONFIG relative to the consumer's source dir" \
  || { bad "VAIOS_APP_KCONFIG relative"; tail -5 "$work/k_rel.log"; }
configure "$work/k_none" -DVAIOS_APP_KCONFIG:STRING= \
  && ok "VAIOS_APP_KCONFIG empty means none" || { bad "VAIOS_APP_KCONFIG empty"; tail -5 "$work/k_none.log"; }

# The path is really read: an app Kconfig that is broken must break the configure.
mkdir -p "$work/broken"; echo "this is not kconfig" >"$work/broken/Kconfig"
if configure "$work/k_read" -DVAIOS_APP_KCONFIG:FILEPATH="$work/broken/Kconfig"; then
  bad "the app Kconfig is not read (a broken one configured fine)"
else ok "the app Kconfig is read (a broken one stops configure)"; fi

refused() { # <name> <expected text> <args...>
  n=$1; want=$2; shift 2
  if configure "$work/$n" "$@"; then bad "$n: configure succeeded"
  elif tr '\n' ' ' <"$work/$n.log" | tr -s ' ' >"$work/$n.flat"; \
       grep -q "VAIOS_APP_KCONFIG" "$work/$n.flat" && grep -q "$want" "$work/$n.flat" \
       && ! grep -q EISDIR "$work/$n.log"; then ok "$n: refused, naming VAIOS_APP_KCONFIG"
  else bad "$n: wrong failure"; tail -8 "$work/$n.log"; fi
}
refused k_dir "is a directory" -DVAIOS_APP_KCONFIG:STRING="$src"
refused k_missing "does not exist" -DVAIOS_APP_KCONFIG:STRING="$src/nope.Kconfig"

# --- the vector table address ----------------------------------------------
b=$work/build
isr_addr() { "$objdump" -h "$1" | awk '$2==".isr_vector"{print $4}'; }
sym() { "$nm" "$1" | awk '$3=="__vaios_vector_base"{print $1}'; }

for mode in auto own none; do
  if ! configure "$b" -DAPP_LD=$mode; then
    bad "$mode: configure"; tail -5 "$b.log"; continue
  fi
  if ! cmake --build "$b" -j4 >"$b.$mode.build.log" 2>&1; then
    bad "$mode: link failed"; grep -m3 -i "error\|undefined" "$b.$mode.build.log"; continue
  fi
  got=$(sym "$b/app"); isr=$(isr_addr "$b/app")
  case $mode in
    auto|own)
      if [ -n "$got" ] && [ "$got" = "$isr" ]; then
        ok "$mode: __vaios_vector_base=0x$got is .isr_vector"
      else bad "$mode: __vaios_vector_base='$got' .isr_vector='$isr'"; fi ;;
    none)
      if [ -z "$got" ]; then
        ok "none: links with the symbol undefined (weak), image has no definition"
      else bad "none: symbol unexpectedly defined (0x$got)"; fi ;;
  esac
done
[ "$work" = "${2:-}" ] || rm -rf "$work"
exit $fail
