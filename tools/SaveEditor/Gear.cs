using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

namespace Swat2SaveEditor;

/// <summary>A kind of gear (weapon or item), copied from an item found in a save.</summary>
public sealed class GearKind
{
    internal GearKind(string name, string className, int schema, byte[] table)
    { Name = name; ClassName = className; Schema = schema; Table = table; }

    public string Name { get; }
    /// <summary>CGun (weapons, grenades) or CInventoryItem (armor, masks, tools).</summary>
    public string ClassName { get; }
    internal int Schema { get; }
    /// <summary>The item's property table, as the game wrote it.</summary>
    internal byte[] Table { get; }
    public override string ToString() => Name;
}

/// <summary>One entry in a unit's gear list.</summary>
public sealed record GearItem(string Name, int Position, bool Removable);

/// <summary>
/// Gear. The save is an MFC archive: the item list (every weapon and item, each
/// with an id), then the unit lists. A unit's gear is a list of references to
/// items by object number. Objects are numbered in the order they are stored, so
/// a new item, added at the end of the item list, moves every later number up:
/// the whole file is walked, and every reference after the item list renumbered.
/// If any part of the file is not understood, gear can't be edited in that save.
/// </summary>
public sealed partial class SaveGame
{
    // In the block before the item list: the last item id handed out, then the item count.
    const int ItemCounterAfterName = 189;
    const int ItemCountAfterName = 197;

    static readonly HashSet<string> ItemClasses = new() { "CGun", "CInventoryItem" };
    static readonly HashSet<string> UnitClasses = new() { "COfficerUnit", "CTerroristUnit", "CUnitInfo", "CChopperInfo" };

    enum TagKind { NewClass, ClassRef, BackRef }
    readonly record struct Tag(int Offset, TagKind Kind, int Index);
    internal readonly record struct Entry(int Offset, int Length, int Index, bool Inline);
    internal sealed class UnitList { public int CountOffset; public int End; public List<Entry> Entries = new(); }

    sealed class Structure
    {
        public readonly List<Tag> Tags = new();
        public readonly Dictionary<int, string> Classes = new();       // object number -> class name
        public readonly Dictionary<string, int> Schemas = new();
        public readonly Dictionary<int, string> ObjectClass = new();   // object number -> class name
        public readonly Dictionary<int, Table> ItemTables = new();     // object number -> property table
        public readonly Dictionary<int, UnitList> Units = new();       // unit table start -> gear list
        public int ItemCount, ItemListEnd, NextNumberAfterItems, Counter, Next;
        public readonly List<GearKind> Kinds = new();
    }

    Structure? structure;

    /// <summary>Why gear can't be edited in this save, or null if it can.</summary>
    public string? GearProblem { get; private set; }
    public bool CanEditGear => structure != null;
    /// <summary>The kinds of gear found in this save.</summary>
    public IReadOnlyList<GearKind> GearKinds => structure?.Kinds ?? (IReadOnlyList<GearKind>)Array.Empty<GearKind>();

    void ReadStructure()
    {
        structure = null; GearProblem = null;
        try { structure = new Walker(this).Run(); }
        catch (Exception e) when (e is not OutOfMemoryException)
        {
            GearProblem = "Gear can't be edited in this save: part of it is not understood (" + e.Message + ").";
            return;
        }
        foreach (var o in officers)
            if (!structure.Units.ContainsKey(o.TableStart))
            { structure = null; GearProblem = "Gear can't be edited in this save: a unit's gear list was not found."; return; }
    }

    internal IReadOnlyList<GearItem> GearOf(Officer o)
    {
        if (structure == null || !structure.Units.TryGetValue(o.TableStart, out var list)) return Array.Empty<GearItem>();
        var r = new List<GearItem>();
        for (int i = 0; i < list.Entries.Count; i++)
        {
            var e = list.Entries[i];
            string name = structure.ItemTables.TryGetValue(e.Index, out var t) && t.Strings.TryGetValue(1, out var n) ? n : "(unknown)";
            r.Add(new GearItem(name, i, !e.Inline));
        }
        return r;
    }

    // ---------------------------------------------------------------------
    // Changes
    // ---------------------------------------------------------------------

    /// <summary>Gives each unit <paramref name="count"/> new items of a kind.</summary>
    public void AddGear(IEnumerable<Officer> units, GearKind kind, int count)
    {
        if (count <= 0) return;
        var adds = units.Distinct().ToDictionary(u => u, _ => Enumerable.Repeat(kind, count).ToList());
        Rebuild(adds, new HashSet<int>());
    }

