// TT Games' Switch archives (.DATNX: LEGO Harry Potter Collection's HARRY1.DATNX, HARRY1B.DATNX, ...). The games load their NVN shaders from scene files inside them (NU20 files,
// each holding its materials' control sections and code areas), so no RomFS file has them in the clear and the split cannot read them: this tool decodes every entry and keeps
// the shaders, for shader_split.py (tt_shaders).
//
// Layout (LEGO Harry Potter Collection 1.0.2): u64 offset of the index, u64 its length, then the entries' data; the index: i32 -1, i32 entry count, then per entry 24 bytes
// {u64 offset, u32 0x12345678, u32 stored length, u32 length, u32 compression (low byte: 0 stored, 4 LZHAM as a zlib-style stream, header byte 0x0E = method 14)}, then a u32
// hash of each entry's name (no names). A shader in an entry is a control section (magic 0x98761234, its length at +0x20, 0x760 to 0x880) followed right away by its code area
// (magic 0x12345678, or 0x12345679 for compute; its length at control +0x704), as the game hands them to nvnProgramSetShaders.
//
// The launcher's package (launcher_dll/launcher.pkiswitch, its index, and launcher.pkdswitch, its data) holds the front end's shaders the same way, its entries zlib streams:
// the index is u32 3, u32 0, u32 entry count, then per entry 16 bytes {u32 length, u32 stored length (0: an empty entry, an 8-byte zlib stream of nothing, its length field 8), u32 offset in the data file, u32 name
// hash}; the data file starts with the same 12 bytes.
//
// tt_dat shaders <RomFS folder> <out folder>: for each *.DATNX and *.pkdswitch under the RomFS (sorted by path), <out>/<its path with '/' as '_'>.ttsh holds the shaders found in it, each
// control section followed by its code area, once each (the first place found, in entry order), and <out>/tt_dat.txt the counts. Exit 2 when an entry fails to decode, 3 (with
// a [RED] line) when an archive's layout is not the one above.
using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Security.Cryptography;

static class Program
{
    const uint CtlMagic = 0x98761234, GfxMagic = 0x12345678, CsMagic = 0x12345679;

    static int Main(string[] args)
    {
        if (args.Length != 3 || args[0] != "shaders") { Console.Error.WriteLine("usage: tt_dat shaders <RomFS folder> <out folder>"); return 1; }
        string romfs = Path.GetFullPath(args[1]), outDir = args[2];
        var archives = Directory.EnumerateFiles(romfs, "*", SearchOption.AllDirectories)
            .Where(p => p.EndsWith(".DATNX", StringComparison.OrdinalIgnoreCase) || p.EndsWith(".pkdswitch", StringComparison.OrdinalIgnoreCase))
            .Select(p => Path.GetRelativePath(romfs, p).Replace('\\', '/')).OrderBy(p => p, StringComparer.Ordinal).ToList();
        Directory.CreateDirectory(outDir);
        var report = new List<string>(); int failed = 0;
        foreach (var rel in archives)
        {
            var sw = System.Diagnostics.Stopwatch.StartNew();
            (int entries, int bad, long raw, int shaders, long bytes) r;
            try { r = Scan(Path.Combine(romfs, rel), Path.Combine(outDir, rel.Replace('/', '_') + ".ttsh")); }
            catch (Exception e) when (e is InvalidDataException || e is IOException || e is ArgumentException)   // an archive of a layout this tool does not know (another TT game)
            { Console.WriteLine($"[RED] {e.Message}"); return 3; }
            var (entries, bad, raw, shaders, bytes) = r;
            failed += bad;
            string line = $"{rel}: {entries} entries ({bad} failed), {raw / 1048576.0:F1} MB decoded, {shaders} shaders ({bytes / 1048576.0:F1} MB) in {sw.Elapsed.TotalSeconds:F1} s";
            Console.WriteLine(line); report.Add(line);
        }
        File.WriteAllLines(Path.Combine(outDir, "tt_dat.txt"), report);
        return failed > 0 ? 2 : 0;
    }

    record struct Entry(long Offset, int Stored, int Length, int Kind);

    static List<Entry> ReadIndex(Microsoft.Win32.SafeHandles.SafeFileHandle h, long size, string path)
    {
        var hdr = new byte[16]; RandomAccess.Read(h, hdr, 0);
        long toc = BinaryPrimitives.ReadInt64LittleEndian(hdr), tsz = BinaryPrimitives.ReadInt64LittleEndian(hdr.AsSpan(8));
        if (toc < 16 || tsz < 8 || toc + tsz > size) throw new InvalidDataException($"{path}: not a TT archive (index at {toc:x}, {tsz} bytes)");
        var t = new byte[tsz]; RandomAccess.Read(h, t, toc);
        int n = BinaryPrimitives.ReadInt32LittleEndian(t.AsSpan(4));
        if (BinaryPrimitives.ReadInt32LittleEndian(t) != -1 || n < 0 || 8 + 24L * n > tsz) throw new InvalidDataException($"{path}: unknown index layout");
        var list = new List<Entry>(n);
        for (int i = 0; i < n; i++)
        {
            var e = t.AsSpan(8 + 24 * i);
            if (BinaryPrimitives.ReadUInt32LittleEndian(e[8..]) != 0x12345678) throw new InvalidDataException($"{path}: entry {i} has no marker");
            list.Add(new Entry(BinaryPrimitives.ReadInt64LittleEndian(e), BinaryPrimitives.ReadInt32LittleEndian(e[12..]), BinaryPrimitives.ReadInt32LittleEndian(e[16..]), e[20]));
        }
        return list;
    }

