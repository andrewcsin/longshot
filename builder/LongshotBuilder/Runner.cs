using System.Diagnostics;
using System.IO;
using System.Text.Json;

namespace LongshotBuilder;

/// Where longshot-build (rust/README.md, "longshot-build") and the sources it builds the game from are: a "tools" folder
/// beside the app when packaged (tools\bin\longshot-build.exe, the tree in tools\), or the source tree it sits in.
sealed record Tools(string Root, string Program)
{
    /// The program's file name: longshot-build.exe on Windows (elsewhere only the checks run this, with a stand-in)
    public static readonly string ProgramName = OperatingSystem.IsWindows() ? "longshot-build.exe" : "longshot-build";

    /// Which release these tools are (tools/version.txt, written when the release is packed); null from the source tree
    public string? Version => File.Exists(Path.Combine(Root, "version.txt")) ? File.ReadAllText(Path.Combine(Root, "version.txt")).Trim() : null;

    /// The program is gone: an antivirus took it, most often, after a false alarm on the download
    public bool ProgramMissing => !File.Exists(Program);

    public const string ProgramMissingText =
        "The builder's own program (tools\\bin\\longshot-build.exe) is missing. Your antivirus probably removed it: restore it " +
        "from quarantine, or unpack the zip again into a folder your antivirus allows, then try again.";

    public static Tools? Find()
    {
        var at = AppContext.BaseDirectory;
        var bundled = Path.Combine(at, "tools");
        if (Directory.Exists(Path.Combine(bundled, "host")) || File.Exists(Path.Combine(bundled, "bin", ProgramName)))
            return new Tools(bundled, Path.Combine(bundled, "bin", ProgramName));
        // (the source tree the app was built in: its builder\ folder holds the app. Not any parent folder with a rust\
        // folder, such as one another user of the PC made at the drive's root. Its longshot-build is cargo's: release, else debug)
        for (var d = new DirectoryInfo(at); d != null; d = d.Parent)
            if (File.Exists(Path.Combine(d.FullName, "rust", "Cargo.toml")) && Directory.Exists(Path.Combine(d.FullName, "host")) &&
                at.StartsWith(Path.Combine(d.FullName, "builder") + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase))
            {
                var target = Path.Combine(d.FullName, "rust", "target");
                var built = new[] { "release", "debug" }.Select(p => Path.Combine(target, p, ProgramName)).FirstOrDefault(File.Exists);
                return new Tools(d.FullName, built ?? Path.Combine(target, "release", ProgramName));
            }
        return null;
    }
}

/// longshot-build's JSON Lines events (docs/dev/reference/build-events.md): read for a person's text, and the builder's
/// own error event when longshot-build could not say one.
static class Events
{
    public const int Version = 1;

    /// An error event of the builder's own, as longshot-build writes one
    public static string Error(string code, string text) =>
        JsonSerializer.Serialize(new { v = Version, type = "error", code, text });

    /// A line's event: (type, the parsed object), or null for a line that is not one of the version read here
    public static (string Type, JsonElement Event)? Read(string line)
    {
        try
        {
            using var doc = JsonDocument.Parse(line);
            var e = doc.RootElement;
            if (e.ValueKind != JsonValueKind.Object || !e.TryGetProperty("v", out var v) || v.ValueKind != JsonValueKind.Number ||
                !v.TryGetInt32(out var version) || version != Version || !e.TryGetProperty("type", out var t) ||
                t.ValueKind != JsonValueKind.String)
                return null;
            return (t.GetString()!, e.Clone());
        }
        catch (JsonException) { return null; }
    }

    static string Str(JsonElement e, string name) =>
        e.TryGetProperty(name, out var p) ? p.ValueKind == JsonValueKind.String ? p.GetString() ?? "" : p.ToString() : "";