    /// <summary>Takes up to <paramref name="count"/> items of a kind from each unit (all if count is null).</summary>
    public int RemoveGear(IEnumerable<Officer> units, string kindName, int? count)
    {
        var S = Need();
        var remove = new HashSet<int>();
        foreach (var u in units.Distinct())
        {
            int left = count ?? int.MaxValue;
            var gear = GearOf(u);
            var list = S.Units[u.TableStart];
            for (int i = gear.Count - 1; i >= 0 && left > 0; i--)
                if (gear[i].Removable && gear[i].Name == kindName) { remove.Add(list.Entries[i].Offset); left--; }
        }
        if (remove.Count > 0) Rebuild(new(), remove);
        return remove.Count;
    }

    /// <summary>Takes one item, by its position in the unit's gear list.</summary>
    public void RemoveGearAt(Officer unit, int position)
    {
        var S = Need();
        var e = S.Units[unit.TableStart].Entries[position];
        if (e.Inline) throw new InvalidOperationException("This item is stored with the unit and can't be removed.");
        Rebuild(new(), new HashSet<int> { e.Offset });
    }

    Structure Need() => structure ?? throw new InvalidOperationException(GearProblem ?? "Gear can't be edited in this save.");

    /// <summary>
    /// Writes a new file: new items at the end of the item list, references after
    /// it renumbered, and the gear lists changed. Then reads it all again; if that
    /// fails, nothing changes.
    /// </summary>
    void Rebuild(Dictionary<Officer, List<GearKind>> adds, HashSet<int> removeOffsets)
    {
        var S = Need();
        int P = S.NextNumberAfterItems;

        // New items.
        var classNumber = new Dictionary<string, int>();
        foreach (var (num, name) in S.Classes) if (num < P && !classNumber.ContainsKey(name)) classNumber[name] = num;
        var items = new MemoryStream();
        int next = P, id = S.Counter, newItems = 0;
        var newRefs = new Dictionary<UnitList, List<int>>();
        foreach (var (unit, kinds) in adds.OrderBy(a => a.Key.TableStart))
        {
            var list = S.Units[unit.TableStart];
            var refs = newRefs[list] = new List<int>();
            foreach (var kind in kinds)
            {
                if (!ItemClasses.Contains(kind.ClassName)) throw new InvalidOperationException("Not an item: " + kind.Name);
                if (!classNumber.TryGetValue(kind.ClassName, out int cls))
                {
                    // The class is not in this save yet: name it, as MFC does the first time.
                    WriteU16(items, 0xFFFF); WriteU16(items, kind.Schema);
                    var nameBytes = Encoding.Latin1.GetBytes(kind.ClassName);
                    WriteU16(items, nameBytes.Length); items.Write(nameBytes);
                    cls = next++; classNumber[kind.ClassName] = cls;
                }
                else WriteU16(items, 0x8000 | cls);
                var table = (byte[])kind.Table.Clone();
                BitConverter.TryWriteBytes(table.AsSpan(4, 4), ++id);   // each item has its own id
                items.Write(table);
                refs.Add(next++);
                newItems++;
            }
        }
        int shift = next - P;
        if (S.Next - 1 + shift >= 0x7FFF) throw new InvalidOperationException("Too many objects in the save for this change.");
        if (S.ItemCount + newItems >= 0xFFFF) throw new InvalidOperationException("Too many items in the save for this change.");

        // Patches, by offset: (offset, bytes removed, bytes written).
        var patches = new List<(int Off, int Len, byte[] Bytes)>();
        if (items.Length > 0) patches.Add((S.ItemListEnd, 0, items.ToArray()));
        foreach (var t in S.Tags)
        {
            if (t.Offset < S.ItemListEnd || removeOffsets.Contains(t.Offset)) continue;
            if (t.Kind == TagKind.ClassRef && t.Index >= P) patches.Add((t.Offset, 2, U16(0x8000 | (t.Index + shift))));
            else if (t.Kind == TagKind.BackRef && t.Index >= P) patches.Add((t.Offset, 2, U16(t.Index + shift)));
        }
        foreach (var list in S.Units.Values)
        {
            int removed = list.Entries.Count(e => removeOffsets.Contains(e.Offset));
            newRefs.TryGetValue(list, out var added);
            if (removed == 0 && added == null) continue;
            if (BitConverter.ToUInt16(data, list.CountOffset) == 0xFFFF) throw new InvalidOperationException("Unexpected gear list size.");
            int n = list.Entries.Count - removed + (added?.Count ?? 0);
            if (n >= 0xFFFF) throw new InvalidOperationException("Too much gear for one unit.");
            patches.Add((list.CountOffset, 2, U16(n)));
            foreach (var e in list.Entries)
                if (removeOffsets.Contains(e.Offset))
                {
                    if (e.Inline) throw new InvalidOperationException("An item stored with its unit can't be removed.");
                    patches.Add((e.Offset, e.Length, Array.Empty<byte>()));
                }
            if (added != null) patches.Add((list.End, 0, added.SelectMany(U16).ToArray()));
        }

        var output = new MemoryStream(data.Length + (int)items.Length + 64);
        int pos = 0;
        foreach (var p in patches.OrderBy(p => p.Off).ThenBy(p => p.Len))
        {
            if (p.Off < pos) throw new InvalidOperationException("Overlapping changes.");
            output.Write(data, pos, p.Off - pos);
            output.Write(p.Bytes);
            pos = p.Off + p.Len;
        }
        output.Write(data, pos, data.Length - pos);
        var result = output.ToArray();
        // These are before the item list, so they did not move.
        BitConverter.TryWriteBytes(result.AsSpan(nameEnd + ItemCountAfterName, 2), (ushort)(S.ItemCount + newItems));
        BitConverter.TryWriteBytes(result.AsSpan(nameEnd + ItemCounterAfterName, 4), id);

        var old = data;
        data = result;
        try
        {
            Parse();
            if (structure == null) throw new InvalidDataException(GearProblem ?? "The changed save could not be read.");
        }
        catch
        {
            data = old; Parse();
            throw;
        }
        IsModified = true;
    }

