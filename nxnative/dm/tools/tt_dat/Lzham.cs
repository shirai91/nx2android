// LZHAM decompressor (memory to memory), a managed port of the public domain LZHAM codec by Rich Geldreich (github.com/richgel999/lzham_codec at commit d379b1f,
// public domain: the declaration at the end of its include/lzham.h; see dm/third_party/README.md), from lzhamdecomp: lzham_lzdecomp.cpp,
// lzham_symbol_codec.cpp, lzham_huffman_codes.cpp, lzham_prefix_coding.cpp, lzham_lzdecompbase.cpp). Only what a whole-buffer decode needs: no streaming, no seed bytes.
// The adaptive Huffman tables are rebuilt exactly as the C++ codec rebuilds them (the stream depends on it): stable sort by frequency, Moffat-Katajainen code lengths,
// the LHArc length limit, canonical codes.
using System;

static class Lzham
{
    const uint ArithMinLen = 0x01000000, ArithMaxLen = 0xFFFFFFFF, ProbBits = 11, ProbScale = 1 << 11, ProbMoveBits = 5;
    const int NumStates = 12, NumLitStates = 7, MinMatchLen = 2, MaxMatchLen = 257, LZXNumSpecialLengths = 2, LZXLowestUsableMatchSlot = 1, NumHugeMatchCodes = 1, LZXNumSecondaryLengths = 249;
    const int MaxExpectedCodeSize = 16, MaxTableBits = 11, DefaultMaxUpdateInterval = 64, DefaultAdaptRate = 64;

    static readonly byte[] LiteralNextState = { 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 4, 5, 7, 7, 7, 7, 7, 7, 7, 10, 10, 10, 10, 10 };
    static readonly uint[] HugeMatchBaseLen = { MaxMatchLen + 1, MaxMatchLen + 1 + 256, MaxMatchLen + 1 + 256 + 1024, MaxMatchLen + 1 + 256 + 1024 + 4096 };
    static readonly int[] HugeMatchCodeLen = { 8, 10, 12, 16 };
    static readonly byte[] NumLzxPositionSlots = { 30, 32, 34, 36, 38, 40, 42, 44, 46, 48, 50, 52, 54, 58, 66 };
    static readonly ushort[,] TableUpdateSettings = { { 4, 32 }, { 5, 33 }, { 6, 34 }, { 7, 35 }, { 8, 36 }, { 16, 48 }, { 32, 72 }, { 64, 64 }, { 98, 80 }, { 128, 96 },
        { 192, 112 }, { 256, 128 }, { 512, 160 }, { 1024, 192 }, { 2048, 224 }, { 2048, 256 }, { 2048, 288 }, { 2048, 320 }, { 2048, 352 }, { 2048, 384 } };
    static readonly uint[] PositionBase = new uint[128];
    static readonly byte[] PositionExtraBits = new byte[128];

    static Lzham()
    {
        // lzham_lzdecompbase.cpp's tables: extra bits 0,0,0,0,1,1,2,2,... up to 25 (pairs), bases their running sum
        for (int i = 0, j = 0; i < 128; i += 2) { PositionExtraBits[i] = PositionExtraBits[i + 1] = (byte)j; if (i != 0 && j < 25) j++; }
        for (uint i = 0, j = 0; i < 128; i++) { PositionBase[i] = j; j += 1u << PositionExtraBits[i]; }
    }

    static uint FloorLog2(uint v) { uint l = 0; while (v > 1) { v >>= 1; l++; } return l; }
    static uint CeilLog2(uint v) { uint l = FloorLog2(v); if (l != 32 && v > (1u << (int)l)) l++; return l; }

    sealed class DecoderTables
    {
        public uint TableBits, TableMaxCode, DecodeStartCodeSize, MinCodeSize, MaxCodeSize;
        public uint[] MaxCodes = new uint[MaxExpectedCodeSize + 1];
        public int[] ValPtrs = new int[MaxExpectedCodeSize + 1];
        public uint[] Lookup = Array.Empty<uint>();
        public ushort[] Sorted = Array.Empty<ushort>();
        public DecoderTables Clone()
        {
            var t = (DecoderTables)MemberwiseClone();
            t.MaxCodes = (uint[])MaxCodes.Clone(); t.ValPtrs = (int[])ValPtrs.Clone(); t.Lookup = (uint[])Lookup.Clone(); t.Sorted = (ushort[])Sorted.Clone();
            return t;
        }

