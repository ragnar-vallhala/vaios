#!/usr/bin/env python3
"""
tools/kconfig.py — vaios Kconfig -> C header + CMake generator.

Adapted from NavHAL's tools/kconfig.py (same kconfiglib backend). Emits:

  --header-out   vaios_autoconf.h : one `#define <SYM> <val>` per Kconfig
                 symbol, UNPREFIXED so it matches the macros the kernel already
                 uses (HEAP_SIZE, MAX_TASK_PRIORITY, VAIOS_MODULE_PERF, ...).
                 Bools emit as explicit 0/1 (not undefined) so `#if SYM == 1`
                 style guards keep working; force-included into every TU.
  --cmake-out    config.cmake : `set(CONFIG_<SYM> ...)` cache vars, for module
                 gating / source selection in CMake.
  --menuconfig   interactive configuration.

The single .config this reads may be a UNIFIED config that also carries NavHAL's
CONFIG_DRV_* symbols; kconfiglib's load_config ignores symbols not defined in
vaios's Kconfig tree, so the extra NavHAL entries are harmless here (NavHAL's
own run consumes them). See docs/plan/KCONFIG_CONFIG_SYSTEM_PLAN.md.
"""
import os
import sys
import argparse

try:
    import kconfiglib
except ImportError:
    sys.stderr.write(
        "FATAL: python module 'kconfiglib' is required for vaios config "
        "generation.\n       Install it with: python3 -m pip install kconfiglib\n"
    )
    sys.exit(1)

# vaios's own top Kconfig (Kconfig.top: vaios + NavHAL + app), absolute. Used as the --kconfig default so a bare
# `kconfig.py --menuconfig` opens the vaios tree even when $srctree is exported
# for a NAVHAL build — kconfiglib resolves a *relative* top Kconfig against
# $srctree, which would otherwise open extern/NavHAL/Kconfig instead.
_VAIOS_KCONFIG = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "Kconfig.top")


_VAIOS_ROOT = os.path.dirname(os.path.realpath(_VAIOS_KCONFIG))


def parse_args():
    p = argparse.ArgumentParser(description="vaios Kconfig -> header/CMake generator")
    p.add_argument("--kconfig", default=_VAIOS_KCONFIG,
                   help="Path to the top Kconfig (default: the repo's vaios Kconfig)")
    # Required on purpose: a bare default (".config") silently wrote a repo-root
    # config that the build never reads. The build always passes an explicit
    # path (VAIOS_CONFIG); use the cmake `menuconfig` target rather than running
    # this by hand.
    p.add_argument("--config", required=True, help="Path to the .config file")
    p.add_argument("--header-out", default=None, help="Output vaios_autoconf.h")
    p.add_argument("--cmake-out", default=None, help="Output config.cmake")
    p.add_argument("--menuconfig", action="store_true", help="Interactive menuconfig")
    p.add_argument("--example-override", default=None,
                   help="Activate examples/Kconfig's EXAMPLE_<TOKEN> entry (fires "
                        "its selects) after loading .config. No-op if the example "
                        "has no entry. Mirrors NavHAL's --sample-override.")
    return p.parse_args()


# TUI colour theme (kconfiglib MENUCONFIG_STYLE syntax, layered on "default").
# Elements that should sit on the terminal's own background OMIT bg: entirely
# (an unset bg is curses -1 = the terminal default / transparent; "default" is
# NOT a valid colour name and warns). fg white + bold = high-contrast text.
# Bars/frames are a dark navy and the highlighted row a dark cyan (#RRGGBB is
# snapped to the nearest terminal colour); white text stays on every bar.
_DARK_BLUE = "#002347"   # headline / frame / input-field bars
_DARK_CYAN = "#004d4d"   # highlighted (selected) row
_MENUCONFIG_STYLE = " ".join((
    "default",                                    # inherit unset elements
    f"path=fg:white,bg:{_DARK_BLUE},bold",        # breadcrumb headline bar
    f"separator=fg:white,bg:{_DARK_BLUE},bold",   # the headline bars
    f"frame=fg:white,bg:{_DARK_BLUE},bold",       # dialog title bars
    "list=fg:white",                              # menu body on terminal bg
    "body=fg:white",                              # dialog body on terminal bg
    "help=fg:white",                              # bottom help pane
    "show-help=fg:white",                         # full help dialog text
    "text=fg:white",                              # text-box contents
    f"selection=fg:white,bg:{_DARK_CYAN},bold",   # highlighted row, white text
    f"inv-selection=fg:red,bg:{_DARK_CYAN},bold",
    "inv-list=fg:red",
    f"edit=fg:white,bg:{_DARK_BLUE}",             # input fields
    f"jump-edit=fg:white,bg:{_DARK_BLUE}",
))


