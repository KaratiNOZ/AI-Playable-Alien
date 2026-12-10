using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Data;
using System.Windows.Documents;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Markup;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Rectangle = System.Windows.Shapes.Rectangle;
using Shape = System.Windows.Shapes.Shape;
using System.Windows.Threading;
using Forms = System.Windows.Forms;

[assembly: AssemblyTitle("Gagen's Playable Alien")]
[assembly: AssemblyProduct("Gagen's Playable Alien")]
[assembly: AssemblyDescription("Gagen's Playable Alien installer")]

internal static class Program
{
    internal const string Name = "Gagen's Playable Alien";

    [STAThread]
    private static int Main(string[] args)
    {
        if (args.Length != 0)
        {
            try { return Worker.Run(args); }
            catch (Exception error) { MessageBox.Show(error.ToString(), Name); return 5; }
        }

        var app = new Application();
        try
        {
            using (var layout = Assembly.GetExecutingAssembly().GetManifestResourceStream("Launcher.xaml"))
            {
                var window = (Window)XamlReader.Load(layout);
                new Launcher(window).Bind();
                return app.Run(window);
            }
        }
        catch (Exception error)
        {
            MessageBox.Show(error.ToString(), Name, MessageBoxButton.OK, MessageBoxImage.Error);
            return 5;
        }
    }
}

internal static class Worker
{
    internal static readonly string Root = AppDomain.CurrentDomain.BaseDirectory;
    private static readonly string Executable = Path.Combine(Root, "AlienModSetupWorker.exe");

    private static string Quote(string value)
    {
        return "\"" + Regex.Replace(value, "(\\\\*)(\"|$)", match =>
            new string('\\', match.Groups[1].Length * 2 + (match.Groups[2].Length == 0 ? 0 : 1)) +
            match.Groups[2].Value) + "\"";
    }

    internal static int Run(string[] args)
    {
        var info = new ProcessStartInfo(Executable, string.Join(" ", args.Select(Quote)))
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            WorkingDirectory = Root
        };
        using (var process = Process.Start(info))
        {
            process.WaitForExit();
            return process.ExitCode;
        }
    }

    internal static Task<Reply> Request(params string[] args)
    {
        return Task.Run(() =>
        {
            var temporary = Path.GetTempFileName();
            try
            {
                var discover = args[0] == "--find";
                var command = discover ? new[] { "--find", temporary } :
                    args.Concat(new[] { "--report", temporary }).ToArray();
                int code = Run(command);
                return new Reply(code, File.ReadAllText(temporary, discover ? Encoding.UTF8 : Encoding.Unicode));
            }
            finally { File.Delete(temporary); }
        });
    }

    internal sealed class Reply
    {
        internal readonly int Code;
        internal readonly string Text;
        internal Reply(int code, string text) { Code = code; Text = text; }
    }
}

internal sealed class GameStatus
{
    internal readonly bool Valid, Installed, Backup, Restore, Levels, Different;
    internal readonly bool Observed, PackageKnown, TreeSource, Library, Injector;
    internal readonly string Folder;
    internal bool HasRequiredFiles { get { return TreeSource && Library && Injector; } }

    internal GameStatus() { Folder = ""; }

    internal GameStatus(Worker.Reply reply)
    {
        var fields = reply.Text.Split('\n');
        if (reply.Code != 0 || (fields.Length != 7 && fields.Length != 10))
            throw new IOException("AlienModSetupWorker.exe (" + reply.Code + ")\n" + reply.Text);
        Observed = true;
        Folder = fields[0];
        Valid = fields[1] == "1";
        Installed = fields[2] == "1";
        Backup = fields[3] == "1";
        Restore = fields[4] == "1";
        Levels = fields[5] == "1";
        Different = fields[6] == "0";
        PackageKnown = fields.Length == 10;
        if (PackageKnown)
        {
            TreeSource = fields[7] == "1";
            Library = fields[8] == "1";
            Injector = fields[9] == "1";
        }
    }
}

internal sealed class Launcher
{
    private enum Page { Home, Setup, Logs, Links, Confirm }