    static byte[] U16(int v) => new[] { (byte)v, (byte)(v >> 8) };
    static void WriteU16(Stream s, int v) { s.WriteByte((byte)v); s.WriteByte((byte)(v >> 8)); }

    // ---------------------------------------------------------------------
    // Reading the whole archive
    // ---------------------------------------------------------------------
    sealed class Walker
    {
        readonly SaveGame g;
        readonly byte[] d;
        readonly Structure S = new();
        int o, next = 1;   // MFC numbers classes and objects from 1, in the order they are stored

        public Walker(SaveGame save) { g = save; d = save.data; }

        static InvalidDataException Bad(string what, int at) => new($"{what} at 0x{at:X}");

        void Need(int n) { if (o + n > d.Length) throw Bad("unexpected end", o); }
        int U16() { Need(2); int v = BitConverter.ToUInt16(d, o); o += 2; return v; }
        int Count()
        {
            int n = U16();
            if (n == 0xFFFF) { Need(4); n = BitConverter.ToInt32(d, o); o += 4; }
            if (n < 0) throw Bad("bad count", o);
            return n;
        }
        void Skip(int n) { Need(n); o += n; }

        public Structure Run()
        {
            int ne = g.nameEnd;
            o = ne + ItemCountAfterName;
            S.ItemCount = Count();
            if (o != ne + ItemCountAfterName + 2) throw Bad("unexpected item count", o);
            S.Counter = BitConverter.ToInt32(d, ne + ItemCounterAfterName);

            // The item list. An item lying on the map is stored in a wrapper; the count includes both.
            int left = S.ItemCount;
            while (left > 0)
            {
                int num = ReadObject(out _);
                left -= num != 0 && S.ObjectClass.GetValueOrDefault(num) == "CMapInvItem" ? 2 : 1;
            }
            if (left != 0) throw Bad("item count does not match", o);
            S.ItemListEnd = o;
            S.NextNumberAfterItems = next;

            // Unit lists: a type byte, two numbers, then the units.
            while (o < d.Length - 2)
            {
                Skip(9);
                int n = Count();
                for (int i = 0; i < n; i++) ReadObject(out _);
            }
            if (o != d.Length - 2 || d[^1] != 0 || d[^2] != 0) throw Bad("unexpected end of file", o);
            S.Next = next;

            int maxId = 0;
            foreach (var t in S.ItemTables.Values) maxId = Math.Max(maxId, BitConverter.ToInt32(d, t.Start + 4));
            if (S.Counter < maxId || S.Counter > 10_000_000) throw Bad($"unexpected item id counter {S.Counter} (largest id {maxId})", ne + ItemCounterAfterName);

            // Kinds of gear: one example of each, preferring one the game never changed.
            foreach (var group in S.ItemTables.GroupBy(kv => kv.Value.Strings.GetValueOrDefault(1) ?? ""))
            {
                if (group.Key.Length == 0) continue;
                var pick = group.OrderBy(kv => d[kv.Value.Start + 8]).First();
                var cls = S.ObjectClass[pick.Key];
                var t = pick.Value;
                g.TryReadTable(t.Start, out int end);
                S.Kinds.Add(new GearKind(group.Key, cls, S.Schemas.GetValueOrDefault(cls, 1), d.AsSpan(t.Start, end - t.Start).ToArray()));
            }
            S.Kinds.Sort((a, b) => string.Compare(a.Name, b.Name, StringComparison.OrdinalIgnoreCase));
            return S;
        }