        // prefix_coding::generate_decoder_tables
        public void Generate(uint numSyms, byte[] codeSizes, uint tableBits)
        {
            var numCodes = new uint[MaxExpectedCodeSize + 1]; var minCodes = new uint[MaxExpectedCodeSize]; var sortedPositions = new uint[MaxExpectedCodeSize + 1];
            for (int i = 0; i < numSyms; i++) numCodes[codeSizes[i]]++;
            uint nextCode = 0, totalUsed = 0, maxCs = 0, minCs = uint.MaxValue;
            for (int i = 1; i <= MaxExpectedCodeSize; i++)
            {
                uint n = numCodes[i];
                if (n == 0) MaxCodes[i - 1] = 0;
                else
                {
                    minCs = Math.Min(minCs, (uint)i); maxCs = Math.Max(maxCs, (uint)i);
                    minCodes[i - 1] = nextCode;
                    uint mc = nextCode + n - 1;
                    MaxCodes[i - 1] = 1 + ((mc << (16 - i)) | ((1u << (16 - i)) - 1));
                    ValPtrs[i - 1] = (int)totalUsed;
                    sortedPositions[i] = totalUsed;
                    nextCode += n; totalUsed += n;
                }
                nextCode <<= 1;
            }
            if (Sorted.Length < numSyms) Sorted = new ushort[numSyms];
            MinCodeSize = minCs; MaxCodeSize = maxCs;
            for (int i = 0; i < numSyms; i++) { uint c = codeSizes[i]; if (c != 0) Sorted[sortedPositions[c]++] = (ushort)i; }
            if (tableBits <= MinCodeSize) tableBits = 0;
            TableBits = tableBits;
            if (tableBits != 0)
            {
                int size = 1 << (int)tableBits;
                if (Lookup.Length < size) Lookup = new uint[size];
                Array.Fill(Lookup, uint.MaxValue, 0, size);
                for (int cs = 1; cs <= tableBits; cs++)
                {
                    if (numCodes[cs] == 0) continue;
                    int fillSize = (int)tableBits - cs, fillNum = 1 << fillSize;
                    uint minCode = minCodes[cs - 1], k = MaxCodes[cs - 1], maxCode = k == 0 ? uint.MaxValue : (k - 1) >> (16 - cs);
                    int valPtr = ValPtrs[cs - 1];
                    for (uint code = minCode; code <= maxCode; code++)
                    {
                        uint sym = Sorted[valPtr + (int)(code - minCode)];
                        for (int j = 0; j < fillNum; j++) Lookup[j + (int)(code << fillSize)] = sym | ((uint)cs << 16);
                    }
                }
            }
            for (int i = 0; i < MaxExpectedCodeSize; i++) ValPtrs[i] -= (int)minCodes[i];
            TableMaxCode = 0; DecodeStartCodeSize = MinCodeSize;
            if (tableBits != 0)
            {
                int i;
                for (i = (int)tableBits; i >= 1; i--) if (numCodes[i] != 0) { TableMaxCode = MaxCodes[i - 1]; break; }
                if (i >= 1)
                {
                    DecodeStartCodeSize = tableBits + 1;
                    for (i = (int)tableBits + 1; i <= maxCs; i++) if (numCodes[i] != 0) { DecodeStartCodeSize = (uint)i; break; }
                }
            }
            MaxCodes[MaxExpectedCodeSize] = uint.MaxValue; ValPtrs[MaxExpectedCodeSize] = 0xFFFFF;
        }
    }

