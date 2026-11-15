"""nx2/version.py, game-free: where the release name comes from, and a fingerprint that ignores line endings.

    python -I -B nx2/test_version.py
"""
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import version  # noqa: E402


def tree(root, eol):
    for rel in ("host/a.c", "gpu/vk/b.cpp", "nx2/c.py"):
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(("line one%sline two%s" % (eol, eol)).encode())


def long_release_provenance():
    with tempfile.TemporaryDirectory() as first, tempfile.TemporaryDirectory() as second:
        for root, data in ((first, b"first\n"), (second, b"second\n")):
            os.makedirs(os.path.join(root, "host"))
            with open(os.path.join(root, "host", "a.c"), "wb") as f:
                f.write(data)
        hashes = [version.fingerprint(root) for root in (first, second)]
        assert hashes[0] != hashes[1], "witness sources must differ"
        os.environ["LONGSHOT_VERSION"] = "a" * 80
        descriptions = [version.describe(root) for root in (first, second)]
        for root, fingerprint, description in zip((first, second), hashes, descriptions):
            suffix = " (source %s)" % fingerprint
            assert description.endswith(suffix), description
            assert len(description) <= 80, description
            assert version.define(root) == '-DLONGSHOT_VERSION="%s"' % description
        assert descriptions[0] != descriptions[1], "different sources lost their identity"
        suffix = " (source %s)" % hashes[0]
        budget = 80 - len(suffix)
        for size in (budget - 1, budget, budget + 1):
            os.environ["LONGSHOT_VERSION"] = "a" * size
            assert version.describe(first) == "a" * min(size, budget) + suffix
        os.environ["LONGSHOT_VERSION"] = 'v"\\&|%\té雪' * 20
        description = version.describe(first)
        assert description == (("v" + "_" * 8) * 20)[:budget] + suffix
        assert version.define(first) == '-DLONGSHOT_VERSION="%s"' % description
        os.environ["LONGSHOT_VERSION"] = ""
        assert version.describe(first) == "unknown" + suffix
        os.environ.pop("LONGSHOT_VERSION")


def main():
    os.environ.pop("LONGSHOT_VERSION", None)
    with tempfile.TemporaryDirectory() as lf, tempfile.TemporaryDirectory() as crlf:
        tree(lf, "\n")
        tree(crlf, "\r\n")
        assert version.release(lf) == "unknown", version.release(lf)
        assert version.fingerprint(lf) == version.fingerprint(crlf), "line endings changed the fingerprint"
        with open(os.path.join(lf, "nx2", "c.py"), "a") as f:
            f.write("changed\n")
        assert version.fingerprint(lf) != version.fingerprint(crlf), "a changed source kept the fingerprint"

        with open(os.path.join(lf, "VERSION"), "w") as f:
            f.write("movie-sync\nignored second line\n")
        assert version.release(lf) == "movie-sync"
        os.environ["LONGSHOT_VERSION"] = "from-env"
        assert version.release(lf) == "from-env", "LONGSHOT_VERSION comes first"
        assert version.describe(lf) == "from-env (source %s)" % version.fingerprint(lf)

        os.environ["LONGSHOT_VERSION"] = 'v1 "quoted" \\ & | %PATH%'
        d = version.describe(lf)
        assert not set(d) & set('"\\&|%'), d
        assert version.define(lf).startswith('-DLONGSHOT_VERSION="') and version.define(lf).endswith(')"')
        os.environ.pop("LONGSHOT_VERSION")
    long_release_provenance()
    print("version: ok (%s)" % version.describe())


if __name__ == "__main__":
    main()
