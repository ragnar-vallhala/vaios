#!/usr/bin/env python3
"""Host test: which Kconfig symbols tools/kconfig.py puts in vaios_autoconf.h.

When NavHAL's or a consumer app's Kconfig is sourced into vaios's tree, their
symbols must stay out of vaios's header (NavHAL has navhal_target.h, the app its
own), while a vaios symbol the app merely extends must stay in. A file belongs
to the innermost of vaios's dir, NavHAL's dir and the app's dir, and the trees
nest: NavHAL under vaios/extern, vaios under <app>/.nav/deps. This builds that
nesting in a temp dir (a copy of vaios's Kconfig files and kconfig.py, so the
script's own root is the nested one) with stub NavHAL and app Kconfigs, and
checks the header, plus the same with NavHAL reached through a symlink.

Needs kconfiglib (the same Python the build uses). No NavHAL checkout needed.
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KCONFIGS = ["Kconfig", "Kconfig.top", "examples/Kconfig",
            "portable/armv7e-m/Kconfig", "portable/host/Kconfig"]

# A vaios symbol (defined in vaios's Kconfig) that the app extends.
EXTENDED = "VAIOS_MODULE_SHELL"
APP_ONLY = "MYAPP_ONLY_FEATURE"
NAVHAL_ONLY = "NAVHAL_ONLY_FEATURE"

APP_PLAIN = f"config {APP_ONLY}\n\tbool \"app only\"\n\tdefault y\n"
# Same, and also adds a second definition site to a vaios symbol.
APP_EXTENDS = APP_PLAIN + f"\nconfig {EXTENDED}\n\tdefault y if {APP_ONLY}\n"
NAVHAL_STUB = f"config {NAVHAL_ONLY}\n\tbool \"navhal only\"\n\tdefault y\n"

failures = []


def check(cond, what):
    print(("  ok    " if cond else "  FAIL  ") + what)
    if not cond:
        failures.append(what)


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def make_nested_vaios(dest):
    for rel in KCONFIGS:
        if not os.path.exists(os.path.join(ROOT, rel)):
            continue  # Kconfig.top only exists once the top file is split out
        os.makedirs(os.path.dirname(os.path.join(dest, rel)), exist_ok=True)
        shutil.copy(os.path.join(ROOT, rel), os.path.join(dest, rel))
    os.makedirs(os.path.join(dest, "tools"))
    shutil.copy(os.path.join(ROOT, "tools", "kconfig.py"),
                os.path.join(dest, "tools", "kconfig.py"))


def run(tmp, vaios, name, navhal_dir=None, app_kconfig=None, raw_env=None,
        check_rc=True):
    """Run the nested kconfig.py the way the build does; return the header text."""
    env = dict(os.environ)
    for var in ("NAVHAL_KCONFIG", "APP_KCONFIG", "srctree"):
        env.pop(var, None)
    if navhal_dir:
        env["NAVHAL_KCONFIG"] = os.path.join(navhal_dir, "Kconfig")
        env["srctree"] = navhal_dir
    if app_kconfig:
        env["APP_KCONFIG"] = app_kconfig
    env.update(raw_env or {})
    header = os.path.join(tmp, name + ".h")
    res = subprocess.run(
        [sys.executable, os.path.join(vaios, "tools", "kconfig.py"),
         "--config", os.path.join(tmp, name + ".config"),
         "--header-out", header],
        env=env, check=check_rc, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, text=True)
    if not check_rc:
        return res
    with open(header) as f:
        return f.read()


def defines(text, sym):
    return f"#define {sym} " in text


def main():
    if shutil.which(sys.executable) is None:
        print("no python?")
        return 2
    try:
        import kconfiglib  # noqa: F401
    except ImportError:
        print("kconfiglib is not installed; install it (pip install kconfiglib)")
        return 2

    with tempfile.TemporaryDirectory(prefix="vaios_kconfig_attr_") as tmp:
        app = os.path.join(tmp, "app")
        vaios = os.path.join(app, ".nav", "deps", "vaios")
        navhal = os.path.join(vaios, "extern", "NavHAL")
        make_nested_vaios(vaios)
        write(os.path.join(navhal, "Kconfig"), NAVHAL_STUB)
        write(os.path.join(app, "Kconfig"), APP_EXTENDS)
        plain = os.path.join(tmp, "app_plain", "Kconfig")
        write(plain, APP_PLAIN)

        print("nested: app/.nav/deps/vaios/extern/NavHAL")
        base = run(tmp, vaios, "base", navhal_dir=navhal)
        check(defines(base, EXTENDED), f"no app: vaios symbol {EXTENDED} is emitted")
        check(not defines(base, NAVHAL_ONLY), "no app: NavHAL symbol is not emitted")

        withapp = run(tmp, vaios, "with_app", navhal_dir=navhal,
                      app_kconfig=os.path.join(app, "Kconfig"))
        check(not defines(withapp, APP_ONLY), "app-only symbol is not emitted")
        check(defines(withapp, EXTENDED),
              f"a vaios symbol the app extends ({EXTENDED}) is still emitted")
        check(not defines(withapp, NAVHAL_ONLY), "NavHAL symbol is not emitted")

        # An app that only adds its own symbols must not change vaios's output.
        plainapp = run(tmp, vaios, "plain_app", navhal_dir=navhal,
                       app_kconfig=plain)
        check(plainapp == base,
              "an app that adds only its own symbols leaves the header byte-identical")

        print("standalone (no NavHAL):")
        solo = run(tmp, vaios, "solo")
        soloapp = run(tmp, vaios, "solo_app", app_kconfig=plain)
        check(defines(solo, EXTENDED), "no NavHAL, no app: vaios symbols are emitted")
        check(soloapp == solo,
              "no NavHAL, plain app: header byte-identical to no app")

        print("NavHAL reached through a symlink:")
        real = os.path.join(tmp, "elsewhere", "NavHAL")
        write(os.path.join(real, "Kconfig"), NAVHAL_STUB)
        shutil.rmtree(navhal)
        os.symlink(real, navhal)
        linked = run(tmp, vaios, "linked", navhal_dir=navhal,
                     app_kconfig=os.path.join(app, "Kconfig"))
        check(not defines(linked, NAVHAL_ONLY),
              "symlinked NavHAL symbol is not emitted")
        check(not defines(linked, APP_ONLY), "app-only symbol is not emitted")
        check(defines(linked, EXTENDED), f"{EXTENDED} is still emitted")


        print("the env vars as a caller can leave them:")
        # Empty means none, exactly like unset: an empty string would otherwise
        # expand to $srctree/ (a directory) and kconfiglib would fail with EISDIR.
        for var, kw, ref in (("APP_KCONFIG", {"navhal_dir": navhal}, base),
                             ("NAVHAL_KCONFIG", {}, solo)):
            r = run(tmp, vaios, "empty_" + var, raw_env={var: ""}, check_rc=False,
                    **kw)
            out = ""
            if r.returncode == 0:
                with open(os.path.join(tmp, "empty_" + var + ".h")) as f:
                    out = f.read()
            check(r.returncode == 0 and out == ref, f"{var}='' is the same as unset"
                  + ("" if r.returncode == 0
                     else ": " + r.stderr.strip().splitlines()[-1][:120]))
        # A relative path is taken against the working directory, not $srctree.
        rel = subprocess.run(
            [sys.executable, os.path.join(vaios, "tools", "kconfig.py"),
             "--config", os.path.join(tmp, "rel.config"),
             "--header-out", os.path.join(tmp, "rel.h")],
            env={**os.environ, "NAVHAL_KCONFIG": os.path.join(navhal, "Kconfig"),
                 "srctree": navhal, "APP_KCONFIG": "Kconfig"},
            cwd=app, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        check(rel.returncode == 0, "APP_KCONFIG relative to the cwd is read")
        for what, value in (("a directory", app),
                            ("a missing file", os.path.join(app, "nope"))):
            r = run(tmp, vaios, "bad", navhal_dir=navhal, raw_env={"APP_KCONFIG": value},
                    check_rc=False)
            check(r.returncode != 0 and "APP_KCONFIG" in r.stderr
                  and "EISDIR" not in r.stderr,
                  f"APP_KCONFIG naming {what}: FATAL that names the variable")

        print("a merged tree of the consumer's own (what nav builds):")
        # nav sources NavHAL's Kconfig, vaios's Kconfig and the app's itself, with
        # $srctree at NavHAL and only NAVHAL_KCONFIG pointed at a stub. vaios's
        # Kconfig must load with no APP_KCONFIG in the environment: it used to
        # `osource "$(APP_KCONFIG)"`, which expanded to $srctree/ -> EISDIR.
        mnavhal = os.path.join(tmp, "merged_navhal")
        write(os.path.join(mnavhal, "Kconfig"), NAVHAL_STUB)
        stub = os.path.join(tmp, "empty.Kconfig")
        write(stub, "# empty\n")
        merged = os.path.join(tmp, "merged.Kconfig")
        write(merged, f'mainmenu "app"\nsource "{os.path.join(mnavhal, "Kconfig")}"\n'
                      f'source "{os.path.join(ROOT, "Kconfig")}"\n'
                      f'menu "App"\nsource "{os.path.join(app, "Kconfig")}"\nendmenu\n')
        env = {k: v for k, v in os.environ.items()
               if k not in ("APP_KCONFIG", "NAVHAL_KCONFIG", "srctree")}
        env.update({"srctree": mnavhal, "NAVHAL_KCONFIG": stub})
        r = subprocess.run(
            [sys.executable, "-c",
             "import sys, kconfiglib; kconfiglib.Kconfig(sys.argv[1], warn=False)",
             merged], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True)
        check(r.returncode == 0,
              "vaios's Kconfig loads inside a merged tree with APP_KCONFIG unset"
              + ("" if r.returncode == 0 else "\n" + r.stderr.strip().splitlines()[-1]))

    print("kconfig attribution: " +
          ("FAILED (%d)" % len(failures) if failures else "all checks passed"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