    // quasi_adaptive_huffman_data_model, decoding side
    sealed class HuffModel
    {
        public uint TotalSyms, MaxCycle, UpdateCycle, SymbolsUntilUpdate, TotalCount, DecoderTableBits, MaxUpdateInterval, AdaptRate;
        public ushort[] SymFreq; public byte[] CodeSizes; public DecoderTables Tables = new DecoderTables();

        public HuffModel Clone()
        {
            var m = (HuffModel)MemberwiseClone();
            m.SymFreq = (ushort[])SymFreq.Clone(); m.CodeSizes = (byte[])CodeSizes.Clone(); m.Tables = Tables.Clone();
            return m;
        }
        public void Init(uint totalSyms, uint maxUpdateInterval, uint adaptRate)
        {
            MaxUpdateInterval = maxUpdateInterval; AdaptRate = adaptRate; SymbolsUntilUpdate = 0;
            SymFreq = new ushort[totalSyms]; CodeSizes = new byte[totalSyms]; TotalSyms = totalSyms;
            uint maxTableBits = totalSyms <= 8 ? 4 : 1 + CeilLog2(totalSyms);
            DecoderTableBits = Math.Min(maxTableBits, (uint)MaxTableBits);
            MaxCycle = (Math.Max(24u, TotalSyms) + 6) * (MaxUpdateInterval != 0 ? MaxUpdateInterval : DefaultMaxUpdateInterval);
            MaxCycle = Math.Min(MaxCycle, 32767u);
            Reset();
        }
        public void Reset()
        {
            for (int i = 0; i < TotalSyms; i++) SymFreq[i] = 1;
            UpdateCycle = TotalSyms; TotalCount = 0; SymbolsUntilUpdate = 0;
            UpdateTables((int)Math.Min(MaxCycle, 16u), true);
        }
        void Rescale()
        {
            uint total = 0;
            for (int i = 0; i < TotalSyms; i++) { uint f = (uint)(SymFreq[i] + 1) >> 1; total += f; SymFreq[i] = (ushort)f; }
            TotalCount = total;
        }
        public void ResetUpdateRate()
        {
            TotalCount += UpdateCycle - SymbolsUntilUpdate;
            if (TotalCount > TotalSyms) Rescale();
            SymbolsUntilUpdate = UpdateCycle = Math.Min(8u, UpdateCycle);
        }
        public void UpdateTables(int forceUpdateCycle = -1, bool allOnes = false)
        {
            TotalCount += UpdateCycle;
            while (TotalCount >= 32768) Rescale();
            uint maxCodeSize = 0;
            if (allOnes && TotalSyms >= 2)
            {
                uint baseSize = FloorLog2(TotalSyms), numLeft = (TotalSyms - (1u << (int)baseSize)) * 2;
                if (numLeft > TotalSyms) numLeft = TotalSyms;
                for (int i = 0; i < TotalSyms; i++) CodeSizes[i] = (byte)(i < numLeft ? baseSize + 1 : baseSize);
                maxCodeSize = baseSize + (numLeft != 0 ? 1u : 0u);
            }
            if (maxCodeSize == 0)
            {
                uint totalFreq = HuffmanCodeSizes(TotalSyms, SymFreq, CodeSizes, out maxCodeSize);
                if (totalFreq != TotalCount) throw new InvalidOperationException("LZHAM: symbol frequencies out of step");
                if (maxCodeSize > MaxExpectedCodeSize) LimitMaxCodeSize(TotalSyms, CodeSizes, MaxExpectedCodeSize);
            }
            if (forceUpdateCycle >= 0) SymbolsUntilUpdate = UpdateCycle = (uint)forceUpdateCycle;
            else
            {
                UpdateCycle = (31u + UpdateCycle * Math.Max(32u, AdaptRate != 0 ? AdaptRate : DefaultAdaptRate)) >> 5;
                if (UpdateCycle > MaxCycle) UpdateCycle = MaxCycle;
                SymbolsUntilUpdate = UpdateCycle;
            }
            uint bits = DecoderTableBits;
            if (SymbolsUntilUpdate * FloorLog2(TotalSyms) <= (1u << (int)bits) + 64) bits = 0;   // the lookup table would cost more than it saves
            Tables.Generate(TotalSyms, CodeSizes, bits);
        }
    }