    /// The text a person reads for an event on stderr, or null for none. Progress: its whole percent of the build, said
    /// only when it moves (last: the percent said before; a new stage says it again)
    public static string? Describe(string type, JsonElement e, ref int last)
    {
        switch (type)
        {
            case "stage": last = -1; return Str(e, "text");
            case "progress":
                if (!e.TryGetProperty("overall", out var o) || o.ValueKind != JsonValueKind.Number) return null;
                var percent = (int)Math.Floor(Math.Clamp(o.GetDouble(), 0, 1) * 100);
                if (percent == last) return null;
                last = percent;
                return percent + "%";
            case "warning": return "warning " + Str(e, "code") + ": " + Str(e, "text");
            case "error": return "error " + Str(e, "code") + ": " + Str(e, "text");
            case "log":
            case "check": return Str(e, "text");
            case "done": return "done: " + Str(e, "folder");
            default: return null;
        }
    }
}

/// longshot-build as a child process: its events as they come, and how it ended (Program.Cli).
sealed class Runner
{
    readonly Tools tools;
    readonly List<string> args;

    /// A line of its stdout (an event, passed on as it is)
    public event Action<string>? Line;
    /// A line of its stderr (free text for a person)
    public event Action<string>? Text;
    /// Its exit code, and an error event of the builder's own when longshot-build ended without one (else null)
    public event Action<int, string?>? Finished;

    public Runner(Tools tools, List<string> args)
    {
        this.tools = tools;
        this.args = args;
    }

    /// Its arguments: the ones given, with --json when they lack it (but for --version, which takes nothing else)
    internal static List<string> Arguments(IReadOnlyList<string> given)
    {
        var all = given.ToList();
        if (all.Count > 0 && all[0] != "--version" && !all.Contains("--json")) all.Add("--json");
        return all;
    }

    static ProcessStartInfo Info(Tools tools, IEnumerable<string> args)
    {
        var si = new ProcessStartInfo(tools.Program)
        {
            WorkingDirectory = tools.Root,
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
        };
        // (written into the game folder's longshot_version.txt: the builder that made the game)
        BuilderHome.PassTo(si);
        if (Environment.ProcessPath != null) si.Environment["LONGSHOT_BUILDER_EXE"] = Environment.ProcessPath;
        // (the tools' own compiler, headers and libraries (tools.lock's llvm-mingw and cpm), when it has them: nothing of the
        // PC's but Windows' own. longshot-build finds the sources itself, above its bin\)
        foreach (var (name, folder) in new[] { ("LONGSHOT_MINGW", "llvm-mingw"), ("RX_CPM", "cpm") })
        {
            var path = Path.Combine(tools.Root, folder);
            if (Directory.Exists(path)) si.Environment[name] = path;
        }
        foreach (var a in Arguments(args.ToList())) si.ArgumentList.Add(a);
        return si;
    }

    public void Start()
    {
        Task.Run(() =>
        {
            if (tools.ProgramMissing)
            {
                Finished?.Invoke(1, Events.Error("tools_incomplete", Tools.ProgramMissingText));
                return;
            }
            try
            {
                using var p = Process.Start(Info(tools, args))!;
                p.ErrorDataReceived += (_, e) => { if (e.Data != null) Text?.Invoke(e.Data); };
                p.BeginErrorReadLine();
                // (normal priority, the read, the lift and the compilers with it: below normal, Windows kept the one-process steps
                // on a hybrid Intel CPU's efficiency cores, an hour and more of the first build with the performance cores idle;
                // after ProjectReLink 0a74889c and b98adb9e. LONGSHOT_LOW_PRIORITY=1: below normal, as before, for a desktop
                // that stays quick while the game builds)
                if (Environment.GetEnvironmentVariable("LONGSHOT_LOW_PRIORITY") == "1")
                    try { p.PriorityClass = ProcessPriorityClass.BelowNormal; } catch (Exception) { }
                var said = false;
                while (p.StandardOutput.ReadLine() is { } line)
                {
                    if (Events.Read(line) is { Type: "error" }) said = true;
                    Line?.Invoke(line);
                }
                p.WaitForExit();
                var code = p.ExitCode;
                Finished?.Invoke(code, code == 0 || said ? null :
                    Events.Error("tool_failed", "The builder stopped without saying why (exit status " + code + "). See the details."));
            }
            catch (Exception e)
            {
                Finished?.Invoke(1, Events.Error("tool_failed", "The builder could not start: " + e.Message));
            }
        });
    }
}
