using System.Diagnostics;
using System.Reflection;
using System.Text.Json;
using LongshotBuilder;

/// The Windows builder's --cli (builder/LongshotBuilder/Runner.cs and Program.Cli): longshot-build started with the
/// arguments as given and --json, the environment the builder passes on (the tools' compiler and packages, its home, the
/// build workers as inherited), its events passed on unchanged on stdout and said for a person on stderr, an error event
/// of its own when longshot-build could not say one, and its exit code. An authored shell script stands in for
/// longshot-build (a POSIX system: CI's Linux), printing authored events: no game, no compiler, no real build.
///
///     dotnet run --project tests/builder_cli/BuilderCliTests.csproj -p:EnableWindowsTargeting=true
static class BuilderCliTests
{
    static readonly MethodInfo InfoMethod = typeof(Runner).GetMethod("Info", BindingFlags.Static | BindingFlags.NonPublic)!;
    static int checks;

    static void Require(bool ok, string message)
    {
        if (!ok) throw new Exception(message);
        checks++;
    }

    static ProcessStartInfo Info(Tools tools, string[] args) => (ProcessStartInfo)InfoMethod.Invoke(null, new object?[] { tools, args })!;

    static string? Env(ProcessStartInfo info, string key) => info.Environment.TryGetValue(key, out var v) ? v : null;

    // (authored test content, not longshot-build: its events' shapes are docs/dev/reference/build-events.md's)
    const string Fake = """
        #!/bin/sh
        case " $* " in
          *" --authored-fail "*)
            printf '%s\n' '{"v":1,"type":"stage","stage":"read","text":"Reading your game files"}'
            printf '%s\n' '{"v":1,"type":"error","code":"nup_missing","text":"authored reason"}'
            exit 1 ;;
          *" --authored-silent "*)
            echo "authored diagnostics" >&2
            exit 4 ;;
        esac
        printf '{"v":1,"type":"log","text":"args %s"}\n' "$*"
        printf '{"v":1,"type":"log","text":"env %s|%s|%s|%s|%s"}\n' "${LONGSHOT_MINGW:-}" "${RX_CPM:-}" "${LONGSHOT_BUILDER_EXE:-}" \
          "${LONGSHOT_SETUP_BASE:-}" "${LONGSHOT_JOBS:-unset}"
        printf '%s\n' '{"v":1,"type":"stage","stage":"compile","text":"Compiling the game"}'
        printf '%s\n' '{"v":1,"type":"progress","stage":"compile","fraction":0.5,"overall":0.565}'
        printf '%s\n' '{"v":1,"type":"progress","stage":"compile","fraction":0.51,"overall":0.5655}'
        printf '%s\n' '{"v":2,"type":"progress","overall":0.9}'
        printf '%s\n' 'not an event'
        printf '%s\n' '{"v":1,"type":"warning","code":"slow_disk","text":"authored warning"}'
        printf '%s\n' '{"v":1,"type":"done","folder":"authored folder","seconds":1.0,"compile_seconds":0.5,"previous_seconds":null}'
        """;

    static async Task<(int Code, string? Own, List<string> Lines, List<string> Text)> Run(Tools tools, params string[] args)
    {
        var completed = new TaskCompletionSource<(int, string?)>(TaskCreationOptions.RunContinuationsAsynchronously);
        var lines = new List<string>();
        var text = new List<string>();
        var runner = new Runner(tools, args.ToList());
        runner.Line += line => { lock (lines) lines.Add(line); };
        runner.Text += line => { lock (text) text.Add(line); };
        runner.Finished += (code, own) => completed.TrySetResult((code, own));
        runner.Start();
        var (c, o) = await completed.Task.WaitAsync(TimeSpan.FromSeconds(15));
        await Task.Delay(100);   // (stderr's last lines come on their own thread)
        return (c, o, lines, text);
    }