    // generate_huffman_codes: code lengths from the frequencies, the symbols in a stable ascending order of frequency (the C++ radix sort's order)
    static readonly int[] SortKeys = new int[1024];
    static uint HuffmanCodeSizes(uint numSyms, ushort[] freq, byte[] codeSizes, out uint maxCodeSize)
    {
        int used = 0; uint total = 0; var syms = new int[numSyms];
        for (int i = 0; i < numSyms; i++)
        {
            if (freq[i] == 0) codeSizes[i] = 0;
            else { total += freq[i]; syms[used++] = i; }
        }
        maxCodeSize = 0;
        if (used == 1) { codeSizes[syms[0]] = 1; maxCodeSize = 0; return total; }
        // counting sort by 16-bit frequency, stable
        var order = new int[used];
        {
            var count = new int[65537];
            for (int i = 0; i < used; i++) count[freq[syms[i]] + 1]++;
            for (int i = 1; i < count.Length; i++) count[i] += count[i - 1];
            for (int i = 0; i < used; i++) order[count[freq[syms[i]]]++] = syms[i];
        }
        var x = new int[used];
        for (int i = 0; i < used; i++) x[i] = freq[order[i]];
        MinimumRedundancy(x, used);
        uint maxLen = 0;
        for (int i = 0; i < used; i++) { uint len = (uint)x[i]; if (len > maxLen) maxLen = len; codeSizes[order[i]] = (byte)len; }
        maxCodeSize = maxLen;
        return total;
    }

    // calculate_minimum_redundancy, Alistair Moffat and Jyrki Katajainen (1996)
    static void MinimumRedundancy(int[] A, int n)
    {
        if (n == 0) return;
        if (n == 1) { A[0] = 0; return; }
        int root, leaf, next, avbl, used, dpth;
        A[0] += A[1]; root = 0; leaf = 2;
        for (next = 1; next < n - 1; next++)
        {
            if (leaf >= n || A[root] < A[leaf]) { A[next] = A[root]; A[root++] = next; } else A[next] = A[leaf++];
            if (leaf >= n || (root < next && A[root] < A[leaf])) { A[next] += A[root]; A[root++] = next; } else A[next] += A[leaf++];
        }
        A[n - 2] = 0;
        for (next = n - 3; next >= 0; next--) A[next] = A[A[next]] + 1;
        avbl = 1; used = dpth = 0; root = n - 2; next = n - 1;
        while (avbl > 0)
        {
            while (root >= 0 && A[root] == dpth) { used++; root--; }
            while (avbl > used) { A[next--] = dpth; avbl--; }
            avbl = 2 * used; dpth++; used = 0;
        }
    }

    // prefix_coding::limit_max_code_size (LHArc's method)
    static void LimitMaxCodeSize(uint numSyms, byte[] codeSizes, int maxCodeSize)
    {
        const int MaxEver = 34;
        var numCodes = new uint[MaxEver + 1]; bool shouldLimit = false;
        for (int i = 0; i < numSyms; i++) { numCodes[codeSizes[i]]++; if (codeSizes[i] > maxCodeSize) shouldLimit = true; }
        if (!shouldLimit) return;
        var nextSorted = new uint[MaxEver + 1]; uint ofs = 0;
        for (int i = 1; i <= MaxEver; i++) { nextSorted[i] = ofs; ofs += numCodes[i]; }
        if (ofs < 2 || ofs > 1024) return;
        if (ofs > (1u << maxCodeSize)) throw new InvalidOperationException("LZHAM: code lengths cannot be limited");
        for (int i = maxCodeSize + 1; i <= MaxEver; i++) numCodes[maxCodeSize] += numCodes[i];
        uint total = 0;
        for (int i = maxCodeSize; i > 0; i--) total += numCodes[i] << (maxCodeSize - i);
        if (total == (1u << maxCodeSize)) return;
        do
        {
            numCodes[maxCodeSize]--;
            int i;
            for (i = maxCodeSize - 1; i > 0; i--) { if (numCodes[i] == 0) continue; numCodes[i]--; numCodes[i + 1] += 2; break; }
            if (i == 0) throw new InvalidOperationException("LZHAM: code lengths cannot be limited");
            total--;
        } while (total != (1u << maxCodeSize));
        var newSizes = new byte[1024]; int p = 0;
        for (int i = 1; i <= maxCodeSize; i++) for (uint n = numCodes[i]; n > 0; n--) newSizes[p++] = (byte)i;
        for (int i = 0; i < numSyms; i++) { uint c = codeSizes[i]; if (c != 0) codeSizes[i] = newSizes[nextSorted[c]++]; }
    }

