"""A/B's version-34 slot is stable, not necessarily the last member after version 35.

Run the actual table checker on v34/v35/future-appended interfaces and reject wrong
callbacks, shifted ABI slots and a changed signature. No compiler or game required.
    python -I -B tests/test_hos_ab_table.py
"""
import importlib.util
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]


def main():
    spec = importlib.util.spec_from_file_location("hos_ab", ROOT / "tests/test_hos_ab.py")
    ab = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(ab)
    api = (ROOT / "gpu/vk/vk_api.h").read_text()
    backend = (ROOT / "host/rx_backend.c").read_text()
    ab.check_ab_table(api, backend)
    prefix = api[:api.index("    /* (version 36, longshot")]
    v34 = re.sub(r"#define MKWVK_API_VERSION \d+", "#define MKWVK_API_VERSION 34", prefix) + "} MkwVkHost;\n"
    table34 = backend
    for row in ("hos_keyboard_counts", "nvn_output_preview_request", "host_ab_value"):
        table34 = re.sub(r"    " + row + r",[^\n]*\n", "", table34)
    ab.check_ab_table(v34, table34)
    future_api = api.replace("} MkwVkHost;", "    void (*later_callback)(void);\n} MkwVkHost;")
    future_table = backend.replace("    hos_keyboard_counts,", "    host_later_callback,\n    hos_keyboard_counts,")
    # Append after keyboard_counts, not before it.
    future_table = re.sub(r"    host_later_callback,\n    hos_keyboard_counts,([^\n]*)\n",
                          r"    hos_keyboard_counts,\1\n    host_later_callback,\n", future_table)
    ab.check_ab_table(future_api, future_table)
    broken = [
        (api, backend.replace("    hos_ab_frame,", "    wrong_callback,")),
        (api.replace("int (*ab_frame)(int64_t from_ns, int64_t to_ns);", "int (*ab_frame)(int from_ns, int to_ns);"), backend),
        (api.replace("    int (*ab_frame)", "    void (*inserted_callback)(void);\n    int (*ab_frame)"),
         backend.replace("    hos_ab_frame,", "    inserted_callback, hos_ab_frame,")),
    ]
    for a, b in broken:
        try:
            ab.check_ab_table(a, b)
        except SystemExit:
            pass
        else:
            raise AssertionError("miswired or ABI-shifted ab_frame accepted")
    print("PASS: version 34, version 35 and later appends; wrong slot, callback and signature rejected")


if __name__ == "__main__":
    main()
