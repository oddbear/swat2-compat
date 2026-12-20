using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace Swat2SaveEditor;

/// <summary>
/// A SWAT 2 saved game (.ssg), edited in place.
///
/// The file is an MFC archive. Officers and terrorists are units whose data
/// lives in a TileEngine CDataObject "property table": a list of property
/// types (0 = int32, 1 = string, 2 = uint16, 3 = byte) and offsets, followed
/// by two fixed-size value blocks. The first holds every value; a per-property
/// flag marks the values the game has overridden during the campaign (status,
/// sometimes health), whose current value is in the second block. Reads use
/// the current value; writes go to the first block and, when overridden, the
/// second too.
/// Values are changed in place; every other byte stays as it was. Gear
/// changes (Gear.cs) rewrite the file.
/// </summary>
public enum Campaign { Swat, Terrorist }

public sealed partial class SaveGame
{
    public const int OfficerPropertyCount = 91;
    // Terrorists use the first 79 properties of the same layout.
    public const int TerroristPropertyCount = 79;
    // Property types of a SWAT officer (one digit per property), as written by the game.
    const string OfficerTypes = "3311123333333333333333333333233333333333323333330033003313333333333333333333333333333333333";

    // Campaign funds: the 29th value of the game-state block, 168 bytes after the save name.
    const int FundsAfterName = 168;
    // The first object (class CGun) follows the game-state block here.
    const int FirstObjectAfterName = 199;
    static readonly byte[] FirstObjectTag = { 0xFF, 0xFF, 0x00, 0x01, 0x04, 0x00, (byte)'C', (byte)'G', (byte)'u', (byte)'n' };

    public string Path { get; }
    public string Name { get; }
    public int MissionNumber { get; }
    public Campaign Campaign { get; }
    /// <summary>The units the player commands: SWAT officers, or the Five Eyes in the terrorist campaign.</summary>
    public bool HasFunds => fundsOffset >= 0;
    public IReadOnlyList<Officer> Officers => officers;
    public bool IsModified { get; private set; }

    byte[] data;
    int fundsOffset = -1;
    readonly List<Officer> officers = new();
    int nameEnd;

    public SaveGame(string path)
    {
        Path = path;
        data = File.ReadAllBytes(path);
        Parse();
        Name = Encoding.Latin1.GetString(data, 5, data[4]);
        Campaign = BitConverter.ToInt32(data, nameEnd) == 1 ? Campaign.Swat : Campaign.Terrorist;
        MissionNumber = BitConverter.ToInt32(data, nameEnd + 4);
    }

    /// <summary>Reads the structure of the current bytes (again after a gear change).</summary>
    void Parse()
    {
        if (data.Length < 300 || BitConverter.ToInt32(data, 0) != 9)
            throw new InvalidDataException("This is not a SWAT 2 saved game (unknown file version).");

        int nameLen = data[4];
        if (nameLen == 0xFF) throw new InvalidDataException("Unexpected save name format.");
        nameEnd = 5 + nameLen;
        if (nameEnd + 8 > data.Length) throw new InvalidDataException("The save is too short.");
        // After the name: the campaign (1 = SWAT, 0 = terrorist), then the mission number.
        var campaign = BitConverter.ToInt32(data, nameEnd) switch
        {
            1 => Campaign.Swat,
            0 => Campaign.Terrorist,
            var c => throw new InvalidDataException($"Unknown campaign ({c}) in this save."),
        };

        fundsOffset = -1;
        if (nameEnd + FirstObjectAfterName + FirstObjectTag.Length <= data.Length &&
            data.AsSpan(nameEnd + FirstObjectAfterName, FirstObjectTag.Length).SequenceEqual(FirstObjectTag))
            fundsOffset = nameEnd + FundsAfterName;

        FindOfficers(campaign);
        if (officers.Count == 0)
            throw new InvalidDataException(campaign == Campaign.Swat
                ? "No SWAT officers found in this save."
                : "No Five Eyes members found in this save.");
        ReadStructure();
    }

    public int Funds
    {
        get => HasFunds ? BitConverter.ToInt32(data, fundsOffset) : 0;
        set
        {
            if (!HasFunds) throw new InvalidOperationException("Funds were not found in this save.");
            if (value == Funds) return;
            BitConverter.TryWriteBytes(data.AsSpan(fundsOffset, 4), value);
            IsModified = true;
        }
    }

