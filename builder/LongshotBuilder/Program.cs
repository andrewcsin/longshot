using System.IO;
using System.Runtime.InteropServices;
using System.Text;

namespace LongshotBuilder;

/// The Windows builder has no window: players use the Longshot Launcher, which builds and starts the game. What is left:
///   LongshotBuilder.exe --cli <longshot-build's arguments>   (RecompLauncher, through the setup) no window: longshot-build
///                                                           with --json, its events (docs/dev/reference/build-events.md) on
///                                                           stdout as they are, a person's text of them on stderr, and its
///                                                           exit code as ours
///   LongshotBuilder.exe                                     anything else: a message, get the Longshot Launcher
static class Program
{
    /// Where players get the launcher (docs/user/getting-started.md)
    public const string LauncherDownload = "https://longshot.magicbean.dev/download";

    public const string UseTheLauncher =
        "The Longshot Builder has no window of its own: the Longshot Launcher builds the game and starts it. Get the launcher from " +
        LauncherDownload;

    // (RecompLauncher) --cli <longshot-build's arguments>: no window. Why it stopped is always an error event on stdout (the
    // stream a launcher reads), longshot-build's own or, when it could not say one, ours; and "error <code>: <text>" on stderr
    [STAThread]
    static int Main(string[] args)
    {
        if (args.Length > 0 && args[0] == "--cli")
        {
            try { _ = BuilderHome.Base; }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException or ArgumentException)
            {
                var why = "The Builder home could not be opened. " + error.Message;
                using var output = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false)) { AutoFlush = true };
                output.WriteLine(Events.Error("builder_home", why));
                Console.Error.WriteLine("error builder_home: " + why);
                return 1;
            }
            return Cli(args.Skip(1).ToList());
        }
        Say(UseTheLauncher);
        return 1;
    }

    internal static int Cli(List<string> args, Tools? found = null)
    {
        using var stdout = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false)) { AutoFlush = true };
        var stderr = Console.Error;
        var tools = found ?? Tools.Find();
        if (tools == null)
        {
            const string missing = "The build tools were not found next to this program: unpack the whole LongshotBuilder zip again.";
            stdout.WriteLine(Events.Error("tools_incomplete", missing));
            stderr.WriteLine("error tools_incomplete: " + missing);
            return 1;
        }
        var done = new ManualResetEventSlim();
        var exit = 0;
        var last = -1;
        var runner = new Runner(tools, args);
        runner.Line += line =>
        {
            lock (stdout) stdout.WriteLine(line);
            if (Events.Read(line) is { } e && Events.Describe(e.Type, e.Event, ref last) is { } text)
                lock (stdout) stderr.WriteLine(text);
        };
        runner.Text += text => { lock (stdout) stderr.WriteLine(text); };
        runner.Finished += (code, own) =>
        {
            exit = code;
            if (own != null)
                lock (stdout)
                {
                    stdout.WriteLine(own);
                    if (Events.Read(own) is { } e && Events.Describe(e.Type, e.Event, ref last) is { } text) stderr.WriteLine(text);
                }
            done.Set();
        };
        runner.Start();
        done.Wait();
        return exit;
    }

    /// A message on stderr (for whoever started this from a command line or a script) and in a message box
    static void Say(string text)
    {
        try { Console.Error.WriteLine(text); } catch (IOException) { }
        try { MessageBoxW(IntPtr.Zero, text, "Longshot Builder", 0x40 /* MB_ICONINFORMATION */); }
        catch (Exception e) when (e is DllNotFoundException or EntryPointNotFoundException) { }   // (no user32: a server core, a test)
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern int MessageBoxW(IntPtr owner, string text, string caption, uint type);
}