    private static readonly string[] Languages = { "English", "Русский", "Español", "日本語", "简体中文", "Français" };
    private static readonly string[] ThemeNames = { "Coal", "Night", "Khaki", "Snow" };
    private static readonly string[] PaletteKeys = { "bg", "panel", "rule", "ink", "dim", "acc", "accink", "ok", "red" };
    private static readonly string[][] Palettes =
    {
        new[] { "#101010", "#181818", "#2a2a2a", "#f1efe9", "#8f8d86", "#ff5a36", "#180803", "#7fd18a", "#ff6b57" },
        new[] { "#0b0f17", "#121826", "#222c40", "#e8eef9", "#8896b0", "#6ea8ff", "#06122a", "#7fd6a8", "#ff7a6b" },
        new[] { "#0f110b", "#171a10", "#2a2f1d", "#e5e8d3", "#8e9578", "#b5d334", "#141a02", "#b5d334", "#ff7a5f" },
        new[] { "#f4f4f0", "#ffffff", "#dcdcd4", "#151515", "#706f68", "#151515", "#f4f4f0", "#2f7d4f", "#b3261e" }
    };
    private static readonly Regex LogHeader = new Regex(
        @"^\d{4}-\d{2}-\d{2}(?: \d{2}:\d{2}:\d{2}  \S+  \[(?<code>\d+)\]|T\d{2}:\d{2}:\d{2})\r?$",
        RegexOptions.Multiline | RegexOptions.CultureInvariant);
    private static readonly Dictionary<string, string> Links = new Dictionary<string, string>
    {
        { "NexusLink", "https://www.nexusmods.com/alienisolation/mods/181" },
        { "RepoLink", "https://github.com/KaratiNOZ/AI-Playable-Alien" },
        { "ReleasesLink", "https://github.com/KaratiNOZ/AI-Playable-Alien/releases" },
        { "DiscordLink", "https://discord.gg/tNUWtQ6m9m" },
        { "VideoLink", "https://www.youtube.com/@pirlet8014" },
        { "FontLink", "https://github.com/jpt/barlow" }
    };
    private readonly Dictionary<string, string[]> strings = ReadStrings();
    private readonly string settings = Path.Combine(Worker.Root, "AlienModUI.ini");
    private readonly string logPath;
    private readonly Window window;
    private readonly DispatcherTimer pathDelay = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(350) };
    private readonly DispatcherTimer toastTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(1800) };
    private readonly StringBuilder errors = new StringBuilder();
    private FontFamily headingFont, bodyFont;
    private GameStatus game = new GameStatus();
    private Page page;
    private int language, theme, stateRevision;
    private bool busy, checking, updatingPath, componentsInitialized, showErrors;
    private bool checkingForUpdate, verifyingFiles;
    private int activeIssues;
    private int updatePercent = -1;
    private string statusKey = "Finding";
    private readonly string version;
    private readonly string launcherVersion = ((AssemblyInformationalVersionAttribute)Attribute.GetCustomAttribute(
        Assembly.GetExecutingAssembly(), typeof(AssemblyInformationalVersionAttribute))).InformationalVersion;
    private bool? verified;
    private string verifiedFolder;
    private int verifiedComponents;
    private Page confirmationParent;
    private IInputElement returnFocus, confirmationFocus;
    private string pendingAction;
    private TaskCompletionSource<bool> confirmation;

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern uint GetPrivateProfileString(string section, string key, string fallback,
        StringBuilder value, uint size, string file);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern bool WritePrivateProfileString(string section, string key, string value, string file);

    [DllImport("dwmapi.dll")]
    private static extern int DwmSetWindowAttribute(IntPtr window, int attribute, ref int value, int size);

    internal Launcher(Window window)
    {
        this.window = window;
        var localized = Array.IndexOf(new[] { "en", "ru", "es", "ja", "zh", "fr" },
            CultureInfo.CurrentUICulture.TwoLetterISOLanguageName);
        if (!int.TryParse(ReadSetting("language"), out language) || language < 0 || language >= Languages.Length)
            language = Math.Max(0, localized);
        var savedTheme = ReadSetting("theme");
        theme = Array.IndexOf(ThemeNames, savedTheme);
        if (theme < 0) theme = savedTheme == "Ice" ? 1 : savedTheme == "Terminal" ? 2 : 0;
        logPath = FindLog();
        var versionPath = Path.Combine(Worker.Root, "data", "setup-version.txt");
        version = File.Exists(versionPath) ? File.ReadAllText(versionPath).Trim() : "";
    }

    private T Element<T>(string name) where T : class { return (T)window.FindName(name); }
    private Button Button(string name) { return Element<Button>(name); }
    private TextBox PathBox { get { return Element<TextBox>("GamePath"); } }
    private string Text(string key) { return strings[key][language]; }

    private static Dictionary<string, string[]> ReadStrings()
    {
        var result = new Dictionary<string, string[]>();
        using (var reader = new StreamReader(Assembly.GetExecutingAssembly().GetManifestResourceStream("strings.h")))
        {
            string row;
            while ((row = reader.ReadLine()) != null)
            {
                int suffix = row.LastIndexOf("// ", StringComparison.Ordinal);
                if (suffix < 0) continue;
                var values = Regex.Matches(row.Substring(0, suffix), "L\"((?:\\\\.|[^\"\\\\])*)\"");
                if (values.Count == Languages.Length)
                    result.Add(row.Substring(suffix + 3).Trim(),
                        values.Cast<Match>().Select(value => Regex.Unescape(value.Groups[1].Value)).ToArray());
            }
        }
        using (var reader = new StreamReader(Assembly.GetExecutingAssembly().GetManifestResourceStream("ui.tsv")))
        {
            string row;
            while ((row = reader.ReadLine()) != null)
            {
                if (row.Length == 0) continue;
                var columns = row.Split('\t');
                if (columns.Length != Languages.Length + 1)
                    throw new FormatException("Invalid UI string: " + columns[0]);
                result.Add(columns[0], columns.Skip(1).ToArray());
            }
        }
        return result;
    }

    internal void Bind()
    {
        var pack = new Uri("pack://application:,,,/AlienModSetup;component/");
        window.Icon = BitmapFrame.Create(new Uri(pack, "assets/launcher.ico"));
        headingFont = new FontFamily(pack, "./assets/#Unbounded, Bahnschrift");
        bodyFont = new FontFamily(pack, "./assets/#Inter Tight, Segoe UI");
        window.Resources["HeadingFont"] = headingFont;
        window.Resources["BodyFont"] = bodyFont;
        var pattern = new PosterPattern(headingFont, VisualTreeHelper.GetDpi(window).PixelsPerDip);
        pattern.SetResourceReference(PosterPattern.StrokeProperty, "rule");
        Element<Grid>("BackgroundPattern").Children.Add(pattern);
        var title = new PosterLabel(new[] { "PLAYABLE", "ALIEN" }, headingFont, 86, -0.05, 0.96, 1);
        title.SetResourceReference(PosterLabel.BrushProperty, "ink");
        Element<Grid>("PosterTitle").Children.Add(title);
        AutomationProperties.SetName(Element<Grid>("PosterTitle"), "PLAYABLE ALIEN");

        Button("MinimizeWindow").Click += (sender, args) => SystemCommands.MinimizeWindow(window);
        Button("MaximizeWindow").Click += (sender, args) =>
        {
            if (window.WindowState == WindowState.Maximized) SystemCommands.RestoreWindow(window);
            else SystemCommands.MaximizeWindow(window);
        };
        Button("CloseWindow").Click += (sender, args) => SystemCommands.CloseWindow(window);
        window.StateChanged += (sender, args) => WindowCaptionLabels();

        var selector = Element<ComboBox>("Language");
        selector.ItemsSource = Languages;
        selector.SelectedIndex = language;
        selector.SelectionChanged += (sender, args) =>
        {
            language = selector.SelectedIndex;
            if (language < 0) return;
            try { SaveSetting("language", language.ToString()); }
            catch (Exception error) { AddError(error.ToString()); }
            Relabel();
        };

        Button("HomePlay").Click += async (sender, args) =>
        {
            if (!game.Valid) Show(Page.Setup, Button("HomePlay"), PathBox);
            else await Perform(game.Installed || CurrentIssueCount() > 0 ? "--play" : "--install");
        };
        Button("HomeSettings").Click += (sender, args) => Show(Page.Setup, Button("HomeSettings"));
        Button("HomeLogs").Click += (sender, args) => { showErrors = false; Show(Page.Logs, Button("HomeLogs")); };
        Button("HomeAbout").Click += (sender, args) => Show(Page.Links, Button("HomeAbout"));
        Button("ShowIssues").Click += (sender, args) => { showErrors = true; Show(Page.Logs, Button("ShowIssues")); };
        Button("CloseDialog").Click += (sender, args) => CloseDialog();
        Button("CancelConfirm").Click += (sender, args) => FinishConfirmation(false);
        Button("AcceptConfirm").Click += (sender, args) => FinishConfirmation(true);
        window.PreviewKeyDown += OnDialogKeyDown;

        var skipIntro = Element<CheckBox>("SkipIntro");
        skipIntro.IsChecked = ReadSetting("skip_intro") == "1";
        RoutedEventHandler saveIntro = (sender, args) =>
        {
            try { SaveSetting("skip_intro", skipIntro.IsChecked == true ? "1" : "0"); }
            catch (Exception error) { AddError(error.ToString()); }
        };
        skipIntro.Checked += saveIntro;
        skipIntro.Unchecked += saveIntro;

        foreach (var link in Links)
        {
            var button = Button(link.Key);
            button.ToolTip = link.Value;
            button.Click += (sender, args) => Open(link.Value);
        }
        for (int i = 0; i < ThemeNames.Length; ++i)
        {
            int selected = i;
            var button = Button("Theme" + i);
            var halves = new Grid();
            halves.ColumnDefinitions.Add(new ColumnDefinition());
            halves.ColumnDefinitions.Add(new ColumnDefinition());
            halves.Children.Add(new Border { Background = PaletteBrush(Palettes[i][0]) });
            var accent = new Border { Background = PaletteBrush(Palettes[i][5]) };
            Grid.SetColumn(accent, 1);
            halves.Children.Add(accent);
            var marker = new Border
            {
                BorderThickness = new Thickness(2),
                Child = halves,
                Margin = new Thickness(0)
            };
            button.HorizontalContentAlignment = HorizontalAlignment.Stretch;
            button.VerticalContentAlignment = VerticalAlignment.Stretch;
            button.Content = marker;
            button.Click += (sender, args) =>
            {
                if (theme == selected) return;
                theme = selected;
                ApplyTheme();
                try { SaveSetting("theme", ThemeNames[theme]); }
                catch (Exception error) { AddError(error.ToString()); }
            };
        }

        Button("Browse").Click += (sender, args) =>
        {
            try { Browse(); }
            catch (Exception error) { AddError(error.ToString()); }
        };
        Button("Verify").Click += async (sender, args) =>
        {
            Show(Page.Home);
            await Perform("--verify");
        };
        Button("Repair").Click += async (sender, args) => await Perform("--install");
        Button("Restore").Click += async (sender, args) => await Perform("--uninstall");
        Button("CheckUpdates").Click += async (sender, args) => await CheckForUpdate(true);
        Button("OpenLogs").Click += (sender, args) => Open(Worker.Root);
        Button("ToggleErrors").Click += (sender, args) => { showErrors = !showErrors; RefreshDetails(); };
        Button("Copy").Click += (sender, args) =>
        {
            try { Clipboard.SetText(BuildReport(true)); ShowToast("PosterCopied"); }
            catch (Exception error) { AddError(error.ToString()); }
        };
        foreach (var key in new[] { "Tree", "Levels" })
        {
            var option = Element<CheckBox>(key);
            option.Checked += (sender, args) => { UpdateControls(); RefreshDetails(); };
            option.Unchecked += (sender, args) => { UpdateControls(); RefreshDetails(); };
        }
        PathBox.GotKeyboardFocus += (sender, args) => RefreshPathPreview();
        PathBox.LostKeyboardFocus += (sender, args) => RefreshPathPreview();
        Element<Grid>("PathField").SizeChanged += (sender, args) => RefreshPathPreview();
        PathBox.TextChanged += (sender, args) =>
        {
            RefreshPathPreview();
            if (updatingPath) return;
            ++stateRevision;
            checking = true;
            pathDelay.Stop();
            pathDelay.Start();
            UpdateControls();
        };
        pathDelay.Tick += async (sender, args) => { pathDelay.Stop(); await Inspect(PathBox.Text, true, false); };
        toastTimer.Tick += (sender, args) =>
        {
            toastTimer.Stop();
            Element<Border>("Toast").Visibility = Visibility.Collapsed;
        };
        window.Loaded += async (sender, args) =>
        {
            var saved = ReadSetting("game");
            if (saved.Length == 0) await Discover();
            else
            {
                int check = stateRevision + 1;
                if (!await Inspect(saved, true, true) && check == stateRevision && errors.Length == 0)
                    await Discover();
            }
            if (!await CheckForUpdate()) await ApplyDownloadedUpdate();
        };
        window.SourceInitialized += (sender, args) => ApplyCaption();
        window.Closing += (sender, args) => { if (busy) args.Cancel = true; };
        window.Closed += (sender, args) => { pathDelay.Stop(); toastTimer.Stop(); };
        ApplyTheme();
        Relabel();
        Show(Page.Home);
    }

    private void WindowCaptionLabels()
    {
        AutomationProperties.SetName(Button("MinimizeWindow"), Text("MinimizeWindow"));
        bool maximized = window.WindowState == WindowState.Maximized;
        Button("MaximizeWindow").Content = maximized ? "❐" : "□";
        AutomationProperties.SetName(Button("MaximizeWindow"), Text(maximized ? "RestoreWindow" : "MaximizeWindow"));
        AutomationProperties.SetName(Button("CloseWindow"), Text("CloseWindow"));
    }

    private void Relabel()
    {
        window.Title = Program.Name;
        WindowCaptionLabels();
        var labels = new Dictionary<string, string>
        {
            { "GameLabel", "Game" }, { "LanguageLabel", "Language" }, { "ThemeLabel", "Theme" },
            { "TreeTitle", "PosterTree" }, { "LevelsTitle", "Levels" }, { "ShortcutTitle", "PosterShortcut" },
            { "SkipIntroLabel", "PosterSkipIntro" }, { "LevelNote", "PosterNoLevels" }
        };
        foreach (var label in labels) Element<TextBlock>(label.Key).Text = Text(label.Value);
        var buttons = new Dictionary<string, string>
        {
            { "HomeSettings", "HomeSettings" }, { "HomeLogs", "PosterJournal" }, { "HomeAbout", "HomeAbout" },
            { "CheckUpdates", "CheckUpdates" }, { "ShowIssues", "PosterShow" }, { "CloseDialog", "PosterClose" },
            { "Browse", "PosterBrowse" }, { "Verify", "Verify" }, { "Repair", "PosterRepair" }, { "Restore", "Restore" },
            { "Copy", "PosterCopy" }, { "OpenLogs", "Open" }, { "ReleasesLink", "PosterReleases" },
            { "FontLink", "PosterCredit" }, { "CancelConfirm", "PosterCancel" }
        };
        foreach (var button in buttons) Button(button.Key).Content = Text(button.Value);
        for (int i = 0; i < ThemeNames.Length; ++i)
        {
            var swatch = Button("Theme" + i);
            swatch.ToolTip = Text(ThemeNames[i]);
            AutomationProperties.SetName(swatch, Text(ThemeNames[i]));
        }
        AutomationProperties.SetName(PathBox, Text("Game"));
        AutomationProperties.SetName(Element<ComboBox>("Language"), Text("Language"));
        AutomationProperties.SetName(Element<RichTextBox>("Details"), Text("PosterJournal"));
        foreach (var pair in new[] { new[] { "Tree", "PosterTree" }, new[] { "Levels", "Levels" },
                   new[] { "Shortcut", "PosterShortcut" }, new[] { "SkipIntro", "PosterSkipIntro" } })
            AutomationProperties.SetName(Element<CheckBox>(pair[0]), Text(pair[1]));
        var versionLabel = Element<TextBlock>("Version");
        versionLabel.Text = "v" + (version.Length == 0 ? launcherVersion : version);
        versionLabel.ToolTip = Text("InstallerVersion") + " " + launcherVersion;
        SetDialogTitle();
        RefreshDetails();
        UpdateControls();
    }

    private void SetDialogTitle()
    {
        var title = Element<TextBlock>("ModalTitle");
        if (page == Page.Confirm)
        {
            bool restore = pendingAction == "--uninstall";
            title.Text = Text(restore ? "PosterRestoreTitle" : "PosterContinue");
            Element<TextBlock>("ConfirmText").Text = Text(restore ? "PosterRestoreText" : "Different");
            Button("AcceptConfirm").Content = Text(restore ? "PosterReturn" : "PosterContinue");
        }
        else
        {
            title.Text = page == Page.Setup ? Text("HomeSettings") :
                page == Page.Logs ? Text("PosterJournal") : page == Page.Links ? Text("HomeAbout") : "";
        }
        AutomationProperties.SetName(Element<Grid>("Overlay"), title.Text);
    }

    private void Show(Page target, IInputElement opener = null, IInputElement preferred = null)
    {
        var previous = page;
        if (previous == Page.Home && target != Page.Home)
            returnFocus = opener ?? Keyboard.FocusedElement;
        page = target;
        bool modal = target != Page.Home;
        var poster = Element<Grid>("PosterSurface");
        var overlay = Element<Grid>("Overlay");
        overlay.Visibility = modal ? Visibility.Visible : Visibility.Collapsed;
        poster.IsEnabled = !modal;
        foreach (var item in new[] { Page.Setup, Page.Logs, Page.Links, Page.Confirm })
            Element<FrameworkElement>(item + "Page").Visibility = item == target ? Visibility.Visible : Visibility.Collapsed;
        Element<Border>("ModalFrame").Width = target == Page.Confirm ? 440 : 600;
        Element<ScrollViewer>("ModalScroll").ScrollToTop();
        SetDialogTitle();
        if (target == Page.Logs) RefreshDetails();
        UpdateControls();
        if (!modal && previous == Page.Home) return;
        var focus = modal ? preferred ?? (target == Page.Confirm ? Button("CancelConfirm") : Button("CloseDialog")) : returnFocus;
        if (!modal) returnFocus = null;
        FocusDialogElement(focus, target);
    }

    private void FocusDialogElement(IInputElement element, Page expected)
    {
        window.Dispatcher.BeginInvoke(DispatcherPriority.Input, new Action(() =>
        {
            if (page != expected) return;
            var control = element as UIElement;
            if (control == null || !control.IsVisible || !control.IsEnabled)
                control = Button(expected == Page.Home ? "HomeSettings" : "CloseDialog");
            Keyboard.Focus(control);
            var field = control as FrameworkElement;
            if (field != null && page != Page.Home) field.BringIntoView();
        }));
    }

    private void OnDialogKeyDown(object sender, KeyEventArgs args)
    {
        if (page == Page.Home || args.Key != Key.Escape) return;
        Element<ComboBox>("Language").IsDropDownOpen = false;
        args.Handled = true;
        CloseDialog();
    }

    private void CloseDialog()
    {
        if (page == Page.Confirm) FinishConfirmation(false);
        else Show(Page.Home);
    }

    private Task<bool> ConfirmAsync(string action)
    {
        if (confirmation != null) return Task.FromResult(false);
        confirmation = new TaskCompletionSource<bool>();
        var task = confirmation.Task;
        pendingAction = action;
        confirmationParent = page;
        confirmationFocus = Keyboard.FocusedElement;
        Show(Page.Confirm);
        return task;
    }

    private void FinishConfirmation(bool accepted)
    {
        if (confirmation == null) return;
        var pending = confirmation;
        confirmation = null;
        Show(confirmationParent, null, confirmationFocus);
        confirmationFocus = null;
        pending.TrySetResult(accepted);
    }

    private static SolidColorBrush PaletteBrush(string color)
    {
        return PaletteBrush((Color)ColorConverter.ConvertFromString(color));
    }

    private static SolidColorBrush PaletteBrush(Color color)
    {
        var brush = new SolidColorBrush(color);
        brush.Freeze();
        return brush;
    }

    private void ApplyTheme()
    {
        var colors = Palettes[theme];
        for (int i = 0; i < PaletteKeys.Length; ++i)
            window.Resources[PaletteKeys[i]] = PaletteBrush(colors[i]);
        var accent = ((SolidColorBrush)window.Resources["acc"]).Color;
        Func<byte, byte> brighten = channel => (byte)Math.Min(255, Math.Round(channel * 1.08));
        window.Resources["accHover"] = PaletteBrush(Color.FromRgb(brighten(accent.R), brighten(accent.G), brighten(accent.B)));
        foreach (var link in Links.Keys) Button(link).Tag = theme == 3 ? "Light" : null;
        for (int i = 0; i < ThemeNames.Length; ++i)
        {
            var marker = (Border)Button("Theme" + i).Content;
            marker.SetResourceReference(Border.BorderBrushProperty, i == theme ? "ink" : "rule");
        }
        ApplyCaption();
    }

    private void ApplyCaption()
    {
        var handle = new WindowInteropHelper(window).Handle;
        if (handle == IntPtr.Zero) return;
        int dark = theme == 3 ? 0 : 1;
        if (DwmSetWindowAttribute(handle, 20, ref dark, sizeof(int)) != 0)
            DwmSetWindowAttribute(handle, 19, ref dark, sizeof(int));
        int square = 1;
        DwmSetWindowAttribute(handle, 33, ref square, sizeof(int));
    }

    private void RefreshPathPreview()
    {
        string path = PathBox.Text;
        Element<Grid>("PathField").ToolTip = path;
        PathBox.ToolTip = path;
        Element<Border>("PathPreview").Visibility = PathBox.IsKeyboardFocused ? Visibility.Collapsed : Visibility.Visible;
        var tail = Element<TextBlock>("PathTail");
        double room = Element<Grid>("PathField").ActualWidth;
        if (room <= 0 || path.Length == 0) { tail.Text = path; return; }
        double dpi = VisualTreeHelper.GetDpi(window).PixelsPerDip;
        Func<string, bool> fits = value => PosterTypography.Text(value, bodyFont, FontWeights.Normal, tail.FontSize, dpi).Width <= room;
        if (fits(path)) { tail.Text = path; return; }
        var elements = StringInfo.ParseCombiningCharacters(path);
        int start = 0, end = elements.Length;
        while (start < end)
        {
            int mid = (start + end) / 2;
            if (fits("…" + path.Substring(elements[mid]))) end = mid;
            else start = mid + 1;
        }
        tail.Text = start < elements.Length ? "…" + path.Substring(elements[start]) : "…";
    }

    private void ShowToast(string key)
    {
        Element<TextBlock>("ToastText").Text = Text(key);
        Element<Border>("Toast").Visibility = Visibility.Visible;
        toastTimer.Stop();
        toastTimer.Start();
    }

    private void UpdateControls()
    {
        Button("CheckUpdates").IsEnabled = !busy && !checking && Updater.ParseVersion(version) != null;
        RefreshUpdateProgress();
        bool ready = !busy && !checking && game.Valid;
        bool components = Components() != 0;
        bool runtimeAvailable = !game.PackageKnown || (game.Library && game.Injector);
        Button("Repair").IsEnabled = ready && components && runtimeAvailable;
        Button("Verify").IsEnabled = ready && components;
        Button("Restore").IsEnabled = ready && game.Restore;
        Button("Browse").IsEnabled = !busy;
        Element<ComboBox>("Language").IsEnabled = !busy;
        PathBox.IsEnabled = !busy;
        Element<CheckBox>("Tree").IsEnabled = !busy && game.Observed && (!game.PackageKnown || game.TreeSource);
        Element<CheckBox>("Shortcut").IsEnabled = !busy && game.Observed && (!game.PackageKnown || game.Injector);
        Element<CheckBox>("Levels").IsEnabled = !busy && game.Levels;
        Element<TextBlock>("LevelNote").Visibility = game.Observed && !game.Levels ? Visibility.Visible : Visibility.Collapsed;
        UpdateGameViews();
        UpdatePoster();
    }

    private int CurrentIssueCount()
    {
        int issues = activeIssues;
        if (game.Valid && game.PackageKnown && !game.HasRequiredFiles) issues = Math.Max(1, issues);
        if (FileState() == "FilesBad") issues = Math.Max(1, issues);
        if (game.Valid && game.Different) issues = Math.Max(1, issues);
        return issues;
    }

    private void UpdatePoster()
    {
        var progress = Element<ProgressBar>("Progress");
        var label = Element<TextBlock>("Status");
        var square = Element<Rectangle>("StatusMark");
        var play = Button("HomePlay");
        var show = Button("ShowIssues");
        bool work = busy && statusKey != "Done" && statusKey != "Restored" && statusKey != "Verified" && statusKey != "Failed";
        int issues = CurrentIssueCount();
        string state, tone, action;
        progress.Visibility = verifyingFiles ? Visibility.Visible : Visibility.Collapsed;
        show.Visibility = Visibility.Collapsed;
        if (verifyingFiles)
        {
            state = string.Format(CultureInfo.CurrentCulture, Text("PosterChecking"), (int)progress.Value);
            tone = "acc";
            action = "PosterPlay";
        }
        else if (work || checking)
        {
            state = Text(checking && !busy ? "Finding" : statusKey);
            tone = "acc";
            action = "PosterPlay";
        }
        else if (!game.Valid)
        {
            state = Text("NotFound");
            tone = "red";
            action = "PosterChoose";
        }
        else if (issues > 0)
        {
            state = string.Format(CultureInfo.CurrentCulture, Text("PosterIssues"), issues);
            tone = "red";
            action = "PosterPlay";
            show.Visibility = Visibility.Visible;
        }
        else if (!game.Installed)
        {
            state = Text("PosterNotInstalled");
            tone = "dim";
            action = "PosterInstall";
        }
        else
        {
            state = Text("PosterReady");
            tone = "ok";
            action = "PosterPlay";
        }
        label.Text = state;
        label.ToolTip = state;
        square.SetResourceReference(Shape.FillProperty, tone);
        string caption = Text(action);
        if ((string)play.Tag != caption)
        {
            play.Tag = caption;
            var tracked = new PosterLabel(new[] { caption }, headingFont, 28, -0.03, 1.0,
                VisualTreeHelper.GetDpi(window).PixelsPerDip);
            tracked.SetBinding(PosterLabel.BrushProperty, new Binding("Foreground") { Source = play });
            play.Content = new Viewbox { Child = tracked, Stretch = Stretch.Uniform, StretchDirection = StretchDirection.DownOnly };
            AutomationProperties.SetName(play, caption);
        }
        bool installable = Components() != 0 && (!game.PackageKnown || (game.Library && game.Injector));
        play.IsEnabled = !busy && !checking && (game.Installed || !game.Valid || issues > 0 || installable);
    }
    private int Components()
    {
        return ((!game.PackageKnown || game.TreeSource) && Element<CheckBox>("Tree").IsChecked == true ? 1 : 0) |
            (game.Levels && Element<CheckBox>("Levels").IsChecked == true ? 2 : 0);
    }

    private string GameState()
    {
        return checking || (busy && statusKey == "Finding") ? "Finding" :
            !game.Observed ? "Unknown" : game.Valid ? "Found" : "NotFound";
    }

    private string InstallationState()
    {
        return checking || !game.Valid ? "Unknown" : game.Installed ? "TreeInstalled" : "NotInstalled";
    }

    private string FileState()
    {
        if (game.PackageKnown && !game.HasRequiredFiles) return "MissingRequired";
        if (checking || verified == null || verifiedFolder != game.Folder || verifiedComponents != Components())
            return "NotChecked";
        return verified.Value ? "FilesOk" : "FilesBad";
    }

    private string PathState()
    {
        return checking || !game.Observed ? "Unknown" : game.Valid ? "ValidPath" : "InvalidPath";
    }

    private string PackageState()
    {
        return !game.PackageKnown ? "Unknown" : game.HasRequiredFiles ? "Present" : "MissingRequired";
    }

    private void UpdateGameViews()
    {
        var field = Element<TextBlock>("SetupGameState");
        string key = GameState();
        field.Text = Text(key);
        field.SetResourceReference(TextBlock.ForegroundProperty, key == "Found" ? "ok" : key == "NotFound" ? "red" : "dim");
    }

    private void SetStatus(string key)
    {
        statusKey = key;
        UpdatePoster();
    }

    private async Task<bool> Inspect(string path, bool reportLocation, bool normalize)
    {
        int revision = ++stateRevision;
        checking = true;
        UpdateControls();
        try
        {
            var found = new GameStatus(await Worker.Request("--status", path));
            if (revision != stateRevision) return false;
            if (!string.Equals(found.Folder, game.Folder, StringComparison.OrdinalIgnoreCase))
                activeIssues = 0;
            if (!string.Equals(found.Folder, game.Folder, StringComparison.OrdinalIgnoreCase) ||
                found.Installed != game.Installed || found.Levels != game.Levels ||
                found.Valid != game.Valid || found.HasRequiredFiles != game.HasRequiredFiles)
                verified = null;
            game = found;
            if (!componentsInitialized)
            {
                componentsInitialized = true;
                Element<CheckBox>("Levels").IsChecked = game.Levels;
            }
            if (normalize)
            {
                updatingPath = true;
                try { PathBox.Text = game.Folder; }
                finally { updatingPath = false; }
            }
            if (reportLocation)
                SetStatus(!game.Valid ? "MissingGame" : game.PackageKnown && !game.HasRequiredFiles ? "MissingRequired" :
                    game.Different ? "Different" : game.Installed ? "Installed" : "Ready");
            return game.Valid;
        }
        catch (Exception error)
        {
            if (revision == stateRevision)
            {
                game = new GameStatus();
                AddError(error.ToString());
            }
            return false;
        }
        finally
        {
            if (revision == stateRevision) { checking = false; UpdateControls(); RefreshDetails(); }
        }
    }

    private async Task Discover()
    {
        if (busy) return;
        busy = true;
        pathDelay.Stop();
        ++stateRevision;
        SetStatus("Finding");
        Element<ProgressBar>("Progress").IsIndeterminate = true;
        UpdateControls();
        try
        {
            var result = await Worker.Request("--find");
            await Inspect(result.Text, true, true);
        }
        catch (Exception error) { AddError(error.ToString()); }
        finally { busy = false; UpdateControls(); }
    }

    private void Browse()
    {
        using (var dialog = new Forms.FolderBrowserDialog
        {
            Description = Text("Pick"),
            SelectedPath = game.Valid ? game.Folder : "",
            ShowNewFolderButton = false
        })
        {
            if (dialog.ShowDialog() == Forms.DialogResult.OK) PathBox.Text = dialog.SelectedPath;
        }
    }

    private void RefreshUpdateProgress()
    {
        Button("CheckUpdates").Visibility = checkingForUpdate ? Visibility.Collapsed : Visibility.Visible;
        var label = Element<TextBlock>("UpdateProgress");
        label.Visibility = checkingForUpdate ? Visibility.Visible : Visibility.Collapsed;
        label.Text = updatePercent < 0 ? Text("CheckingUpdate") :
            string.Format(CultureInfo.CurrentCulture, Text("DownloadingUpdate"), updatePercent);
    }

    private async Task<bool> CheckForUpdate(bool manual = false)
    {
        if (busy || checking || Updater.ParseVersion(version) == null) return false;
        string previousStatus = statusKey;
        checkingForUpdate = true;
        updatePercent = -1;
        busy = true;
        UpdateControls();
        SetStatus("CheckingUpdate");
        var progress = Element<ProgressBar>("Progress");
        progress.IsIndeterminate = true;
        try
        {
            IProgress<int> downloadProgress = new Progress<int>(percent =>
            {
                if (!checkingForUpdate) return;
                updatePercent = percent;
                RefreshUpdateProgress();
            });
            string package = await Task.Run(() => Updater.Prepare(version, downloadProgress.Report));
            if (package == null)
            {
                SetStatus(manual ? "NoUpdates" : previousStatus);
                if (manual) ShowToast("NoUpdates");
                return false;
            }
            Updater.Launch(package, game.Valid && game.Installed);
            busy = false;
            window.Close();
            return true;
        }
        catch (Exception error) { AddError(Text("UpdateFailed") + "\n" + error); return false; }
        finally
        {
            checkingForUpdate = false;
            busy = false;
            progress.IsIndeterminate = false;
            UpdateControls();
        }
    }

    private async Task ApplyDownloadedUpdate()
    {
        if (!game.Valid || !File.Exists(Updater.PendingGameUpdate)) return;
        var processes = Process.GetProcessesByName("AI");
        foreach (var process in processes) process.Dispose();
        if (processes.Length != 0) { SetStatus("CloseGameForUpdate"); return; }
        await Perform("--install", true);
    }

    private async Task Perform(string action, bool automatic = false)
    {
        if (busy || checking || !game.Valid) return;
        if (action == "--play" && File.Exists(Updater.PendingGameUpdate))
        {
            await ApplyDownloadedUpdate();
            if (File.Exists(Updater.PendingGameUpdate)) return;
        }
        if ((action == "--uninstall" || (action == "--install" && game.Different)) && !await ConfirmAsync(action))
            return;
        busy = true;
        bool writing = action == "--install" || action == "--uninstall";
        bool verifying = action == "--verify";
        verifyingFiles = verifying;
        bool updating = action == "--install" && (game.Installed || game.Backup);
        string fallback = action == "--uninstall" ? "Restoring" : action == "--install" ?
            (updating ? "Updating" : "Writing") : verifying ? "Checking" : "Launching";
        SetStatus(fallback);
        var progress = Element<ProgressBar>("Progress");
        progress.IsIndeterminate = true;
        progress.Value = 0;
        string progressPath = null;
        var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(85) };
        UpdateControls();
        try
        {
            string path = game.Folder;
            int selection = automatic ? (game.Levels ? 3 : 1) : Components();
            bool shortcut = (!game.PackageKnown || game.Injector) && Element<CheckBox>("Shortcut").IsChecked == true;
            var args = new List<string> { action, path, "--lang", language.ToString(),
                "--components", (action == "--uninstall" ? 3 : selection).ToString(), "--managed", "1",
                "--shortcut", shortcut ? "1" : "0" };
            if (action == "--play")
                args.AddRange(new[] { "--skip-intro", Element<CheckBox>("SkipIntro").IsChecked == true ? "1" : "0" });
            if (writing || verifying)
            {
                progressPath = Path.GetTempFileName();
                args.AddRange(new[] { "--progress", progressPath });
                timer.Tick += (sender, eventArgs) => ReadProgress(progressPath, updating, progress);
                timer.Start();
            }
            var reply = await Worker.Request(args.ToArray());
            timer.Stop();
            bool valid = await Inspect(game.Folder, action == "--play", true);
            if (writing) verified = null;
            if (verifying)
            {
                verified = reply.Code == 0;
                verifiedFolder = path;
                verifiedComponents = selection;
            }
            if (reply.Code != 0)
                AddError(reply.Text.Length > 0 ? reply.Text : "AlienModSetupWorker.exe (" + reply.Code + ")",
                    reply.Text.Length > 0);
            else if (valid && action != "--play")
            {
                activeIssues = 0;
                int required = game.Levels ? 3 : 1;
                if (action == "--install" && (selection & required) == required && File.Exists(Updater.PendingGameUpdate))
                {
                    File.WriteAllText(Updater.AppliedGameUpdate, "");
                    File.Delete(Updater.PendingGameUpdate);
                }
                SetStatus(action == "--uninstall" ? "Restored" : action == "--verify" ? "Verified" : "Done");
                if (writing) ShowToast(statusKey);
            }
        }
        catch (Exception error) { AddError(error.ToString()); }
        finally
        {
            timer.Stop();
            if (progressPath != null)
            {
                try { File.Delete(progressPath); }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
            busy = false;
            verifyingFiles = false;
            UpdateControls();
            RefreshDetails();
            if (verifying) ShowToast("PosterVerified");
        }
    }

    private void ReadProgress(string path, bool updating, ProgressBar progress)
    {
        try
        {
            string line = null;
            using (var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            using (var reader = new StreamReader(stream))
                while (!reader.EndOfStream) line = reader.ReadLine();
            if (string.IsNullOrEmpty(line)) return;
            var fields = line.Split(' ');
            int position;
            if (fields.Length != 2 || !int.TryParse(fields[1], out position) || !strings.ContainsKey(fields[0]))
                return;
            progress.IsIndeterminate = position == 0;
            progress.Value = position;
            SetStatus(fields[0] == "Writing" && updating ? "Updating" : fields[0]);
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    private void RefreshDetails()
    {
        if (page != Page.Logs) return;
        var records = new List<KeyValuePair<string, bool>>();
        string log = "";
        try
        {
            using (var stream = new FileStream(logPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            using (var reader = new StreamReader(stream, Encoding.UTF8, true))
                log = reader.ReadToEnd();
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }

        var headers = LogHeader.Matches(log);
        if (headers.Count > 0 && headers[0].Index > 0)
            records.Add(new KeyValuePair<string, bool>(log.Substring(0, headers[0].Index), false));
        if (headers.Count == 0 && log.Length > 0)
            records.Add(new KeyValuePair<string, bool>(log, false));
        for (int i = 0; i < headers.Count; ++i)
        {
            var header = headers[i];
            int end = i + 1 == headers.Count ? log.Length : headers[i + 1].Index;
            string code = header.Groups["code"].Value;
            records.Add(new KeyValuePair<string, bool>(log.Substring(header.Index, end - header.Index),
                code != "0"));
        }
        if (game.Valid && game.Different)
            records.Add(new KeyValuePair<string, bool>(Text("Different"), true));
        if (game.PackageKnown && !game.HasRequiredFiles)
            records.Add(new KeyValuePair<string, bool>(Text("MissingRequired"), true));
        if (errors.Length != 0 && !log.Contains(errors.ToString().Trim()))
            records.Add(new KeyValuePair<string, bool>(errors.ToString(), true));
        bool hasErrors = records.Any(record => record.Value);
        if (!hasErrors) showErrors = false;
        Button("ToggleErrors").Content = Text(showErrors ? "HideErrors" : "ShowErrors");
        Button("ToggleErrors").IsEnabled = hasErrors;
        var document = new FlowDocument { PagePadding = new Thickness(0) };
        var paragraph = new Paragraph { Margin = new Thickness(0) };
        if (!showErrors)
            paragraph.Inlines.Add(new Run(BuildReport(false) + (records.Count > 0 ? "\n" : "")));
        foreach (var record in records)
        {
            if (showErrors && !record.Value) continue;
            var line = new Run(record.Key.TrimEnd() + "\n\n");
            if (record.Value) line.SetResourceReference(TextElement.ForegroundProperty, "red");
            paragraph.Inlines.Add(line);
        }
        document.Blocks.Add(paragraph);
        var details = Element<RichTextBox>("Details");
        details.Document = document;
        details.ScrollToHome();
    }

    private string BuildReport(bool includeErrors)
    {
        var report = new StringBuilder();
        report.AppendLine(Program.Name);
        report.AppendLine(Text("ModVersion") + ": " + (version.Length == 0 ? Text("Local") : version));
        report.AppendLine(Text("InstallerVersion") + ": " + launcherVersion);
        report.AppendLine(Text("GameDetection") + ": " + Text(GameState()));
        report.AppendLine(Text("Game") + ": " + Text(PathState()));
        if (game.Folder.Length != 0) report.AppendLine(game.Folder);
        report.AppendLine(Text("ModState") + ": " + Text(InstallationState()));
        report.AppendLine(Text("FileHealth") + ": " + Text(FileState()));
        report.AppendLine();
        report.AppendLine(Text("PackageFiles") + ": " + Text(PackageState()));
        report.AppendLine("DATA\\BINARY_BEHAVIOR\\_DIRECTORY_CONTENTS.BML — " + FilePresence(game.TreeSource));
        report.AppendLine("AlienModUI.dll — " + FilePresence(game.Library));
        report.AppendLine("AlienInjectorUI.exe — " + FilePresence(game.Injector));
        report.AppendLine();
        report.AppendLine(Text("LogGuide"));
        report.AppendLine(Text("ServerLog"));
        report.AppendLine(Text("LogPath") + " — " + Worker.Root);
        report.AppendLine(Text("InstallerLog") + " — " + logPath);
        if (includeErrors && errors.Length != 0) report.AppendLine().Append(errors);
        return report.ToString();
    }

    private string FilePresence(bool present)
    {
        return Text(!game.PackageKnown ? "Unknown" : present ? "Present" : "Absent");
    }

    private void AddError(string details, bool logged = false)
    {
        activeIssues = Math.Max(1, Regex.Split(details.Trim(), @"(?:\r?\n){2}").Count(part => part.Length != 0));
        if (errors.Length != 0) errors.Append("\n\n────────────────────────\n\n");
        errors.Append(details);
        if (!logged)
        {
            try { File.AppendAllText(logPath, DateTime.Now.ToString("s") + "\n" + details + "\n\n", Encoding.UTF8); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        SetStatus("Failed");
        RefreshDetails();
    }

    private void Open(string path)
    {
        try { Process.Start(new ProcessStartInfo(path) { UseShellExecute = true }); }
        catch (Exception error) { AddError(Text("OpenError") + "\n" + path + "\n" + error); }
    }

    private string ReadSetting(string key)
    {
        var value = new StringBuilder(4096);
        GetPrivateProfileString("setup", key, "", value, (uint)value.Capacity, settings);
        return value.ToString();
    }

    private void SaveSetting(string key, string value)
    {
        if (!File.Exists(settings))
        {
            try { using (var file = new FileStream(settings, FileMode.CreateNew)) { file.WriteByte(255); file.WriteByte(254); } }
            catch (IOException) { if (!File.Exists(settings)) throw; }
        }
        if (!WritePrivateProfileString("setup", key, value, settings))
            throw new IOException(settings);
    }

    private static string FindLog()
    {
        var local = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "AlienMod");
        foreach (var directory in new[] { Worker.Root, local })
        {
            var path = Path.Combine(directory, "AlienModSetup.log");
            try { Directory.CreateDirectory(directory); using (File.Open(path, FileMode.Append)) { } return path; }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        return Path.Combine(Worker.Root, "AlienModSetup.log");
    }
}