def run_menuconfig(kconfig_file, config_file):
    try:
        from menuconfig import menuconfig
        os.environ["KCONFIG_CONFIG"] = config_file
        _normalize_kconfig_env()
        # Colour theme for the TUI (kconfiglib reads MENUCONFIG_STYLE): dark
        # navy headline bars over the terminal's own background, dark-cyan
        # selection, bright high-contrast text. setdefault so a user-exported
        # MENUCONFIG_STYLE still wins.
        os.environ.setdefault("MENUCONFIG_STYLE", _MENUCONFIG_STYLE)
        # menuconfig loads its starting values from this file (KCONFIG_CONFIG);
        # if it is missing, EVERY symbol opens at its default with no user
        # value -> shown as "(NEW)", and a save writes a fresh file here that
        # is disconnected from the build. Warn loudly instead of surprising.
        if not os.path.exists(config_file):
            print(f"WARNING: '{config_file}' does not exist — menuconfig will "
                  f"start from Kconfig defaults (every option shows '(NEW)') "
                  f"and save a new file here.\n"
                  f"         To edit the build config instead, pass "
                  f"--config <build-dir>/.config (or run the CMake "
                  f"'menuconfig' target).", file=sys.stderr)
        kb = kconfiglib.Kconfig(kconfig_file)
        menuconfig(kb)
        print("Configuration saved to", config_file)
    except ImportError:
        print("Error: 'kconfiglib' is required for menuconfig.", file=sys.stderr)
        sys.exit(1)


def apply_example_override(kb, token):
    """Activate examples/Kconfig's EXAMPLE_<TOKEN> choice entry so its `select`s
    cascade into the effective config. Applied AFTER load_config and transiently
    (never written back to .config), so the base .config stays a clean defconfig
    expansion while the example's feature closure is layered on for this build
    only. Mirrors NavHAL's --sample-override.

    Examples that need no non-default features have no EXAMPLE_ entry -> no-op."""
    token = (token or "").strip()
    if not token:
        return
    name = "EXAMPLE_" + token.upper()
    sym = kb.syms.get(name)
    if sym is None:
        return  # example has no examples/Kconfig entry; base config applies as-is
    sym.set_value("y")  # choice member -> becomes the choice selection; selects fire
    print(f"Example override: {name}=y (selects cascaded)")


def _normalize_kconfig_env():
    """Make Kconfig.top's `osource "$(NAVHAL_KCONFIG)"` / `"$(APP_KCONFIG)"` safe.

    Unset OR empty means "none": point it at os.devnull, an absolute path, so the
    osource reads an empty file. (An empty string expands to $srctree/, a
    directory, and kconfiglib fails with EISDIR.) A relative value is made
    absolute against the working directory, not $srctree. A directory or a file
    that does not exist is a configuration mistake: say which variable, rather
    than let kconfiglib report a path it built itself."""
    for var in ("NAVHAL_KCONFIG", "APP_KCONFIG"):
        val = os.environ.get(var, "")
        if not val:
            os.environ[var] = os.devnull
            continue
        if val == os.devnull:
            continue
        path = os.path.abspath(val)
        if os.path.isdir(path):
            sys.stderr.write(f"FATAL: {var} '{val}' is a directory; it must name "
                             f"a Kconfig file.\n")
            sys.exit(1)
        if not os.path.isfile(path):
            sys.stderr.write(f"FATAL: {var} '{val}' does not exist.\n")
            sys.exit(1)
        os.environ[var] = path


def load_kconfig(kconfig_path, config_path):
    os.environ["KCONFIG_CONFIG"] = config_path
    _normalize_kconfig_env()
    kb = kconfiglib.Kconfig(kconfig_path, warn=False)
    if os.path.exists(config_path):
        kb.load_config(config_path)  # ignores symbols not in this tree
        print(f"Loaded configuration from '{config_path}'")
    else:
        print(f"No .config at '{config_path}'; using Kconfig defaults.")
    return kb


def _kconfig_root(var):
    """Real dir of the Kconfig file named by env var <var>, or None when unset
    (or the /dev/null stub)."""
    kcfg = os.environ.get(var, "")
    if not kcfg or kcfg == os.devnull:
        return None
    return os.path.realpath(os.path.dirname(kcfg))


def _foreign_roots():
    """Dirs of the sourced Kconfig trees whose symbols are NOT vaios's: NavHAL's
    (they go to navhal_target.h) and the consumer app's (nav's app header)."""
    return [r for r in (_kconfig_root("NAVHAL_KCONFIG"),
                        _kconfig_root("APP_KCONFIG")) if r]


