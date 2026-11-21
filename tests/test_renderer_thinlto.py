"""Exercise the renderer's compile and link command construction without the game or an SDK."""

import ast
import os
from pathlib import Path
from types import SimpleNamespace
import unittest


BUILD = Path(__file__).resolve().parents[1] / "nx2" / "build.py"
THIN_LTO = "-flto=thin"


def has_name(node, name):
    return any(isinstance(child, ast.Name) and child.id == name for child in ast.walk(node))


def assigns(node, name):
    return isinstance(node, ast.Assign) and any(
        isinstance(target, ast.Name) and target.id == name for target in node.targets
    )


def one(items, description):
    matches = list(items)
    if len(matches) != 1:
        raise AssertionError(f"nx2/build.py: expected one {description}, found {len(matches)}")
    return matches[0]


def build_statements():
    tree = ast.parse(BUILD.read_text(encoding="utf-8"))
    main = one((node for node in tree.body if isinstance(node, ast.FunctionDef) and node.name == "main"), "main")
    renderer = one((node for node in main.body if isinstance(node, ast.If) and has_name(node.test, "build_vk")
                    and any(assigns(line, "vk_lto_flags") for line in node.body)), "renderer compile block")
    setup = [line for line in renderer.body if assigns(line, "vk_lto_flags") or
             isinstance(line, ast.If) and any(assigns(child, "vk_lto_flags") for child in line.body)]
    compile_job = one((node for node in ast.walk(renderer) if isinstance(node, ast.Expr)
                       and isinstance(node.value, ast.Call) and isinstance(node.value.func, ast.Attribute)
                       and node.value.func.attr == "append" and has_name(node.value.func, "vk_jobs")
                       and has_name(node, "tp_vflags") and has_name(node, "shader_stamp")), "renderer source job")
    link = one((node for node in ast.walk(main) if isinstance(node, ast.If) and has_name(node.test, "LINUX")
                and any(assigns(line, "link") and has_name(line, "vdll") for line in node.orelse)), "renderer link block")
    return tuple(compile(ast.Module(body=body, type_ignores=[]), str(BUILD), "exec")
                 for body in (setup, [compile_job], [link]))


class RendererThinLTO(unittest.TestCase):
    def test_compile_and_link_agree(self):
        setup, add_job, link = build_statements()
        for platform, pgo, opt_in, expected in (
            ("mingw", "", "1", True),
            ("mingw", "play.profdata", "1", True),
            ("mingw", "", None, False),
            ("mingw", "", "0", False),
            ("mingw", "gen", "1", False),
            ("msvc", "", "1", False),
            ("linux", "", "1", False),
        ):
            with self.subTest(platform=platform, pgo=pgo, opt_in=opt_in):
                environ = {"RX_VK_PGO": pgo}
                if opt_in is not None:
                    environ["LONGSHOT_VK_THIN_LTO"] = opt_in
                toolchain = SimpleNamespace(mingw=lambda: platform == "mingw", native_target=list, native_link=list,
                                            need=lambda tool: tool, find=lambda name: name)
                scope = dict(
                    os=SimpleNamespace(environ=environ, path=os.path), toolchain=toolchain, LINUX=platform == "linux",
                    vk_pgo=pgo, print=lambda *args, **kwargs: None,
                    cc="clang", cxx="clang++", src="vk_draw.cpp", obj="vk_draw.o", lib=False, vk_jobs=[],
                    vflags=["-O2"], tp_vflags=["-O1"], vk_pgo_flags=["-fprofile-instr-use=" + pgo] if pgo.endswith(".profdata") else [],
                    imgui_users=(), vdeps=b"", vdeps_roots=(), extras=b"", vk_lib_deps=b"", tp_deps=b"",
                    renderer_deps=lambda *_: b"", vdll="longshot_vk.dll", vrsp="vk_objs.rsp", target=list,
                    linker=lambda *args: list(args), NGX_SDK=None, ngx_link=lambda *_: [], TRACY=False,
                )
                exec(setup, scope)
                exec(add_job, scope)
                scope.update(lib=True, src="eden/ir.cpp", obj="vk_eden_ir.o")
                exec(add_job, scope)
                exec(link, scope)
                own, third_party = (job[3] for job in scope["vk_jobs"])
                self.assertEqual(expected, THIN_LTO in own)
                self.assertEqual(expected, THIN_LTO in scope["link"])
                self.assertEqual(["-O1"], third_party)
                self.assertEqual(["-O2"] + scope["vk_pgo_flags"] + ([THIN_LTO] if expected else []) + ["-MD"], own)


if __name__ == "__main__":
    unittest.main()