    /// This program again, as `--cli-child <tools root> <program> <args...>`: Program.Cli with those tools, its stdout,
    /// stderr and exit code
    static async Task<(int Code, string[] Out, string[] Err)> Cli(Tools tools, params string[] args)
    {
        var self = new ProcessStartInfo(Environment.ProcessPath!)
        { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true, CreateNoWindow = true };
        if (string.Equals(Path.GetFileNameWithoutExtension(Environment.ProcessPath), "dotnet", StringComparison.OrdinalIgnoreCase))
            self.ArgumentList.Add(Assembly.GetExecutingAssembly().Location);
        foreach (var a in new[] { "--cli-child", tools.Root, tools.Program }.Concat(args)) self.ArgumentList.Add(a);
        using var p = Process.Start(self)!;
        var output = p.StandardOutput.ReadToEndAsync();
        var error = p.StandardError.ReadToEndAsync();
        await p.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(30));
        static string[] Lines(string s) => s.Replace("\r", "").Split('\n', StringSplitOptions.RemoveEmptyEntries);
        return (p.ExitCode, Lines(await output), Lines(await error));
    }

    static async Task<int> Main(string[] args)
    {
        if (args.Length >= 3 && args[0] == "--cli-child")
            return (int)typeof(LongshotBuilder.Program).GetMethod("Cli", BindingFlags.Static | BindingFlags.NonPublic)!
                .Invoke(null, new object?[] { args.Skip(3).ToList(), new Tools(args[1], args[2]) })!;
        if (OperatingSystem.IsWindows()) throw new Exception("These checks run a POSIX shell script as longshot-build: run them on Linux.");
        var saved = new[] { "LONGSHOT_JOBS", "LONGSHOT_SETUP_BASE", "LONGSHOT_BUILDER_PORTABLE" }.ToDictionary(k => k, Environment.GetEnvironmentVariable);
        var root = Path.Combine(Path.GetTempPath(), "longshot-builder-cli-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(Path.Combine(root, "bin"));
        Environment.SetEnvironmentVariable("LONGSHOT_SETUP_BASE", root);
        Environment.SetEnvironmentVariable("LONGSHOT_BUILDER_PORTABLE", null);
        try
        {
            Require(BuilderHome.Base == root && !BuilderHome.Portable, "The fixture did not use its isolated standard home.");
            var program = Path.Combine(root, "bin", Tools.ProgramName);
            File.WriteAllText(program, Fake.Replace("\r", ""));
            File.SetUnixFileMode(program, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
            var tools = new Tools(root, program);

            // (the arguments: as given, --json added once; --version alone)
            Require(Runner.Arguments(new[] { "build", "--game", "a b.nup", "--out", "o" }).SequenceEqual(
                new[] { "build", "--game", "a b.nup", "--out", "o", "--json" }), "--json must be added after the arguments given.");
            Require(Runner.Arguments(new[] { "update", "o", "--json" }).Count(a => a == "--json") == 1, "--json must not be added twice.");
            Require(Runner.Arguments(new[] { "--version" }).SequenceEqual(new[] { "--version" }), "--version takes no --json.");
            Require(Runner.Arguments(Array.Empty<string>()).Count == 0, "No arguments: longshot-build says its usage.");

            // (the process: the program, the tools' folders only when there, this program and its home)
            foreach (var inherited in new string?[] { null, "4", "0" })
            {
                Environment.SetEnvironmentVariable("LONGSHOT_JOBS", inherited);
                var command = new[] { "build", "--game", "authored ü, game.nup", "--out", "authored output" };
                var info = Info(tools, command);
                Require(info.FileName == program, "longshot-build must run from the tools' bin.");
                Require(info.ArgumentList.SequenceEqual(command.Append("--json")), "The builder changed the arguments it was given.");
                Require(info.WorkingDirectory == root && !info.UseShellExecute && info.CreateNoWindow
                    && info.RedirectStandardOutput && info.RedirectStandardError, "Runner process options changed.");
                Require(Env(info, "LONGSHOT_BUILDER_EXE") == Environment.ProcessPath, "The game folder's builder= must name this program.");
                Require(Env(info, "LONGSHOT_SETUP_BASE") == BuilderHome.Base, "The builder's home was not passed on.");
                Require(Env(info, "LONGSHOT_MINGW") == null && Env(info, "RX_CPM") == null, "Tool folders the tools lack were named.");
                Require(Env(info, "LONGSHOT_JOBS") == inherited, "LONGSHOT_JOBS must be passed on as inherited.");
            }
            Directory.CreateDirectory(Path.Combine(root, "llvm-mingw"));
            Directory.CreateDirectory(Path.Combine(root, "cpm"));
            var withTools = Info(tools, new[] { "update", "o" });
            Require(Env(withTools, "LONGSHOT_MINGW") == Path.Combine(root, "llvm-mingw") && Env(withTools, "RX_CPM") == Path.Combine(root, "cpm"),
                "The tools' llvm-mingw and cpm must be named to longshot-build.");

            // (Runner.Start: every stdout line, in order, as it is; stderr apart; how it ended)
            Environment.SetEnvironmentVariable("LONGSHOT_JOBS", "3");
            var ok = await Run(tools, "update", "authored game");
            Require(ok.Code == 0 && ok.Own == null && ok.Lines.Count == 9, "A build that ended well must deliver its lines and no failure: " + ok.Lines.Count);
            Require(ok.Lines[0].Contains("args update authored game --json"), "longshot-build did not get the arguments with --json.");
            Require(ok.Lines[1].Contains("env " + Path.Combine(root, "llvm-mingw") + "|" + Path.Combine(root, "cpm") + "|") && ok.Lines[1].Contains("|" + root + "|3\""),
                "longshot-build did not get the tools, the home and the workers: " + ok.Lines[1]);
            var failed = await Run(tools, "--authored-fail");
            Require(failed.Code == 1 && failed.Own == null && failed.Lines.Last().Contains("\"nup_missing\""),
                "A build that said its error must end with it alone.");
            var silent = await Run(tools, "--authored-silent");
            Require(silent.Code == 4 && silent.Own != null && Events.Read(silent.Own) is { Type: "error" } se
                && se.Event.GetProperty("code").GetString() == "tool_failed" && silent.Text.Contains("authored diagnostics"),
                "A build that stopped without an error event must get one of the builder's own, with its stderr kept.");
            var none = await Run(new Tools(root, Path.Combine(root, "bin", "gone")), "update", "o");
            Require(none.Code == 1 && none.Own != null && Events.Read(none.Own) is { Type: "error" } ne
                && ne.Event.GetProperty("code").GetString() == "tools_incomplete"
                && ne.Event.GetProperty("text").GetString() == Tools.ProgramMissingText,
                "A missing longshot-build must say how to get it back, by its code.");

            // (Program.Cli: the events on stdout unchanged, a person's text on stderr, the exit code)
            var cli = await Cli(tools, "update", "authored game");
            Require(cli.Code == 0 && cli.Out.Length == 9 && cli.Out[2] == """{"v":1,"type":"stage","stage":"compile","text":"Compiling the game"}""",
                "--cli must pass longshot-build's lines on as they are: " + string.Join(" / ", cli.Out));
            Require(cli.Err.Contains("Compiling the game") && cli.Err.Count(l => l == "56%") == 1 && !cli.Err.Contains("90%")
                && cli.Err.Contains("warning slow_disk: authored warning") && cli.Err.Contains("done: authored folder")
                && !cli.Err.Contains("not an event"), "--cli's text on stderr: " + string.Join(" / ", cli.Err));
            var cliFailed = await Cli(tools, "--authored-fail");
            Require(cliFailed.Code == 1 && cliFailed.Err.Contains("error nup_missing: authored reason")
                && cliFailed.Out.Count(l => l.Contains("\"error\"")) == 1, "--cli must say the error by its code, once.");
            var cliSilent = await Cli(tools, "--authored-silent");
            Require(cliSilent.Code == 4 && Events.Read(cliSilent.Out.Last()) is { Type: "error" }
                && cliSilent.Err.Contains("authored diagnostics") && cliSilent.Err.Any(l => l.StartsWith("error tool_failed: ")),
                "--cli must end a silent failure with the builder's own error event and its exit code.");
            var cliNone = await Cli(new Tools(root, Path.Combine(root, "bin", "gone")), "update", "o");
            Require(cliNone.Code == 1 && cliNone.Out.Length == 1 && cliNone.Err.Any(l => l.StartsWith("error tools_incomplete: ")),
                "--cli with longshot-build gone must say so as one error event.");
            using (var own = JsonDocument.Parse(Events.Error("tool_failed", "a \"quoted\" text")))
                Require(own.RootElement.GetProperty("v").GetInt32() == 1 && own.RootElement.GetProperty("text").GetString() == "a \"quoted\" text",
                    "The builder's own error event must be a version 1 event.");
            Console.WriteLine($"Windows Builder --cli checks passed ({checks} assertions). Only an authored stand-in for longshot-build was run.");
            return 0;
        }
        finally
        {
            foreach (var (key, value) in saved) Environment.SetEnvironmentVariable(key, value);
            Directory.Delete(root, recursive: true);
        }
    }
}
