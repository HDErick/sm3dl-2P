// SM3DL-nx installer: the window (Avalonia), or without one:
//   SM3DL-nx-Installer --cli --dump <.3ds> [--hd-textures | --hd-pak <file> | --textures <pack>] [--work <dir>]
//                      [--copy-to <card root>]
//                      [--source <folder or .zip>] [--libuam <file>] [--shaders <file>] [--no-shaders]
//   SM3DL-nx-Installer --screenshots <dir>      the window's pages as PNG files (headless; for checking the layout)
using System;
using System.IO;
using System.Threading;
using Avalonia;
using Avalonia.Headless;

namespace Sm3dlInstaller;

static class Program
{
    [STAThread]
    public static int Main(string[] args)
    {
        if (args.Length > 0 && args[0] == "--cli")
        {
            // a window program on Windows: write to the terminal that started it
            if (OperatingSystem.IsWindows() && AttachConsole(-1))
            {
                var o = new StreamWriter(Console.OpenStandardOutput()) { AutoFlush = true };
                Console.SetOut(o);
                Console.SetError(o);
            }
            return Cli(args);
        }
        if (args.Length == 2 && args[0] == "--screenshots")
        {
            AppBuilder.Configure<App>().UseSkia().UseHeadless(new AvaloniaHeadlessPlatformOptions { UseHeadlessDrawing = false })
                      .WithInterFont().SetupWithoutStarting();
            MainWindow.Screenshots(args[1]);
            return 0;
        }
        BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
        return 0;
    }

    [System.Runtime.InteropServices.DllImport("kernel32.dll")]
    static extern bool AttachConsole(int processId);

    public static AppBuilder BuildAvaloniaApp() =>
        AppBuilder.Configure<App>().UsePlatformDetect().WithInterFont().LogToTrace();

    static int Cli(string[] args)
    {
        var o = new Options();
        string? copyTo = null;
        for (int i = 1; i < args.Length; i++)
        {
            string Next() => i + 1 < args.Length ? args[++i] : throw new ArgumentException(args[i] + " needs a value");
            switch (args[i])
            {
                case "--dump": o.Dump = Path.GetFullPath(Next()); break;
                case "--textures": o.Textures = Path.GetFullPath(Next()); break;
                case "--hd-textures": o.HdTextures = true; break;
                case "--hd-pak": o.HdTextures = true; o.HdPak = Path.GetFullPath(Next()); break;
                case "--work": o.Work = Path.GetFullPath(Next()); break;
                case "--source": o.Source = Path.GetFullPath(Next()); break;
                case "--libuam": o.Libuam = Path.GetFullPath(Next()); break;
                case "--shaders": o.Shaders = Path.GetFullPath(Next()); break;
                case "--no-shaders": o.NoShaders = true; break;
                case "--copy-to": copyTo = Path.GetFullPath(Next()); break;
                default: Console.Error.WriteLine("unknown option " + args[i]); return 2;
            }
        }
        var e = new Engine();
        e.Log += Console.WriteLine;
        e.StepChanged += (s, ok) => Console.WriteLine(ok == null ? $"== {s + 1}/{Engine.Steps.Length} {Engine.Steps[s]}"
                                                     : ok == true ? $"== done: {Engine.Steps[s]}" : $"== FAILED: {Engine.Steps[s]}");
        try
        {
            var sd = e.RunAsync(o, CancellationToken.None).GetAwaiter().GetResult();
            Console.WriteLine("READY: " + sd);
            if (copyTo != null)
            {
                e.CopyToCard(sd, copyTo, CancellationToken.None).GetAwaiter().GetResult();
                Console.WriteLine("COPIED: " + copyTo);
            }
            return 0;
        }
        catch (InstallException x)
        {
            Console.WriteLine("ERROR: " + x.Message);
            return 1;
        }
    }
}
