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
    internal Officer Model => o;
    public IReadOnlyList<GearItem> Gear => o.Gear;
    public bool HasNoGear => o.Gear.Count == 0;
    public bool IsTerrorist => o.IsTerrorist;
    public bool IsSwat => !o.IsTerrorist;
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
    public decimal? Years { get => IsSwat ? G(Officer.PYears) : null; set { if (IsSwat) S(Officer.PYears, value); } }

    public decimal? Colt { get => G(Officer.PColt); set => S(Officer.PColt, value); }
    public decimal? Mp5 { get => G(Officer.PMp5); set => S(Officer.PMp5, value); }
    public decimal? Shotgun { get => IsSwat ? G(Officer.PShotgun) : null; set { if (IsSwat) S(Officer.PShotgun, value); } }
    public decimal? SniperRifle { get => G(Officer.PSniperRifle); set => S(Officer.PSniperRifle, value); }
    public decimal? DynamicEntry { get => IsSwat ? G(Officer.PDynamicEntry) : null; set { if (IsSwat) S(Officer.PDynamicEntry, value); } }
    public decimal? TearGas { get => IsSwat ? G(Officer.PTearGas) : null; set { if (IsSwat) S(Officer.PTearGas, value); } }
    public decimal? Rappelling { get => IsSwat ? G(Officer.PRappelling) : null; set { if (IsSwat) S(Officer.PRappelling, value); } }
    public decimal? HandToHand { get => G(Officer.PHandToHand); set => S(Officer.PHandToHand, value); }
    public decimal? FirstAid { get => IsSwat ? G(Officer.PFirstAid) : null; set { if (IsSwat) S(Officer.PFirstAid, value); } }

    public bool CertLeader { get => IsSwat && B(Officer.PCertLeader); set { if (IsSwat) SB(Officer.PCertLeader, value); } }
    public bool CertSniper { get => IsSwat && B(Officer.PCertSniper); set { if (IsSwat) SB(Officer.PCertSniper, value); } }
    public bool CertExplosives { get => IsSwat && B(Officer.PCertExplosives); set { if (IsSwat) SB(Officer.PCertExplosives, value); } }
    public bool CertEmt { get => IsSwat && B(Officer.PCertEmt); set { if (IsSwat) SB(Officer.PCertEmt, value); } }
    public bool CertK9 { get => IsSwat && B(Officer.PCertK9); set { if (IsSwat) SB(Officer.PCertK9, value); } }

    public decimal? Suspended { get => G(Officer.PSuspended); set => S(Officer.PSuspended, value); }
    public bool Arrested { get => B(Officer.PArrested); set => SB(Officer.PArrested, value); }

    // Terrorist skills (properties 71-73 mean these in the terrorist campaign).
    public decimal? Grenade { get => IsTerrorist ? G(Officer.PGrenade) : null; set { if (IsTerrorist) S(Officer.PGrenade, value); } }
    public decimal? Explosives { get => IsTerrorist ? G(Officer.PExplosives) : null; set { if (IsTerrorist) S(Officer.PExplosives, value); } }
    public decimal? BoobyTrap { get => IsTerrorist ? G(Officer.PBoobyTrap) : null; set { if (IsTerrorist) S(Officer.PBoobyTrap, value); } }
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
    List<OfficerViewModel> selection = new();
    GearKind? selectedKind;
    decimal? gearCount = 1;

    public ObservableCollection<OfficerViewModel> Officers { get; } = new();

    public SaveGame? Save => save;
    public bool IsLoaded => save != null;
    public string Title => save == null ? "SWAT 2 Save Editor" :
        $"SWAT 2 Save Editor - {save.Name}{(save.IsModified ? " *" : "")}";
    public bool IsTerroristCampaign => save?.Campaign == Campaign.Terrorist;
    public string UnitsLabel => IsTerroristCampaign ? "Five Eyes members" : "officers";
    public string FileInfo => save == null ? "" :
        $"{System.IO.Path.GetFileName(save.Path)}  ·  {(IsTerroristCampaign ? "terrorist" : "SWAT")} campaign  ·  mission {save.MissionNumber}  ·  {save.Officers.Count} {UnitsLabel}";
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
        selection = new();
        ApplyFilter();
        Selected = Officers.FirstOrDefault(o => o.HasProblem) ?? Officers.FirstOrDefault();
        GearKinds.Clear();
        if (s.CanEditGear) foreach (var k in s.CollectGearKinds()) GearKinds.Add(k);
        SelectedKind = GearKinds.FirstOrDefault();
        int problems = all.Count(o => o.HasProblem);
        Message = (s.HasFunds
            ? $"Loaded. {problems} of the {UnitsLabel} not available."
            : $"Loaded. Funds were not found in this save, so they can't be edited. {problems} of the {UnitsLabel} not available.")
            + (s.GearProblem != null ? " " + s.GearProblem : "");
        RaiseAll();
    }

    // ----- Gear -----
    public ObservableCollection<GearKind> GearKinds { get; } = new();
    public bool CanEditGear => save?.CanEditGear == true;
    public GearKind? SelectedKind { get => selectedKind; set { selectedKind = value; Raise(); } }
    public decimal? GearCount { get => gearCount; set { gearCount = value; Raise(); } }
    public string GearTargetLabel => Targets.Count switch
    {
        0 => "Gear: select units first",
        1 => $"Gear for {Targets[0].Name}",
        var n => $"Gear for {n} selected",
    };

    /// <summary>The units the gear buttons act on: the selection in the list.</summary>
    List<OfficerViewModel> Targets => selection.Count > 0 ? selection : (selected != null ? new() { selected } : new());

    /// <summary>Asks the window to select these units again after the list was rebuilt.</summary>
    public event Action<IReadOnlyList<OfficerViewModel>>? SelectionRebuilt;

    public void SetSelection(IEnumerable<OfficerViewModel> units)
    {
        selection = units.ToList();
        Raise(nameof(GearTargetLabel));
    }

    public void GiveGear()
    {
        if (save == null || selectedKind == null) return;
        var targets = Targets;
        if (targets.Count == 0) { Message = "Select one or more units first (Ctrl or Shift for several)."; return; }
        int n = (int)(gearCount ?? 1);
        GearChange(() => save.AddGear(targets.Select(t => t.Model), selectedKind, n));
        Message = $"Gave {n} × {selectedKind.Name} to {targets.Count} of the {UnitsLabel}. Save to keep the change.";
    }

    public void TakeGear()
    {
        if (save == null || selectedKind == null) return;
        var targets = Targets;
        if (targets.Count == 0) { Message = "Select one or more units first (Ctrl or Shift for several)."; return; }
        int removed = 0;
        GearChange(() => removed = save.RemoveGear(targets.Select(t => t.Model), selectedKind.Name, (int)(gearCount ?? 1)));
        Message = removed == 0 ? $"None of the selected units has {selectedKind.Name}."
                               : $"Took away {removed} × {selectedKind.Name}. Save to keep the change.";
    }

    public void RemoveGearAt(OfficerViewModel unit, int position)
    {
        if (save == null) return;
        GearChange(() => save.RemoveGearAt(unit.Model, position));
    }

    /// <summary>A gear change rewrites the save, so the unit list is built again, keeping the selection.</summary>
    void GearChange(Action change)
    {
        if (save == null) return;
        var order = all.Select((u, i) => (u, i)).ToDictionary(x => x.u, x => x.i);
        var keepSel = selection.Where(order.ContainsKey).Select(u => order[u]).ToList();
        int? keepCurrent = selected != null && order.TryGetValue(selected, out var ci) ? ci : null;
        try { change(); }
        catch (Exception e) { Message = "The gear could not be changed: " + e.Message; }
        all = save.Officers.Select(o => new OfficerViewModel(o, Changed)).ToList();
        selected = null;
        ApplyFilter();
        Selected = keepCurrent is int c && c < all.Count && Officers.Contains(all[c]) ? all[c] : Officers.FirstOrDefault();
        selection = keepSel.Where(i => i < all.Count).Select(i => all[i]).Where(Officers.Contains).ToList();
        SelectionRebuilt?.Invoke(selection);
        Raise(nameof(GearTargetLabel));
        Changed();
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
        Message = n == 0 ? $"All {UnitsLabel} are already available." : $"Reinstated {n} of the {UnitsLabel}. Save to keep the change.";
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