    // ---- the bit stream (symbol_codec, decoding): MSB first, zeros past the end ----
    ref struct Bits
    {
        public ReadOnlySpan<byte> Src; public int Pos; public ulong Buf; public int Count;
        public uint Get(int n)
        {
            while (Count < n) { uint r = Pos < Src.Length ? Src[Pos++] : 0u; Count += 8; Buf |= (ulong)r << (64 - Count); }
            if (n == 0) return 0;
            uint v = (uint)(Buf >> (64 - n)); Buf <<= n; Count -= n; return v;
        }
        public void AlignToByte() { if ((Count & 7) != 0) Get(Count & 7); }
    }

    static uint DecodeHuff(ref Bits b, HuffModel m)
    {
        while (b.Count < 24) { uint r = b.Pos < b.Src.Length ? b.Src[b.Pos++] : 0u; b.Count += 8; b.Buf |= (ulong)r << (64 - b.Count); }
        var t = m.Tables; uint k = (uint)(b.Buf >> 48) + 1, sym; int len;
        if (k <= t.TableMaxCode)
        {
            uint e = t.Lookup[b.Buf >> (64 - (int)t.TableBits)];
            sym = e & 0xFFFF; len = (int)(e >> 16);
        }
        else
        {
            len = (int)t.DecodeStartCodeSize;
            while (k > t.MaxCodes[len - 1]) len++;
            int valPtr = t.ValPtrs[len - 1] + (int)(b.Buf >> (64 - len));
            if ((uint)valPtr >= m.TotalSyms) valPtr = 0;
            sym = t.Sorted[valPtr];
        }
        b.Buf <<= len; b.Count -= len;
        m.SymFreq[sym]++;
        if (--m.SymbolsUntilUpdate == 0) m.UpdateTables();
        return sym;
    }