    /// <summary>Writes the save back. The first time, the original is kept as "&lt;file&gt;.bak".</summary>
    public string? Save()
    {
        string? backup = null;
        string bak = Path + ".bak";
        if (!File.Exists(bak)) { File.Copy(Path, bak); backup = bak; }
        string tmp = Path + ".tmp";
        File.WriteAllBytes(tmp, data);
        File.Move(tmp, Path, overwrite: true);
        IsModified = false;
        return backup;
    }

    internal void MarkModified() => IsModified = true;
    internal byte[] Bytes => data;

    // ---------------------------------------------------------------------
    // Property tables
    // ---------------------------------------------------------------------
    internal sealed class Table
    {
        public int Start;
        public int Count;
        public byte[] Types = Array.Empty<byte>();
        public int[] Offsets = Array.Empty<int>();
        public int ValuesOffset;      // first value block
        public int DataSize;          // the second block follows the first
        public byte[] Flags = Array.Empty<byte>();  // 1: overridden, current value in the second block
        public Dictionary<int, string> Strings = new();
    }

    void FindOfficers(Campaign campaign)
    {
        officers.Clear();
        int pos = 0;
        while (pos < data.Length - 32)
        {
            var t = TryReadTable(pos, out int end);
            if (t == null) { pos++; continue; }
            if (TypesMatch(t) && t.Strings.ContainsKey(Officer.PName))
            {
                // SWAT campaign: the officers. Terrorist campaign: the characters
                // marked as Five Eyes members (property 0 = 1); the file also holds
                // the SWAT officers and everyone else in the missions, left alone.
                if (campaign == Campaign.Swat && t.Count == OfficerPropertyCount)
                    officers.Add(new Officer(this, t, false));
                else if (campaign == Campaign.Terrorist && t.Count == TerroristPropertyCount)
                {
                    var o = new Officer(this, t, true);
                    if (o.Get(Officer.PKind) == 1) officers.Add(o);
                }
            }
            pos = end;
        }
    }

    static bool TypesMatch(Table t)
    {
        if (t.Count > OfficerTypes.Length) return false;
        for (int i = 0; i < t.Count; i++) if (t.Types[i] != OfficerTypes[i] - '0') return false;
        return true;
    }

    static int Size(byte type) => type switch { 0 or 1 => 4, 2 => 2, _ => 1 };

    // Header: u32, u32, u8, u8 count, u32 dataSize, u8, u32, u8, u32 (24 bytes);
    // then types[count], offsets[count] (u32), flags[count], count*2 bytes,
    // two value blocks of dataSize bytes, then the string properties.
    internal Table? TryReadTable(int s, out int end)
    {
        end = s;
        if (s + 24 > data.Length) return null;
        int count = data[s + 9];
        int size = BitConverter.ToInt32(data, s + 10);
        if (count < 2 || size <= 0 || size > 100_000) return null;
        int o = s + 24;
        if (o + count * 8 + 2L * size > data.Length) return null;
        var types = data.AsSpan(o, count).ToArray();
        foreach (var ty in types) if (ty > 3) return null;
        o += count;
        var offs = new int[count];
        int expected = 0;
        for (int i = 0; i < count; i++)
        {
            offs[i] = BitConverter.ToInt32(data, o + 4 * i);
            if (offs[i] != expected) return null;
            expected += Size(types[i]);
        }
        if (expected != size) return null;
        o += 4 * count;
        var flags = data.AsSpan(o, count).ToArray();
        o += count + 2 * count;
        var t = new Table { Start = s, Count = count, Types = types, Offsets = offs, ValuesOffset = o, DataSize = size, Flags = flags };
        o += 2 * size;
        for (int i = 0; i < count; i++)
        {
            if (types[i] != 1) continue;
            if (!TryReadCString(ref o, out var str)) return null;
            // An overridden string is followed by its current value.
            if (flags[i] != 0 && !TryReadCString(ref o, out str)) return null;
            t.Strings[i] = str;
        }
        end = o;
        return t;
    }

    internal bool TryReadCString(ref int o, out string s)
    {
        s = "";
        if (o >= data.Length) return false;
        int n = data[o++];
        if (n == 0xFF)
        {
            if (o + 2 > data.Length) return false;
            n = BitConverter.ToUInt16(data, o); o += 2;
            if (n == 0xFFFF)
            {
                if (o + 4 > data.Length) return false;
                n = BitConverter.ToInt32(data, o); o += 4;
            }
        }
        if (n < 0 || o + n > data.Length) return false;
        s = Encoding.Latin1.GetString(data, o, n);
        o += n;
        return true;
    }
}

