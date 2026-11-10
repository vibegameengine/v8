import pathlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
SDK = "10.0.26100.0"


def patch(path, pairs):
    file = ROOT / path
    text = file.read_text(encoding="utf-8")
    for old, new in pairs:
        if old in text:
            text = text.replace(old, new)
        elif new not in text:
            raise SystemExit(f"{path}: expected text not found: {old}")
    file.write_text(text, encoding="utf-8", newline="")


patch("build/vs_toolchain.py", [
    ("SDK_VERSION = '10.0.28000.0'", f"SDK_VERSION = '{SDK}'"),
    ("('dbghelp.dll', False)", "('dbghelp.dll', True)"),
])
patch("build/toolchain/win/setup_toolchain.py", [
    ("SDK_VERSION = '10.0.28000.0'", f"SDK_VERSION = '{SDK}'"),
])
patch("build/config/win/BUILD.gn", [
    ("NTDDI_VERSION=NTDDI_WIN11_BR", "NTDDI_VERSION=NTDDI_WIN11_GE"),
    ("      # Desktop Windows: static CRT.\n      configs = [ \":static_crt\" ]",
     "      configs = [ \":dynamic_crt\" ]"),
])
patch("third_party/abseil-cpp/absl/base/options.h", [
    ("#define ABSL_OPTION_USE_INLINE_NAMESPACE 0",
     "#define ABSL_OPTION_USE_INLINE_NAMESPACE 1"),
    ("#define ABSL_OPTION_INLINE_NAMESPACE_NAME head",
     "#define ABSL_OPTION_INLINE_NAMESPACE_NAME vge_v8"),
])