    /// <summary>Decodes a whole LZHAM stream into dst (its exact decoded length). zlibStream: the stream starts with the 2-byte zlib-style header (method 14), which also gives
    /// the dictionary size; else dictSizeLog2 is used. Returns the bytes written, or throws on a bad stream.</summary>
    public static int Decompress(ReadOnlySpan<byte> src, Span<byte> dst, bool zlibStream, int dictSizeLog2 = 15, int tableUpdateRate = 0)
    {
        var b = new Bits { Src = src };
        if (zlibStream)
        {
            uint cmf = b.Get(8), flg = b.Get(8);
            if (((cmf << 8) + flg) % 31 != 0 || (cmf & 15) != 14) throw new InvalidDataException("LZHAM: bad zlib header");
            if ((flg & 32) != 0) throw new InvalidDataException("LZHAM: the stream needs a preset dictionary");
            dictSizeLog2 = (int)(cmf >> 4) + 15;
        }
        if (dictSizeLog2 < 15 || dictSizeLog2 > 29) throw new InvalidDataException("LZHAM: dictionary size out of range");
        uint numLzxSlots = NumLzxPositionSlots[dictSizeLog2 - 15];
        int rate = Math.Clamp(tableUpdateRate == 0 ? 8 : tableUpdateRate, 1, 20) - 1;
        uint maxUpd = TableUpdateSettings[rate, 0], slow = TableUpdateSettings[rate, 1];

        var lit = new HuffModel(); lit.Init(256, maxUpd, slow); var deltaLit = lit.Clone();
        var main = new HuffModel(); main.Init((uint)(LZXNumSpecialLengths + (numLzxSlots - LZXLowestUsableMatchSlot) * 8), maxUpd, slow);
        var repLen0 = new HuffModel(); repLen0.Init((uint)(NumHugeMatchCodes + (MaxMatchLen - MinMatchLen + 1)), maxUpd, slow); var repLen1 = repLen0.Clone();
        var largeLen0 = new HuffModel(); largeLen0.Init((uint)(NumHugeMatchCodes + LZXNumSecondaryLengths), maxUpd, slow); var largeLen1 = largeLen0.Clone();
        var distLsb = new HuffModel(); distLsb.Init(16, maxUpd, slow);
        HuffModel[] huffs = { lit, deltaLit, main, repLen0, repLen1, largeLen0, largeLen1, distLsb };
        var isMatch = new ushort[NumStates]; var isRep = new ushort[NumStates]; var isRep0 = new ushort[NumStates]; var isRep0Single = new ushort[NumStates];
        var isRep1 = new ushort[NumStates]; var isRep2 = new ushort[NumStates];
        ushort[][] ariths = { isMatch, isRep, isRep0, isRep0Single, isRep1, isRep2 };
        void ResetArith() { foreach (var a in ariths) Array.Fill(a, (ushort)(ProbScale / 2)); }
        void ResetAll() { foreach (var h in huffs) h.Reset(); ResetArith(); }
        void ResetRates() { foreach (var h in huffs) h.ResetUpdateRate(); }
        ResetArith();

        uint arithValue = 0, arithLength = 0;
        uint ArithBit(ref Bits bb, ushort[] model, int i)
        {
            while (arithLength < ArithMinLen) { uint c = bb.Get(8); arithValue = (arithValue << 8) | c; arithLength <<= 8; }
            uint p = model[i], x = p * (arithLength >> (int)ProbBits);
            if (arithValue < x) { model[i] = (ushort)(p + ((ProbScale - p) >> (int)ProbMoveBits)); arithLength = x; return 0; }
            model[i] = (ushort)(p - (p >> (int)ProbMoveBits)); arithValue -= x; arithLength -= x; return 1;
        }
        uint HugeLen(ref Bits bb)
        {
            int n = 0;
            do { if (bb.Get(1) == 0) break; n++; } while (n < 3);
            return HugeMatchBaseLen[n] + bb.Get(HugeMatchCodeLen[n]);
        }

        int dst0 = 0, outSize = dst.Length;
        for (; ; )
        {
            uint blockType = b.Get(2);
            if (blockType == 0)   // sync block
            {
                uint t = b.Get(2);
                if (t == 1) ResetRates(); else if (t == 2) ResetAll();
                b.AlignToByte();
                if (b.Get(16) != 0 || b.Get(16) != 0xFFFF) throw new InvalidDataException("LZHAM: bad sync block");
            }
            else if (blockType == 2)   // raw block
            {
                uint n = b.Get(24), check = b.Get(8);
                if (check != ((n & 0xFF) ^ ((n >> 8) & 0xFF) ^ ((n >> 16) & 0xFF))) throw new InvalidDataException("LZHAM: bad raw block");
                n++;
                b.AlignToByte();
                while (n > 0 && b.Count >= 8) { if (dst0 >= outSize) throw new InvalidDataException("LZHAM: output too small"); dst[dst0++] = (byte)(b.Buf >> 56); b.Buf <<= 8; b.Count -= 8; n--; }
                if (n > 0)
                {
                    if (b.Pos + n > src.Length) throw new InvalidDataException("LZHAM: raw block past the input");
                    if (dst0 + n > outSize) throw new InvalidDataException("LZHAM: output too small");
                    src.Slice(b.Pos, (int)n).CopyTo(dst.Slice(dst0)); b.Pos += (int)n; dst0 += (int)n;
                }
            }
            else if (blockType == 1)   // compressed block
            {
                arithValue = 0;
                for (int i = 0; i < 4; i++) arithValue = (arithValue << 8) | b.Get(8);
                arithLength = ArithMaxLen;
                int h0 = 1, h1 = 1, h2 = 1, h3 = 1; uint state = 0;
                uint flushType = b.Get(2);
                if (flushType == 1) ResetRates(); else if (flushType == 2) ResetAll();
                for (; ; )
                {
                    if (ArithBit(ref b, isMatch, (int)state) == 0)
                    {
                        if (dst0 >= outSize) throw new InvalidDataException("LZHAM: output too small");
                        uint r;
                        if (state < NumLitStates) r = DecodeHuff(ref b, lit);
                        else
                        {
                            int at = dst0 - h0; if (at < 0) throw new InvalidDataException("LZHAM: bad delta literal");
                            r = DecodeHuff(ref b, deltaLit) ^ dst[at];
                        }
                        dst[dst0++] = (byte)r;
                        state = LiteralNextState[state];
                        continue;
                    }
                    uint matchLen = 1;
                    if (ArithBit(ref b, isRep, (int)state) != 0)
                    {
                        if (ArithBit(ref b, isRep0, (int)state) != 0)
                        {
                            if (ArithBit(ref b, isRep0Single, (int)state) != 0) state = state < NumLitStates ? 9u : 11u;
                            else
                            {
                                matchLen = DecodeHuff(ref b, state >= NumLitStates ? repLen1 : repLen0) + MinMatchLen;
                                if (matchLen == MaxMatchLen + 1) matchLen = HugeLen(ref b);
                                state = state < NumLitStates ? 8u : 11u;
                            }
                        }
                        else
                        {
                            matchLen = DecodeHuff(ref b, state >= NumLitStates ? repLen1 : repLen0) + MinMatchLen;
                            if (matchLen == MaxMatchLen + 1) matchLen = HugeLen(ref b);
                            if (ArithBit(ref b, isRep1, (int)state) != 0) { int t = h1; h1 = h0; h0 = t; }
                            else if (ArithBit(ref b, isRep2, (int)state) != 0) { int t = h2; h2 = h1; h1 = h0; h0 = t; }
                            else { int t = h3; h3 = h2; h2 = h1; h1 = h0; h0 = t; }
                            state = state < NumLitStates ? 8u : 11u;
                        }
                    }
                    else
                    {
                        int sym = (int)DecodeHuff(ref b, main) - LZXNumSpecialLengths;
                        if (sym < 0)
                        {
                            if (sym == -LZXNumSpecialLengths) break;   // end of block
                            h0 = h1 = h2 = h3 = 1; state = 0; continue;   // partial state reset
                        }
                        matchLen = (uint)(sym & 7) + 2;
                        int slot = (sym >> 3) + LZXLowestUsableMatchSlot;
                        if (matchLen == 9)
                        {
                            matchLen += DecodeHuff(ref b, state >= NumLitStates ? largeLen1 : largeLen0);
                            if (matchLen == MaxMatchLen + 1) matchLen = HugeLen(ref b);
                        }
                        int numExtra = PositionExtraBits[slot]; uint extra;
                        if (numExtra < 3) extra = b.Get(numExtra);
                        else
                        {
                            extra = 0;
                            if (numExtra > 4) extra = b.Get(numExtra - 4) << 4;
                            extra += DecodeHuff(ref b, distLsb);
                        }
                        h3 = h2; h2 = h1; h1 = h0; h0 = (int)(PositionBase[slot] + extra);
                        state = state < NumLitStates ? (uint)NumLitStates : NumLitStates + 3u;
                    }
                    if (h0 > dst0 || h0 <= 0 || dst0 + matchLen > outSize) throw new InvalidDataException("LZHAM: bad match");
                    int s = dst0 - h0;
                    if (h0 >= matchLen) { dst.Slice(s, (int)matchLen).CopyTo(dst.Slice(dst0)); dst0 += (int)matchLen; }
                    else for (uint i = 0; i < matchLen; i++) dst[dst0++] = dst[s++];
                }
                b.AlignToByte();
            }
            else return dst0;   // end of stream (the adler-32 after it is not checked)
        }
    }
}