/// <summary>
/// One unit the player commands: a SWAT officer, or a Five Eyes member in the
/// terrorist campaign. Property numbers come from SWAT.exe's own use of them
/// (its roster columns, unit screen and the checks before assigning a unit).
/// </summary>
public sealed class Officer
{
    // Shared by officers and terrorists.
    public const int PKind = 0, PHealth = 1, PName = 4, PHazardPay = 5, PAge = 6;
    public const int PRecuperating = 22, PDeceased = 24, PTerminated = 46, PSuspended = 59, PArrested = 65;
    public const int PHandGun = 8, PRifle = 9, PSniperRifle = 11, PHandToHand = 12;
    // Officers only (in terrorists these numbers mean something else, or nothing shown).
    public const int PYears = 7, PShotgun = 10, PFirstAid = 13;
    public const int PDynamicEntry = 71, PRappelling = 72, PTearGas = 73;
    public const int PCertLeader = 74, PCertSniper = 75, PCertExplosives = 76, PCertEmt = 77, PCertK9 = 78;
    // Terrorists only.
    public const int PGrenade = 71, PExplosives = 72, PBoobyTrap = 73;
    // Aliases used by the officer screen.
    public const int PColt = PHandGun, PMp5 = PRifle;

    // The game shows a unit with health 1-30 as "Disabled" (terrorists).
    public const int DisabledHealth = 30;

    readonly SaveGame save;
    readonly SaveGame.Table table;

    internal Officer(SaveGame save, SaveGame.Table table, bool terrorist)
    {
        this.save = save; this.table = table; IsTerrorist = terrorist;
    }

    public bool IsTerrorist { get; }
    public string Name => table.Strings.TryGetValue(PName, out var n) ? n : "?";
    internal int TableStart => table.Start;
    /// <summary>The unit's gear, in the order the save lists it.</summary>
    public IReadOnlyList<GearItem> Gear => save.GearOf(this);

    public int Get(int p)
    {
        if (p < 0 || p >= table.Count) throw new ArgumentOutOfRangeException(nameof(p));
        int o = table.ValuesOffset + table.Offsets[p];
        if (table.Flags[p] != 0) o += table.DataSize;
        var d = save.Bytes;
        return table.Types[p] switch
        {
            0 => BitConverter.ToInt32(d, o),
            2 => BitConverter.ToUInt16(d, o),
            3 => d[o],
            _ => throw new InvalidOperationException("String properties are not editable."),
        };
    }

    public void Set(int p, int value)
    {
        if (Get(p) == value) return;
        int o = table.ValuesOffset + table.Offsets[p];
        Write(o, p, value);
        if (table.Flags[p] != 0) Write(o + table.DataSize, p, value);
        save.MarkModified();
    }

    void Write(int o, int p, int value)
    {
        var d = save.Bytes;
        switch (table.Types[p])
        {
            case 0: BitConverter.TryWriteBytes(d.AsSpan(o, 4), value); break;
            case 2: BitConverter.TryWriteBytes(d.AsSpan(o, 2), (ushort)Math.Clamp(value, 0, ushort.MaxValue)); break;
            case 3: d[o] = (byte)Math.Clamp(value, 0, 255); break;
            default: throw new InvalidOperationException("String properties are not editable.");
        }
    }

    public bool IsDeceased => Get(PDeceased) != 0 || Get(PHealth) == 0;

    /// <summary>The status as the game's roster shows it, in the order it checks them.</summary>
    public string Status
    {
        get
        {
            if (IsDeceased) return "Deceased";
            if (IsTerrorist)
            {
                if (Get(PArrested) != 0) return "Incarcerated";
                if (Get(PTerminated) != 0) return "Maimed";
                if (Get(PRecuperating) != 0) return "Recuperating";
                if (Get(PSuspended) != 0) return "Isolated";
                if (Get(PHealth) <= DisabledHealth) return "Disabled";
                return "Available";
            }
            if (Get(PArrested) != 0) return "Arrested";
            if (Get(PTerminated) != 0) return "Terminated";
            if (Get(PRecuperating) != 0) return "Recuperating";
            if (Get(PSuspended) != 0) return "Suspended";
            return "Available";
        }
    }

    /// <summary>Clears every status that keeps the unit from missions, and restores full health.</summary>
    public void Reinstate()
    {
        Set(PSuspended, 0);
        Set(PRecuperating, 0);
        Set(PTerminated, 0);
        Set(PDeceased, 0);
        Set(PArrested, 0);
        if (Get(PHealth) < 100) Set(PHealth, 100);
    }
}
