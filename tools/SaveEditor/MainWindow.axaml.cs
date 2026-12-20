using Avalonia.Controls;
using Avalonia.Data.Converters;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Platform.Storage;

namespace Swat2SaveEditor;

public static class Converters
{
    public static readonly IValueConverter BoldIf =
        new FuncValueConverter<bool, FontWeight>(b => b ? FontWeight.Bold : FontWeight.Normal);
}

public partial class MainWindow : Window
{
    readonly MainViewModel vm = new();
    bool closingConfirmed, restoring;

    public MainWindow() : this(Array.Empty<string>()) { }

    public MainWindow(string[] args)
    {
        InitializeComponent();
        DataContext = vm;
        vm.SelectionRebuilt += units =>
        {
            restoring = true;
            UnitList.SelectedItems?.Clear();
            foreach (var u in units) UnitList.SelectedItems?.Add(u);
            if (vm.Selected != null && UnitList.SelectedItems?.Contains(vm.Selected) != true && units.Count == 0)
                UnitList.SelectedItem = vm.Selected;
            restoring = false;
            vm.SetSelection(UnitList.SelectedItems?.Cast<OfficerViewModel>() ?? Enumerable.Empty<OfficerViewModel>());
        };
        if (args.Length > 0 && File.Exists(args[0])) TryLoad(args[0]);
    }

    void TryLoad(string path)
    {
        try { vm.Load(path); }
        catch (Exception e) { vm.Message = $"Could not open {Path.GetFileName(path)}: {e.Message}"; }
    }

    static string? FindSaveFolder()
    {
        foreach (var start in new[] { AppContext.BaseDirectory, Environment.CurrentDirectory })
        {
            var d = new DirectoryInfo(start);
            for (int i = 0; d != null && i < 4; i++, d = d.Parent)
            {
                var s = Path.Combine(d.FullName, "save");
                if (File.Exists(Path.Combine(d.FullName, "SWAT.exe")) && Directory.Exists(s)) return s;
            }
        }
        const string steam = @"C:\Program Files (x86)\Steam\steamapps\common\Police Quest - SWAT 2\save";
        return Directory.Exists(steam) ? steam : null;
    }

    async void OnOpen(object? sender, RoutedEventArgs e)
    {
        if (!await ConfirmDiscard()) return;
        var options = new FilePickerOpenOptions
        {
            Title = "Open a SWAT 2 saved game",
            AllowMultiple = false,
            FileTypeFilter = new[] { new FilePickerFileType("SWAT 2 saved game") { Patterns = new[] { "*.ssg" } } },
        };
        var folder = FindSaveFolder();
        if (folder != null) options.SuggestedStartLocation = await StorageProvider.TryGetFolderFromPathAsync(folder);
        var files = await StorageProvider.OpenFilePickerAsync(options);
        var path = files.Count > 0 ? files[0].TryGetLocalPath() : null;
        if (path != null) TryLoad(path);
    }

    void OnSave(object? sender, RoutedEventArgs e)
    {
        if (System.Diagnostics.Process.GetProcessesByName("SWAT").Length > 0)
            vm.Message = "Note: SWAT 2 is running. Load the save again in the game to see the changes.";
        try { vm.Write(); }
        catch (Exception ex) { vm.Message = "Could not save: " + ex.Message; }
    }

    void OnUnitSelectionChanged(object? sender, SelectionChangedEventArgs e)
    {
        if (restoring) return;
        vm.SetSelection(UnitList.SelectedItems?.Cast<OfficerViewModel>() ?? Enumerable.Empty<OfficerViewModel>());
    }
    void OnSelectAll(object? sender, RoutedEventArgs e) => UnitList.SelectAll();
    void OnSelectNone(object? sender, RoutedEventArgs e)
    {
        var keep = vm.Selected;
        UnitList.SelectedItems?.Clear();
        if (keep != null) UnitList.SelectedItem = keep;
    }
    void OnGiveGear(object? sender, RoutedEventArgs e) => vm.GiveGear();
    void OnTakeGear(object? sender, RoutedEventArgs e) => vm.TakeGear();
    void OnRemoveGearItem(object? sender, RoutedEventArgs e)
    {
        if (sender is Button { Tag: int pos } && vm.Selected is { } unit) vm.RemoveGearAt(unit, pos);
    }

    void OnReinstate(object? sender, RoutedEventArgs e) => vm.Selected?.Reinstate();
    void OnReinstateAll(object? sender, RoutedEventArgs e) => vm.ReinstateAll();

    async Task<bool> ConfirmDiscard()
    {
        if (vm.Save?.IsModified != true) return true;
        var dlg = new Window
        {
            Title = "Unsaved changes", Width = 380, SizeToContent = SizeToContent.Height,
            WindowStartupLocation = WindowStartupLocation.CenterOwner, CanResize = false,
        };
        bool result = false;
        var yes = new Button { Content = "Discard changes" };
        var no = new Button { Content = "Cancel", Margin = new Avalonia.Thickness(8, 0, 0, 0) };
        yes.Click += (_, _) => { result = true; dlg.Close(); };
        no.Click += (_, _) => dlg.Close();
        dlg.Content = new StackPanel
        {
            Margin = new Avalonia.Thickness(16), Spacing = 16,
            Children =
            {
                new TextBlock { Text = "The open save has changes that are not saved. Discard them?", TextWrapping = TextWrapping.Wrap },
                new StackPanel { Orientation = Avalonia.Layout.Orientation.Horizontal, HorizontalAlignment = Avalonia.Layout.HorizontalAlignment.Right, Children = { yes, no } },
            },
        };
        await dlg.ShowDialog(this);
        return result;
    }

    protected override async void OnClosing(WindowClosingEventArgs e)
    {
        if (closingConfirmed || vm.Save?.IsModified != true) { base.OnClosing(e); return; }
        e.Cancel = true;
        if (await ConfirmDiscard()) { closingConfirmed = true; Close(); }
    }
}
