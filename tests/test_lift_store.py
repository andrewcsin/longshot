"""Translations reused across work folders (nx2/lift_store.py, LONGSHOT_LIFT_STORE): a lift is saved whole under the share key
(make_game.py lift_share_key: the lift key without the work and game folders' paths), another folder takes it with the chunk
boundaries and hot pieces that lift left, a snapshot that is not whole or whose C is cut short is never used, and only the newest
are kept.

    python -I -B tests/test_lift_store.py
"""
import os
from pathlib import Path
import sys
import tempfile
import time
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import lift_store  # noqa: E402
import make_game  # noqa: E402


def lifted(work, chunk="80001000", body=b"void f_80001000(void) {\n}\n"):
    gen, image = work / "sa" / "gen", work / "sa" / "image"
    gen.mkdir(parents=True)
    image.mkdir(parents=True)
    (work / "image").mkdir(exist_ok=True)
    (gen / "code_000.c").write_bytes(body)
    (gen / "a64_table.c").write_text("int t;\n")
    (gen / ".lift_key").write_text("old key\n")
    (gen / "lifted_objects.txt").write_text("# lift old 1\n")
    (image / "image.bin").write_bytes(b"\0" * 64)
    (work / "image" / "chunks.txt").write_text(chunk + "\n")
    (work / "image" / "hot_pieces.txt").write_text("f_80001000 0\n")