    // The launcher package's index (.pkiswitch beside the .pkdswitch): the entries as zlib streams (kind 1)
    static List<Entry> ReadPackageIndex(string path, long size)
    {
        string idx = Path.ChangeExtension(path, ".pkiswitch");
        if (!File.Exists(idx)) throw new InvalidDataException($"{path}: no index {Path.GetFileName(idx)} beside it");
        var t = File.ReadAllBytes(idx);
        int n = t.Length >= 12 ? BinaryPrimitives.ReadInt32LittleEndian(t.AsSpan(8)) : -1;
        if (n < 0 || BinaryPrimitives.ReadInt32LittleEndian(t) != 3 || 12 + 16L * n > t.Length) throw new InvalidDataException($"{idx}: unknown index layout");
        var raw = new (int len, int zs, long off)[n];
        for (int i = 0; i < n; i++) { var e = t.AsSpan(12 + 16 * i); raw[i] = (BinaryPrimitives.ReadInt32LittleEndian(e), BinaryPrimitives.ReadInt32LittleEndian(e[4..]), BinaryPrimitives.ReadUInt32LittleEndian(e[8..])); }
        var list = new List<Entry>(n);
        for (int i = 0; i < n; i++)
        {
            if (raw[i].zs == 0) { list.Add(new Entry(raw[i].off, 0, 0, 0)); continue; }
            if (raw[i].off < 12 || raw[i].off + raw[i].zs > size || raw[i].zs < 0) throw new InvalidDataException($"{path}: entry {i} out of the file");
            list.Add(new Entry(raw[i].off, raw[i].zs, raw[i].len, 1));
        }
        return list;
    }

    static (int entries, int bad, long raw, int shaders, long bytes) Scan(string path, string outPath)
    {
        using var h = File.OpenHandle(path, FileMode.Open, FileAccess.Read, FileShare.Read, FileOptions.RandomAccess);
        long size = RandomAccess.GetLength(h);
        var entries = path.EndsWith(".pkdswitch", StringComparison.OrdinalIgnoreCase) ? ReadPackageIndex(path, size) : ReadIndex(h, size, path);
        var found = new ConcurrentDictionary<int, List<byte[]>>(); int bad = 0; long raw = 0;
        Parallel.For(0, entries.Count, new ParallelOptions { MaxDegreeOfParallelism = Environment.ProcessorCount }, i =>
        {
            var e = entries[i];
            var z = new byte[e.Stored]; RandomAccess.Read(h, z, e.Offset);
            byte[] r;
            try
            {
                if (e.Kind == 0 && e.Stored == e.Length) r = z;
                else if (e.Kind == 4) { r = new byte[e.Length]; if (Lzham.Decompress(z, r, true) != e.Length) throw new InvalidDataException("short output"); }
                else if (e.Kind == 1)
                {
                    r = new byte[e.Length];
                    using var zs = new System.IO.Compression.ZLibStream(new MemoryStream(z), System.IO.Compression.CompressionMode.Decompress);
                    zs.ReadExactly(r);
                }
                else throw new InvalidDataException($"compression {e.Kind}");
            }
            catch (Exception ex) { if (Interlocked.Increment(ref bad) <= 5) Console.Error.WriteLine($"[RED] {path} entry {i}: {ex.Message}"); return; }
            Interlocked.Add(ref raw, e.Length);
            var s = Shaders(r); if (s.Count > 0) found[i] = s;
        });
        // once each, in entry order: the same file always gives the same output
        var seen = new HashSet<string>(); int n = 0; long bytes = 0;
        using (var o = File.Create(outPath))
            foreach (var i in found.Keys.Order())
                foreach (var s in found[i])
                    if (seen.Add(Convert.ToHexString(SHA256.HashData(s)))) { o.Write(s); n++; bytes += s.Length; }
        return (entries.Count, bad, raw, n, bytes);
    }

    // Each control section followed right away by a code area of its stage family, with the lengths in range
    static List<byte[]> Shaders(byte[] d)
    {
        var list = new List<byte[]>(); var span = d.AsSpan(); Span<byte> m = stackalloc byte[4]; BinaryPrimitives.WriteUInt32LittleEndian(m, CtlMagic);
        for (int a = 0; ;)
        {
            int k = span[a..].IndexOf(m); if (k < 0) break; a += k;
            if (a + 0x708 <= d.Length)
            {
                int nctl = BinaryPrimitives.ReadInt32LittleEndian(span[(a + 0x20)..]), ncode = BinaryPrimitives.ReadInt32LittleEndian(span[(a + 0x704)..]);
                long end = (long)a + nctl + ncode;
                if (nctl >= 0x760 && nctl <= 0x880 && ncode >= 0x30 && end <= d.Length)
                {
                    uint cm = BinaryPrimitives.ReadUInt32LittleEndian(span[(a + nctl)..]);
                    if (cm == GfxMagic || cm == CsMagic) { list.Add(span[a..(int)end].ToArray()); a = (int)end; continue; }
                }
            }
            a += 4;
        }
        return list;
    }
}
