using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Platform.Storage;
using Avalonia.Threading;

namespace Sm3dlInstaller;

public partial class MainWindow : Window
{
    readonly Engine engine = new();
    readonly List<TextBlock> stepRows = new();
    readonly StringBuilder log = new();
    CancellationTokenSource? cts;
    string? sdFolder;
    bool logDirty;

    public MainWindow()
    {
        InitializeComponent();
        Subtitle.Text = "Installer " + Engine.Version + " · builds the game on this computer from your own dump";
        WorkBox.Text = Engine.DefaultWork();
        WorkHint.Text = "The installer's Python, the Switch tools and the build go here (about 3 GB). Keep it to make later updates quick.";
        foreach (var s in Engine.Steps)
        {
            var t = new TextBlock { Text = "○  " + s, Foreground = Brushes.Gray, FontSize = 14 };
            stepRows.Add(t);
            StepList.Children.Add(t);
        }

        DumpButton.Click += async (_, _) => { var f = await PickFile("Your Super Mario 3D Land dump", "*.3ds", "*.cci"); if (f != null) SetDump(f); };
        TexButton.Click += async (_, _) => { var f = await PickFile("The HD texture pack", "*.zip", "*.7z", "*.rar"); if (f != null) TexBox.Text = f; UpdateInstall(); };
        foreach (var r in new[] { TexHd, TexOwn, TexNone })
            r.IsCheckedChanged += (_, _) => { TexOwnRow.IsEnabled = TexOwn.IsChecked == true; UpdateInstall(); };
        TexLink.Click += (_, _) => Open(Engine.TexturesPage);
        WorkButton.Click += async (_, _) =>
        {
            var r = await StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions { Title = "Work folder" });
            var p = r.FirstOrDefault()?.TryGetLocalPath();
            if (p != null) WorkBox.Text = Path.Combine(p, "SM3DL-nx-Build");
        };
        InstallButton.Click += (_, _) => Install();
        CancelButton.Click += (_, _) => { cts?.Cancel(); engine.Cancel(); };
        BackButton.Click += (_, _) => Show(SetupPage);
        AgainButton.Click += (_, _) => Show(SetupPage);
        DetailsToggle.IsCheckedChanged += (_, _) =>
        {
            LogBox.IsVisible = DetailsToggle.IsChecked == true;
            DetailsToggle.Content = LogBox.IsVisible ? "Hide details" : "Show details";
        };
        RefreshButton.Click += (_, _) => FindCards();
        CardBox.SelectionChanged += (_, _) => CopyButton.IsEnabled = CardBox.SelectedItem != null;
        CopyButton.Click += (_, _) => Copy();
        OpenButton.Click += (_, _) => { if (sdFolder != null) Open(sdFolder); };

        DragDrop.SetAllowDrop(this, true);
        AddHandler(DragDrop.DropEvent, (_, e) =>
        {
#pragma warning disable CS0618 // DataTransfer is Avalonia 12's
            foreach (var f in e.Data.GetFiles() ?? Enumerable.Empty<IStorageItem>())
            {
                var p = f.TryGetLocalPath();
                if (p == null) continue;
                var ext = Path.GetExtension(p).ToLowerInvariant();
                if (ext is ".3ds" or ".cci") SetDump(p);
                else if (ext is ".zip" or ".7z" or ".rar" || Directory.Exists(p)) { TexBox.Text = p; TexOwn.IsChecked = true; }
            }
#pragma warning restore CS0618
        });

