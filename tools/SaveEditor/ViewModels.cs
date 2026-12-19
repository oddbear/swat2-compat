using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Runtime.CompilerServices;

namespace Swat2SaveEditor;

public abstract class Observable : INotifyPropertyChanged
{
    public event PropertyChangedEventHandler? PropertyChanged;
    protected void Raise([CallerMemberName] string? name = null) =>
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
    protected void RaiseAll() => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(null));
}

/// <summary>Officer fields as bindable properties. Numbers are decimal? for NumericUpDown.</summary>
public sealed class OfficerViewModel : Observable
{
    readonly Officer o;
    readonly Action changed;
    public OfficerViewModel(Officer officer, Action onChanged) { o = officer; changed = onChanged; }

    public string Name => o.Name;
    public string Status => o.Status;
    public bool HasProblem => o.Status != "Available";

    decimal? G(int p) => o.Get(p);
    void S(int p, decimal? v, [CallerMemberName] string? name = null)
    {
        if (v is null) return;
        o.Set(p, (int)v.Value);
        Raise(name); Raise(nameof(Status)); Raise(nameof(HasProblem));
        changed();
    }
    bool B(int p) => o.Get(p) != 0;
    void SB(int p, bool v, [CallerMemberName] string? name = null) => S(p, v ? 1 : 0, name);

    public decimal? Health { get => G(Officer.PHealth); set => S(Officer.PHealth, value); }
    public decimal? HazardPay { get => G(Officer.PHazardPay); set => S(Officer.PHazardPay, value); }
    public decimal? Age { get => G(Officer.PAge); set => S(Officer.PAge, value); }
    public decimal? Years { get => G(Officer.PYears); set => S(Officer.PYears, value); }

    public decimal? Colt { get => G(Officer.PColt); set => S(Officer.PColt, value); }
    public decimal? Mp5 { get => G(Officer.PMp5); set => S(Officer.PMp5, value); }
    public decimal? Shotgun { get => G(Officer.PShotgun); set => S(Officer.PShotgun, value); }
    public decimal? SniperRifle { get => G(Officer.PSniperRifle); set => S(Officer.PSniperRifle, value); }
    public decimal? DynamicEntry { get => G(Officer.PDynamicEntry); set => S(Officer.PDynamicEntry, value); }
    public decimal? TearGas { get => G(Officer.PTearGas); set => S(Officer.PTearGas, value); }
    public decimal? Rappelling { get => G(Officer.PRappelling); set => S(Officer.PRappelling, value); }
    public decimal? HandToHand { get => G(Officer.PHandToHand); set => S(Officer.PHandToHand, value); }
    public decimal? FirstAid { get => G(Officer.PFirstAid); set => S(Officer.PFirstAid, value); }

    public bool CertLeader { get => B(Officer.PCertLeader); set => SB(Officer.PCertLeader, value); }
    public bool CertSniper { get => B(Officer.PCertSniper); set => SB(Officer.PCertSniper, value); }
    public bool CertExplosives { get => B(Officer.PCertExplosives); set => SB(Officer.PCertExplosives, value); }
    public bool CertEmt { get => B(Officer.PCertEmt); set => SB(Officer.PCertEmt, value); }
    public bool CertK9 { get => B(Officer.PCertK9); set => SB(Officer.PCertK9, value); }

    public decimal? Suspended { get => G(Officer.PSuspended); set => S(Officer.PSuspended, value); }
    public decimal? Recuperating { get => G(Officer.PRecuperating); set => S(Officer.PRecuperating, value); }
    public bool Terminated { get => B(Officer.PTerminated); set => SB(Officer.PTerminated, value); }
    public bool Deceased { get => B(Officer.PDeceased); set => SB(Officer.PDeceased, value); }

    public void Reinstate() { o.Reinstate(); RaiseAll(); changed(); }
    public void Refresh() => RaiseAll();
}

public sealed class MainViewModel : Observable
{
    SaveGame? save;
    string filter = "";
    OfficerViewModel? selected;
    string message = "Open a saved game (File: Open save).";
    List<OfficerViewModel> all = new();

    public ObservableCollection<OfficerViewModel> Officers { get; } = new();

    public SaveGame? Save => save;
    public bool IsLoaded => save != null;
    public string Title => save == null ? "SWAT 2 Save Editor" :
        $"SWAT 2 Save Editor - {save.Name}{(save.IsModified ? " *" : "")}";
    public string FileInfo => save == null ? "" :
        $"{System.IO.Path.GetFileName(save.Path)}  ·  save \"{save.Name}\"  ·  mission {save.MissionNumber}  ·  {save.Officers.Count} officers";
    public string Message { get => message; set { message = value; Raise(); } }

    public bool HasFunds => save?.HasFunds == true;
    public decimal? Funds
    {
        get => save?.HasFunds == true ? save.Funds : null;
        set { if (value is not null && save?.HasFunds == true) { save.Funds = (int)value.Value; Raise(); Changed(); } }
    }

    public string Filter { get => filter; set { filter = value; Raise(); ApplyFilter(); } }
    public OfficerViewModel? Selected { get => selected; set { selected = value; Raise(); Raise(nameof(HasSelection)); } }
    public bool HasSelection => selected != null;

    public void Load(string path)
    {
        var s = new SaveGame(path);
        save = s;
        all = s.Officers.Select(o => new OfficerViewModel(o, Changed)).ToList();
        ApplyFilter();
        Selected = Officers.FirstOrDefault(o => o.HasProblem) ?? Officers.FirstOrDefault();
        int problems = all.Count(o => o.HasProblem);
        Message = s.HasFunds
            ? $"Loaded. {problems} officer(s) not available."
            : $"Loaded. Funds were not found in this save, so they can't be edited. {problems} officer(s) not available.";
        RaiseAll();
    }

    public string? Write()
    {
        if (save == null) return null;
        var backup = save.Save();
        Message = backup != null ? $"Saved. The original is kept as {System.IO.Path.GetFileName(backup)}." : "Saved.";
        Raise(nameof(Title));
        return backup;
    }

    public void ReinstateAll()
    {
        int n = 0;
        foreach (var o in all.Where(o => o.HasProblem)) { o.Reinstate(); n++; }
        Message = n == 0 ? "Every officer is already available." : $"Reinstated {n} officer(s). Save to keep the change.";
        ApplyFilter();
    }

    void Changed() { Raise(nameof(Title)); }

    void ApplyFilter()
    {
        var keep = Selected;
        Officers.Clear();
        foreach (var o in all.Where(o => filter.Length == 0 ||
                 o.Name.Contains(filter, StringComparison.OrdinalIgnoreCase) ||
                 o.Status.Contains(filter, StringComparison.OrdinalIgnoreCase)))
            Officers.Add(o);
        Selected = keep != null && Officers.Contains(keep) ? keep : Officers.FirstOrDefault();
    }
}