def _under(path, root):
    return path == root or path.startswith(root.rstrip(os.sep) + os.sep)


def _is_vaios_sym(sym, foreign_roots, srctree):
    """True if the symbol has any definition site owned by vaios. When NavHAL or
    an app Kconfig is sourced, kb.unique_defined_syms also holds their symbols;
    those belong in navhal_target.h / the app's own header, NOT unprefixed in
    vaios's outputs. A file is owned by the innermost root containing it, among
    the foreign roots and vaios's own dir: the trees nest (NavHAL under
    vaios/extern, vaios under <app>/.nav/deps), so a plain "under a foreign
    root" test would misclassify. A file under none of them counts as vaios's.
    NavHAL symbols carry $srctree-relative filenames, vaios's/the app's absolute
    ones: resolve all to real paths before comparing. A vaios symbol merely
    extended in the app still has its vaios definition site, so it stays vaios's."""
    if not foreign_roots:
        return True
    for node in sym.nodes:
        fn = node.filename or ""
        absfn = os.path.realpath(
            fn if os.path.isabs(fn) else os.path.join(srctree, fn))
        best = _VAIOS_ROOT
        best_len = len(best) if _under(absfn, best) else -1
        for r in foreign_roots:
            if _under(absfn, r) and len(r) > best_len:
                best, best_len = r, len(r)
        if best == _VAIOS_ROOT:
            return True  # a vaios definition site
    return False


def _emit_define(f, name, sym):
    """Write one `#ifndef/#define/#endif` for <name> in the kernel's own
    spelling. The #ifndef guard yields to a command-line -D (CMake still owns
    the module macros during migration) and to vaios_app_config.h overrides,
    giving precedence: -D  >  Kconfig(this header)  >  static default header.
    Bools emit explicit 0/1 (not undefined) so `#if SYM == 1` guards work."""
    val = sym.str_value
    if sym.type in (kconfiglib.BOOL, kconfiglib.TRISTATE):
        out = f"{1 if val == 'y' else 0}"
    elif sym.type == kconfiglib.STRING:
        out = f'"{val}"'
    else:  # INT / HEX — emit verbatim (hex keeps its 0x form)
        if val == "":
            return
        out = val
    f.write(f"#ifndef {name}\n#define {name} {out}\n#endif\n")


def generate_header(kb, output_path):
    os.makedirs(os.path.dirname(os.path.abspath(output_path)), exist_ok=True)
    with open(output_path, "w") as f:
        f.write("/* Automatically generated by tools/kconfig.py. DO NOT EDIT. */\n")
        f.write("/* Source: vaios Kconfig + .config */\n\n")
        f.write("#ifndef VAIOS_AUTOCONF_H\n#define VAIOS_AUTOCONF_H\n\n")
        nav, src = _foreign_roots(), os.environ.get("srctree", "")
        for sym in kb.unique_defined_syms:
            if sym.name and _is_vaios_sym(sym, nav, src):
                _emit_define(f, sym.name, sym)
        f.write("\n#endif /* VAIOS_AUTOCONF_H */\n")


def generate_cmake(kb, output_path):
    os.makedirs(os.path.dirname(os.path.abspath(output_path)), exist_ok=True)
    with open(output_path, "w") as f:
        f.write("# Automatically generated by tools/kconfig.py. DO NOT EDIT.\n\n")
        nav, src = _foreign_roots(), os.environ.get("srctree", "")
        for sym in kb.unique_defined_syms:
            if not sym.name or not _is_vaios_sym(sym, nav, src):
                continue
            key = f"CONFIG_{sym.name}"
            val = sym.str_value
            if sym.type in (kconfiglib.BOOL, kconfiglib.TRISTATE):
                f.write(f'set({key} {"ON" if val == "y" else "OFF"} CACHE INTERNAL "")\n')
            elif sym.type == kconfiglib.STRING:
                f.write(f'set({key} "{val}" CACHE INTERNAL "")\n')
            elif val != "":
                f.write(f'set({key} {val} CACHE INTERNAL "")\n')


def main():
    args = parse_args()
    if args.menuconfig:
        run_menuconfig(args.kconfig, args.config)
        if not args.header_out and not args.cmake_out:
            return
    if not args.header_out and not args.cmake_out:
        print("No output paths specified.")
        return
    kb = load_kconfig(args.kconfig, args.config)
    apply_example_override(kb, args.example_override)
    if args.header_out:
        print(f"Generating C header -> '{args.header_out}'")
        generate_header(kb, args.header_out)
    if args.cmake_out:
        print(f"Generating CMake config -> '{args.cmake_out}'")
        generate_cmake(kb, args.cmake_out)
    print("vaios Kconfig generation complete.")


if __name__ == "__main__":
    main()