        engine.Log += line => { lock (log) { log.AppendLine(line); logDirty = true; } };
        engine.StepChanged += (i, ok) => Dispatcher.UIThread.Post(() => MarkStep(i, ok));
        engine.Progress += v => Dispatcher.UIThread.Post(() =>
        {
            var bar = DonePage.IsVisible ? CopyBar : Bar;
            bar.IsIndeterminate = v == null;
            if (v != null) bar.Value = v.Value * bar.Maximum;
        });
        DispatcherTimer.Run(() =>
        {
            if (!logDirty) return true;
            lock (log) { LogBox.Text = log.ToString(); logDirty = false; }
            LogBox.CaretIndex = LogBox.Text?.Length ?? 0;
            return true;
        }, TimeSpan.FromMilliseconds(250));
    }

    void SetDump(string path)
    {
        DumpBox.Text = path;
        UpdateInstall();
    }

    // Install: a dump, and a pack when "a pack I downloaded" is chosen
    void UpdateInstall() =>
        InstallButton.IsEnabled = File.Exists(DumpBox.Text) && (TexOwn.IsChecked != true || !string.IsNullOrWhiteSpace(TexBox.Text));

    async Task<string?> PickFile(string title, params string[] patterns)
    {
        var r = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
        {
            Title = title, AllowMultiple = false,
            FileTypeFilter = new[] { new FilePickerFileType(title) { Patterns = patterns }, FilePickerFileTypes.All },
        });
        return r.FirstOrDefault()?.TryGetLocalPath();
    }

    static void Open(string target)
    {
        try
        {
            if (Engine.IsWindows) Process.Start(new ProcessStartInfo(target) { UseShellExecute = true });
            else Process.Start(Engine.IsMac ? "open" : "xdg-open", target);
        }
        catch { }
    }

    void Show(Control page)
    {
        SetupPage.IsVisible = page == SetupPage;
        ProgressPage.IsVisible = page == ProgressPage;
        DonePage.IsVisible = page == DonePage;
    }

    void MarkStep(int i, bool? ok)
    {
        var t = stepRows[i];
        (string mark, IBrush brush, FontWeight weight) = ok switch
        {
            null => ("▶  ", (IBrush)Brushes.White, FontWeight.SemiBold),
            true => ("✓  ", new SolidColorBrush(Color.Parse("#7FD08A")), FontWeight.Normal),
            false => ("✗  ", new SolidColorBrush(Color.Parse("#FF8A8A")), FontWeight.SemiBold),
        };
        (t.Text, t.Foreground, t.FontWeight) = (mark + Engine.Steps[i], brush, weight);
    }

    async void Install()
    {
        var o = new Options
        {
            Dump = DumpBox.Text ?? "",
            HdTextures = TexHd.IsChecked == true,
            Textures = TexOwn.IsChecked == true && !string.IsNullOrWhiteSpace(TexBox.Text) ? TexBox.Text : null,
            Work = WorkBox.Text ?? Engine.DefaultWork(),
        };
        for (int i = 0; i < stepRows.Count; i++)
        {
            stepRows[i].Text = "○  " + Engine.Steps[i];
            stepRows[i].Foreground = Brushes.Gray;
            stepRows[i].FontWeight = FontWeight.Normal;
        }
        lock (log) { log.Clear(); logDirty = true; }
        ErrorText.Text = "";
        ProgressTitle.Text = "Installing… (you can leave this running)";
        CancelButton.IsVisible = true;
        BackButton.IsVisible = false;
        Show(ProgressPage);
        cts = new CancellationTokenSource();
        try
        {
            sdFolder = await Task.Run(() => engine.RunAsync(o, cts.Token));
            DoneText.Text = "Everything for the SD card is in " + sdFolder + " (the folder switch/sm3dl)." +
                            (o.HdTextures ? " With HD textures: " + Engine.TexturesCredit + "." : o.Textures != null ? " The HD textures are included." : "");
            CopyText.Text = "";
            CopyBar.IsVisible = false;
            FindCards();
            Show(DonePage);
        }
        catch (OperationCanceledException)
        {
            ProgressTitle.Text = "Stopped.";
            ErrorText.Text = "Install again to go on: what is done is kept.";
            CancelButton.IsVisible = false;
            BackButton.IsVisible = true;
        }
        catch (InstallException e)
        {
            ProgressTitle.Text = "The install stopped.";
            ErrorText.Text = e.Message;
            CancelButton.IsVisible = false;
            BackButton.IsVisible = true;
            DetailsToggle.IsChecked = true;
        }
    }

    void FindCards()
    {
        var cards = Engine.Cards();
        CardBox.ItemsSource = cards.Select(c => c.Label).ToList();
        CardBox.Tag = cards;
        CardBox.SelectedIndex = cards.Count > 0 ? 0 : -1;
        CopyButton.IsEnabled = cards.Count > 0;
    }

    async void Copy()
    {
        if (sdFolder == null || CardBox.Tag is not List<Engine.Card> cards || CardBox.SelectedIndex < 0) return;
        var card = cards[CardBox.SelectedIndex];
        CopyButton.IsEnabled = false;
        CopyBar.IsVisible = true;
        CopyText.Text = "Copying to " + card.Root + "…";
        try
        {
            await Task.Run(() => engine.CopyToCard(sdFolder, card.Root, CancellationToken.None));
            CopyText.Text = "Copied to " + card.Root + " and read back. Eject the card safely before taking it out.";
        }
        catch (Exception e)
        {
            CopyText.Text = "The copy failed: " + e.Message;
        }
        CopyButton.IsEnabled = true;
    }

    // ---- headless pictures of each page (--screenshots) ------------------------------------------------------------

    public static void Screenshots(string dir)
    {
        Directory.CreateDirectory(dir);
        var w = new MainWindow();
        w.Show();
        void Shot(string name)
        {
            Dispatcher.UIThread.RunJobs();
            w.CaptureRenderedFrame()?.Save(Path.Combine(dir, name + ".png"));
        }
        Shot("1-setup");
        w.SetDump(Engine.IsWindows ? @"C:\Users\Player\Downloads\Super Mario 3D Land (USA).3ds" : "/home/player/Downloads/Super Mario 3D Land (USA).3ds");
        Shot("2-setup-filled");
        w.TexOwn.IsChecked = true;
        w.TexBox.Text = "SM3DL 4K 1.2.0b (1080p).7z";
        Shot("2b-setup-own-pack");
        w.TexHd.IsChecked = true;
        w.Show(w.ProgressPage);
        for (int i = 0; i < 4; i++) w.MarkStep(i, true);
        w.MarkStep(4, null);
        w.Bar.IsIndeterminate = false;
        w.Bar.Value = 40;
        Shot("3-progress");
        w.DetailsToggle.IsChecked = true;
        w.LogBox.Text = "[3/6] shaders: opening the template with your game and compiling it for the Switch (a few minutes)\n";
        Shot("4-progress-details");
        w.MarkStep(4, false);
        w.ProgressTitle.Text = "The install stopped.";
        w.ErrorText.Text = "this is not Super Mario 3D Land (USA) (title 0004000000053f00): the USA cartridge is needed";
        w.CancelButton.IsVisible = false;
        w.BackButton.IsVisible = true;
        Shot("5-error");
        w.sdFolder = "/home/player/SM3DL-nx-Build/sd";
        w.DoneText.Text = "Everything for the SD card is in " + w.sdFolder + " (the folder switch/sm3dl). With HD textures: " + Engine.TexturesCredit + ".";
        w.CardBox.ItemsSource = new[] { "SWITCH SD (/media/player/SWITCH SD), 128 GB, 41.2 GB free, Switch card" };
        w.CardBox.SelectedIndex = 0;
        w.CopyButton.IsEnabled = true;
        w.Show(w.DonePage);
        Shot("6-done");
    }
}