        int ReadObject(out bool inline)
        {
            inline = false;
            int at = o;
            int tag = U16();
            if (tag == 0) return 0;
            if (tag == 0x7FFF) throw Bad("large object number", at);
            string cls;
            if (tag == 0xFFFF)
            {
                int schema = U16();
                int len = U16();
                Need(len);
                cls = Encoding.Latin1.GetString(d, o, len); o += len;
                S.Classes[next] = cls; S.Schemas[cls] = schema;
                S.Tags.Add(new Tag(at, TagKind.NewClass, next));
                next++;
            }
            else if ((tag & 0x8000) != 0)
            {
                int c = tag & 0x7FFF;
                if (!S.Classes.TryGetValue(c, out var known)) throw Bad("unknown class reference", at);
                cls = known;
                S.Tags.Add(new Tag(at, TagKind.ClassRef, c));
            }
            else
            {
                if (!S.ObjectClass.ContainsKey(tag)) throw Bad("unknown object reference", at);
                S.Tags.Add(new Tag(at, TagKind.BackRef, tag));
                return tag;
            }
            inline = true;
            int num = next++;
            S.ObjectClass[num] = cls;
            ReadBody(cls, num);
            return num;
        }

        Table ReadTable()
        {
            var t = g.TryReadTable(o, out int end) ?? throw Bad("unreadable property table", o);
            o = end;
            return t;
        }

        void ReadBody(string cls, int num)
        {
            if (ItemClasses.Contains(cls)) S.ItemTables[num] = ReadTable();
            else if (UnitClasses.Contains(cls))
            {
                Skip(12);
                var list = new UnitList { CountOffset = o };
                int n = Count();
                for (int i = 0; i < n; i++)
                {
                    int at = o;
                    int item = ReadObject(out bool inl);
                    list.Entries.Add(new Entry(at, o - at, item, inl));
                }
                list.End = o;
                var t = ReadTable();
                S.Units[t.Start] = list;
            }
            else if (cls == "CMapInvItem") { ReadTable(); ReadObject(out _); }
            else if (cls == "CMissionDataInfo")
            {
                ReadTable();
                for (int k = 0; k < 2; k++) { int n = Count(); for (int i = 0; i < n; i++) ReadObject(out _); }
            }
            else if (cls == "CElement")
            {
                if (!g.TryReadCString(ref o, out _)) throw Bad("bad element name", o);
                Skip(12);
                Skip(2 * Count());
            }
            else throw Bad("unknown class " + cls, o);
        }
    }

    /// <summary>Kinds of gear in this save and, for kinds it lacks, in other saves in the same folder.</summary>
    public IReadOnlyList<GearKind> CollectGearKinds()
    {
        var kinds = GearKinds.ToDictionary(k => k.Name);
        try
        {
            var dir = System.IO.Path.GetDirectoryName(System.IO.Path.GetFullPath(Path));
            if (dir != null)
                foreach (var f in Directory.GetFiles(dir, "*.ssg"))
                {
                    if (string.Equals(System.IO.Path.GetFullPath(f), System.IO.Path.GetFullPath(Path), StringComparison.OrdinalIgnoreCase)) continue;
                    try { foreach (var k in new SaveGame(f).GearKinds) kinds.TryAdd(k.Name, k); }
                    catch (Exception) { /* not readable: skip */ }
                }
        }
        catch (IOException) { }
        return kinds.Values.OrderBy(k => k.Name, StringComparer.OrdinalIgnoreCase).ToList();
    }
}