with tempfile.TemporaryDirectory() as top:
    top = Path(top)
    store = top / "lifts"
    with mock.patch.dict(os.environ, {"LONGSHOT_LIFT_STORE": "0"}):
        assert lift_store.root() is None
    a, b = top / "a" / "work", top / "b" / "work"
    lifted(a)
    assert lift_store.save(str(store), "k1", str(a))
    assert not lift_store.save(str(store), "k1", str(a))   # (one there already: kept as it is)
    snap = store / "k1"
    assert not (snap / "sa" / "gen" / ".lift_key").exists() and not (snap / "sa" / "gen" / "lifted_objects.txt").exists()
    assert (snap / "image" / "chunks.txt").read_text() == "80001000\n"

    # (another folder, with chunk boundaries of its own and stale C: it gets the lift's C, image and boundaries)
    (b / "sa" / "gen").mkdir(parents=True)
    (b / "sa" / "gen" / "code_999.c").write_text("stale\n")
    (b / "image").mkdir()
    (b / "image" / "chunks.txt").write_text("80009000\n")
    assert lift_store.restore(str(store), "k1", str(b))
    assert not (b / "sa" / "gen" / "code_999.c").exists()
    assert (b / "sa" / "gen" / "code_000.c").read_bytes() == (a / "sa" / "gen" / "code_000.c").read_bytes()
    assert (b / "sa" / "image" / "image.bin").read_bytes() == b"\0" * 64
    assert (b / "image" / "chunks.txt").read_text() == "80001000\n"
    assert (b / "image" / "hot_pieces.txt").read_text() == "f_80001000 0\n"
    (b / "sa" / "gen" / "code_000.c").write_bytes(b"edited in place\n")   # (a copy: the snapshot is not changed through it)
    assert (snap / "sa" / "gen" / "code_000.c").read_bytes() == b"void f_80001000(void) {\n}\n"

    # (a snapshot that is not whole is not used, and the folder keeps its own boundaries)
    (snap / "sa" / "gen" / "code_000.c").write_bytes(b"void f_80001000(void) {\n")
    c = top / "c" / "work"
    (c / "image").mkdir(parents=True)
    (c / "image" / "chunks.txt").write_text("8000a000\n")
    assert not lift_store.restore(str(store), "k1", str(c))
    assert (c / "image" / "chunks.txt").read_text() == "8000a000\n"
    assert not lift_store.restore(str(store), "missing", str(c))

    # (one whose C is cut short is let go)
    lifted(top / "d" / "work", body=b"void f_80001000(void) {\n")
    assert lift_store.save(str(store), "k2", str(top / "d" / "work"))
    gen_c = c / "sa" / "gen"
    assert not lift_store.restore(str(store), "k2", str(c), bad=lambda: make_game.lifted_cut_short(str(gen_c)))
    assert not (store / "k2").exists() and (c / "image" / "chunks.txt").read_text() == "8000a000\n"

    # (the newest kept, by last use; one used in the last hour stays whatever the count)
    now = time.time()
    for i, name in enumerate(("s1", "s2", "s3", "s4")):
        (store / name / "sa").mkdir(parents=True)
        os.utime(store / name, (now - (10 - i) * 86400, now - (10 - i) * 86400))
    os.utime(store / "k1", (now - 60, now - 60))
    lift_store.prune(str(store), keep=2, now=now)
    assert sorted(os.listdir(store)) == ["k1", "s4"], sorted(os.listdir(store))

    # (the share key: the same in two work folders and game folders, as the lift key is now (its environment leaves the paths out,
    # make_game.py LIFT_PATH_ENV); another setting changes it)
    exefs_a, exefs_b = a / "exefs", b / "exefs"
    for e in (exefs_a, exefs_b):
        e.mkdir()
        (e / "main").write_bytes(b"NSO0 one")
    for w in (a, b):
        (w / "image" / "chunks.txt").write_text("80001000\n")
        (w / "image" / "hot_pieces.txt").write_text("f_80001000 0\n")
        (w / "hot_funcs.txt").write_text("80001000\n")

    def env(w, out):
        return {"OOT_WORK": str(w), "OOT_EXEFS": str(w / "exefs"), "OOT_ROMFS": str(out / "romfs"), "OOT_DUMP": str(out),
                "RX_RELEASE": "1", "A64_HOT_CHUNK": "1", "A64_HOT_FUNCS": str(w / "hot_funcs.txt")}
    out_a, out_b = top / "a" / "game", top / "b" / "game"
    with mock.patch.dict(os.environ, {k: v for k, v in os.environ.items() if not k.startswith(("A64_", "OOT_", "RX_"))}, clear=True):
        share_a = make_game.lift_share_key(str(exefs_a), str(a), str(out_a), env(a, out_a))
        share_b = make_game.lift_share_key(str(exefs_b), str(b), str(out_b), env(b, out_b))
        assert share_a == share_b
        assert make_game.lift_key(str(exefs_a), str(a), env(a, out_a)) == make_game.lift_key(str(exefs_b), str(b), env(b, out_b))
        assert make_game.lift_share_key(str(exefs_b), str(b), str(out_b), dict(env(b, out_b), A64_HOT_CHUNK="")) != share_a
        (b / "image" / "chunks.txt").write_text("80002000\n")   # (other boundaries: another lift)
        assert make_game.lift_share_key(str(exefs_b), str(b), str(out_b), env(b, out_b)) != share_a

        # (Python patch version parity on lift_share_key; minor version still invalidates)
        with mock.patch.object(make_game.sys, "version", "3.14.6 (tags/v3.14.6:aaa)"), \
                mock.patch.object(make_game.sys, "version_info", (3, 14, 6, "final", 0)):
            s_3146 = make_game.lift_share_key(str(exefs_a), str(a), str(out_a), env(a, out_a))
        with mock.patch.object(make_game.sys, "version", "3.14.7 (tags/v3.14.7:bbb)"), \
                mock.patch.object(make_game.sys, "version_info", (3, 14, 7, "final", 0)):
            s_3147 = make_game.lift_share_key(str(exefs_a), str(a), str(out_a), env(a, out_a))
        with mock.patch.object(make_game.sys, "version", "3.13.9 (tags/v3.13.9:ccc)"), \
                mock.patch.object(make_game.sys, "version_info", (3, 13, 9, "final", 0)):
            s_3139 = make_game.lift_share_key(str(exefs_a), str(a), str(out_a), env(a, out_a))
        assert s_3146 == s_3147, "Python patch versions must share lift-store snapshots"
        assert s_3146 != s_3139, "Python minor versions must not share lift-store snapshots"

        # (fresh worktree fallback: an incremental worktree's snapshot with chunks.txt + hot_pieces.txt is reused by a fresh
        # worktree that has neither file yet, while another incremental worktree with its own boundaries keeps its exact match,
        # and any real input change still misses)
        fstore = top / "fresh_fallback_store"
        inc = top / "inc_src" / "work"
        lifted(inc, chunk="80005000", body=b"void f_80005000(void) {\n}\n")
        (inc / "exefs").mkdir()
        (inc / "exefs" / "main").write_bytes(b"NSO0 one")
        (inc / "hot_funcs.txt").write_text("80001000\n")
        inc_out = top / "inc_src" / "game"
        inc_share = make_game.lift_share_key(str(inc / "exefs"), str(inc), str(inc_out), env(inc, inc_out))
        inc_inputs = make_game.lift_share_key(str(inc / "exefs"), str(inc), str(inc_out), env(inc, inc_out), False)
        assert lift_store.save(str(fstore), inc_share, str(inc), inputs=inc_inputs)

        fresh = top / "fresh_dst" / "work"
        (fresh / "exefs").mkdir(parents=True)
        (fresh / "exefs" / "main").write_bytes(b"NSO0 one")
        (fresh / "hot_funcs.txt").write_text("80001000\n")
        fresh_out = top / "fresh_dst" / "game"
        fresh_share = make_game.lift_share_key(str(fresh / "exefs"), str(fresh), str(fresh_out), env(fresh, fresh_out))
        fresh_inputs = make_game.lift_share_key(str(fresh / "exefs"), str(fresh), str(fresh_out), env(fresh, fresh_out), False)
        assert fresh_share != inc_share   # (fresh lacks chunks.txt & hot_pieces.txt)
        assert fresh_inputs == inc_inputs
        # (a fresh worktree with changed inputs must never hit the fallback)
        bad_inputs = make_game.lift_share_key(str(fresh / "exefs"), str(fresh), str(fresh_out),
                                              dict(env(fresh, fresh_out), A64_HOT_CHUNK=""), False)
        assert bad_inputs != inc_inputs
        assert not lift_store.restore_any(str(fstore), fresh_share, str(fresh), inputs=bad_inputs)
        # (a fresh worktree with matching inputs restores the incremental snapshot's C, image, chunks.txt and hot_pieces.txt)
        assert lift_store.restore_any(str(fstore), fresh_share, str(fresh), inputs=fresh_inputs) == inc_share
        assert (fresh / "sa" / "gen" / "code_000.c").read_bytes() == b"void f_80005000(void) {\n}\n"
        assert (fresh / "image" / "chunks.txt").read_text() == "80005000\n"
        assert (fresh / "image" / "hot_pieces.txt").read_text() == "f_80001000 0\n"

        # (an incremental worktree with its own chunks.txt must NOT take a fallback snapshot with other boundaries)
        other_inc = top / "other_inc" / "work"
        (other_inc / "exefs").mkdir(parents=True)
        (other_inc / "exefs" / "main").write_bytes(b"NSO0 one")
        (other_inc / "hot_funcs.txt").write_text("80001000\n")
        (other_inc / "image").mkdir(parents=True)
        (other_inc / "image" / "chunks.txt").write_text("80009999\n")
        other_out = top / "other_inc" / "game"
        other_share = make_game.lift_share_key(str(other_inc / "exefs"), str(other_inc), str(other_out), env(other_inc, other_out))
        other_inputs = make_game.lift_share_key(str(other_inc / "exefs"), str(other_inc), str(other_out), env(other_inc, other_out), False)
        assert other_inputs == inc_inputs
        assert not lift_store.restore_any(str(fstore), other_share, str(other_inc), inputs=other_inputs)
        assert (other_inc / "image" / "chunks.txt").read_text() == "80009999\n"

        # (a damaged fallback snapshot is forgotten and skipped in favor of an older healthy matching snapshot; a corrupt
        # non-UTF-8 inputs.txt is ignored without crashing)
        corrupt = fstore / "corrupt_inputs"
        corrupt.mkdir()
        (corrupt / lift_store.INPUTS).write_bytes(b"\xff\xfe\x00bad")
        dmg = top / "dmg_src" / "work"
        lifted(dmg, chunk="80006000", body=b"void f_80006000(void) {\n")   # (cut short)
        assert lift_store.save(str(fstore), "newer_damaged", str(dmg), inputs=inc_inputs)
        now2 = time.time()
        os.utime(fstore / inc_share, (now2 - 120, now2 - 120))
        os.utime(fstore / "newer_damaged", (now2 - 10, now2 - 10))
        fresh2 = top / "fresh_dst2" / "work"
        fresh2.mkdir(parents=True)
        assert lift_store.restore_any(str(fstore), "missing_key", str(fresh2),
                                      bad=lambda: make_game.lifted_cut_short(str(fresh2 / "sa" / "gen")),
                                      inputs=inc_inputs) == inc_share
        assert not (fstore / "newer_damaged").exists()
        assert (fresh2 / "sa" / "gen" / "code_000.c").read_bytes() == b"void f_80005000(void) {\n}\n"

        # (make_game.translate() end-to-end: incremental worktree saves to lift-store -> fresh worktree restores without
        # running lift.py -> incremental worktree with different chunks.txt still lifts its own)
        import ast
        import contextlib
        import io
        tree = ast.parse((ROOT / "nx2" / "make_game.py").read_text(encoding="utf-8"))
        main_fn = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == "main")
        tr_fn, = [n for n in ast.walk(main_fn) if isinstance(n, ast.FunctionDef) and n.name == "translate"]
        outer = ast.parse("def outer(work, gen_dir, exefs, out, env, key, kept_lift):\n    translate()\n    return key\n").body[0]
        outer.body.insert(0, tr_fn)
        space = {}
        exec(compile(ast.fix_missing_locations(ast.Module([outer], [])), str(ROOT / "nx2" / "make_game.py"), "exec"),
             vars(make_game), space)
        run_translate = space["outer"]

        e2e_store = top / "e2e_lifts"
        lifted_by = []

        def run_e2e(work_dir, chunk_in=None, expect_lift=True):
            gen_d, img_d = work_dir / "sa" / "gen", work_dir / "sa" / "image"
            (work_dir / "exefs").mkdir(parents=True, exist_ok=True)
            (work_dir / "exefs" / "main").write_bytes(b"NSO0 one")
            (work_dir / "hot_funcs.txt").write_text("80001000\n")
            if chunk_in is not None:
                (work_dir / "image").mkdir(parents=True, exist_ok=True)
                (work_dir / "image" / "chunks.txt").write_text(chunk_in + "\n")
                (work_dir / "image" / "hot_pieces.txt").write_text("f_80001000 0\n")
            out_d = work_dir.parent / (work_dir.name + "_out")
            e = env(work_dir, out_d)
            k = make_game.lift_key(str(work_dir / "exefs"), str(work_dir), e)

            def fake_run(cmd, env_arg, on_line=None):
                assert expect_lift, "fresh worktree unexpectedly ran lift.py instead of restoring from lift-store"
                lifted_by.append(work_dir.name)
                gen_d.mkdir(parents=True, exist_ok=True)
                img_d.mkdir(parents=True, exist_ok=True)
                (work_dir / "image").mkdir(parents=True, exist_ok=True)
                (gen_d / "code_000.c").write_bytes(b"void f_80001000(void) {\n}\n")
                (gen_d / "a64_table.c").write_text("int t;\n")
                (img_d / "image.bin").write_bytes(b"\0" * 32)
                if chunk_in is not None:
                    (work_dir / "image" / "chunks.txt").write_text(chunk_in + "\n")
                    (work_dir / "image" / "hot_pieces.txt").write_text("f_80001000 0\n")
                return 0

            buf = io.StringIO()
            with mock.patch.dict(os.environ, {"LONGSHOT_LIFT_STORE": str(e2e_store)}), \
                    mock.patch.multiple(make_game, run=fake_run, lift_progress=lambda w: None), \
                    contextlib.redirect_stdout(buf):
                end_key = run_translate(str(work_dir), str(gen_d), str(work_dir / "exefs"), str(out_d), e, k, [])
            return end_key, buf.getvalue()

        w_inc1 = top / "e2e" / "inc1"
        run_e2e(w_inc1, chunk_in="80007777", expect_lift=True)
        assert lifted_by == ["inc1"]
        w_fresh1 = top / "e2e" / "fresh1"
        end_k, msg = run_e2e(w_fresh1, chunk_in=None, expect_lift=False)
        assert lifted_by == ["inc1"], "fresh1 should reuse inc1 snapshot without lifting"
        assert "another work folder: its translation is copied" in msg
        assert (w_fresh1 / "image" / "chunks.txt").read_text() == "80007777\n"
        assert make_game.lifted_before(str(w_fresh1), end_k)
        w_inc2 = top / "e2e" / "inc2"
        run_e2e(w_inc2, chunk_in="80008888", expect_lift=True)
        assert lifted_by == ["inc1", "inc2"], "incremental worktree with its own chunks.txt must not take fallback"
        assert (w_inc2 / "image" / "chunks.txt").read_text() == "80008888\n"
print("ok: a translation reused across work folders only when everything the lift reads matches")
