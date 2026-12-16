// Python's pickle format, data only: a reader that understands numbers, text, bytes, lists, tuples
// and dicts (the opcodes of protocols 0 to 5 for those) and refuses everything else (classes,
// functions, any opcode that would make Python run code), so a game's file can only ever give data.
// Ren'Py keeps its archives' indexes this way (renpy/loader.py). And a writer for the same data, in
// protocol 2 opcodes only (Python 2 and 3 both read them).

using System.Buffers.Binary;
using System.Numerics;
using System.Text;

namespace MMOD.Dump;

internal static class Pickle
{
    // Python's values as: null, bool, BigInteger, double, string, byte[], List<object?> (list),
    // object?[] (tuple), Dictionary<object, object?> (dict; keys strings, numbers or byte arrays).
    // `bytesKeys`: where a dict's key was bytes (Python 2's str), its text -> its bytes, so it can be
    // written back the same.
    public static object? Read(byte[] data, Dictionary<string, byte[]>? bytesKeys = null)
    {
        var stack = new List<object?>();
        var marks = new Stack<int>();
        var memo = new Dictionary<long, object?>();
        var pos = 0;

        byte U8() => pos < data.Length ? data[pos++] : throw Bad("ends early");
        ReadOnlySpan<byte> Take(long n)
        {
            if (n < 0 || pos + n > data.Length) throw Bad("ends early");
            var s = data.AsSpan(pos, (int)n);
            pos += (int)n;
            return s;
        }
        string Line()
        {
            var end = Array.IndexOf(data, (byte)'\n', pos);
            if (end < 0) throw Bad("ends early");
            var s = Encoding.ASCII.GetString(data, pos, end - pos);
            pos = end + 1;
            return s;
        }
        object? Pop()
        {
            if (stack.Count == 0) throw Bad("is damaged");
            var v = stack[^1];
            stack.RemoveAt(stack.Count - 1);
            return v;
        }
        List<object?> PopMark()
        {
            if (marks.Count == 0) throw Bad("is damaged");
            var at = marks.Pop();
            if (at > stack.Count) throw Bad("is damaged");
            var items = stack.GetRange(at, stack.Count - at);
            stack.RemoveRange(at, stack.Count - at);
            return items;
        }
        object? Top() => stack.Count > 0 ? stack[^1] : throw Bad("is damaged");
        void SetItems(object? target, List<object?> items)
        {
            if (target is not Dictionary<object, object?> dict || items.Count % 2 != 0) throw Bad("is damaged");
            for (var i = 0; i < items.Count; i += 2) dict[Key(items[i], bytesKeys)] = items[i + 1];
        }

        for (var steps = 0; ; ++steps)
        {
            if (steps > 50_000_000) throw Bad("is too big");
            var op = U8();
            switch (op)
            {
                case 0x80: U8(); break;                                  // PROTO
                case 0x95: Take(8); break;                               // FRAME
                case (byte)'.': return Pop();                            // STOP
                case (byte)'(': marks.Push(stack.Count); break;          // MARK
                case (byte)'N': stack.Add(null); break;
                case 0x88: stack.Add(true); break;                       // NEWTRUE
                case 0x89: stack.Add(false); break;                      // NEWFALSE
                case (byte)'J': stack.Add(new BigInteger(BinaryPrimitives.ReadInt32LittleEndian(Take(4)))); break;
                case (byte)'K': stack.Add(new BigInteger(U8())); break;
                case (byte)'M': stack.Add(new BigInteger(BinaryPrimitives.ReadUInt16LittleEndian(Take(2)))); break;
                case 0x8A: stack.Add(new BigInteger(Take(U8()), isUnsigned: false, isBigEndian: false)); break;  // LONG1
                case 0x8B:                                                                                       // LONG4
                {
                    var n = BinaryPrimitives.ReadInt32LittleEndian(Take(4));
                    stack.Add(new BigInteger(Take(n), isUnsigned: false, isBigEndian: false));
                    break;
                }
                case (byte)'I':                                          // INT (text; "01"/"00" are True/False)
                {
                    var s = Line();
                    stack.Add(s == "01" ? true : s == "00" ? false : BigInteger.Parse(s));
                    break;
                }
                case (byte)'L': stack.Add(BigInteger.Parse(Line().TrimEnd('L'))); break;                          // LONG (text)
                case (byte)'G': stack.Add(BinaryPrimitives.ReadDoubleBigEndian(Take(8))); break;                  // BINFLOAT
                case (byte)'F': stack.Add(double.Parse(Line(), System.Globalization.CultureInfo.InvariantCulture)); break;
                case (byte)'X': stack.Add(Encoding.UTF8.GetString(Take(BinaryPrimitives.ReadUInt32LittleEndian(Take(4))))); break;  // BINUNICODE
                case 0x8C: stack.Add(Encoding.UTF8.GetString(Take(U8()))); break;                                // SHORT_BINUNICODE
                case 0x8D: stack.Add(Encoding.UTF8.GetString(Take((long)BinaryPrimitives.ReadUInt64LittleEndian(Take(8))))); break;  // BINUNICODE8
                // Python 2 strings (bytes); read as bytes.
                case (byte)'T': stack.Add(Take(BinaryPrimitives.ReadInt32LittleEndian(Take(4))).ToArray()); break;  // BINSTRING
                case (byte)'U': stack.Add(Take(U8()).ToArray()); break;                                           // SHORT_BINSTRING
                case (byte)'B': stack.Add(Take(BinaryPrimitives.ReadUInt32LittleEndian(Take(4))).ToArray()); break;  // BINBYTES
                case (byte)'C': stack.Add(Take(U8()).ToArray()); break;                                           // SHORT_BINBYTES
                case 0x8E: stack.Add(Take((long)BinaryPrimitives.ReadUInt64LittleEndian(Take(8))).ToArray()); break;  // BINBYTES8
                case (byte)'V': stack.Add(Unescape(Line())); break;                                               // UNICODE (text)
                case (byte)']': stack.Add(new List<object?>()); break;   // EMPTY_LIST
                case (byte)')': stack.Add(Array.Empty<object?>()); break;// EMPTY_TUPLE
                case (byte)'}': stack.Add(new Dictionary<object, object?>()); break;  // EMPTY_DICT
                case (byte)'l': stack.Add(PopMark()); break;             // LIST
                case (byte)'t': stack.Add(PopMark().ToArray()); break;   // TUPLE
                case 0x85: stack.Add(new[] { Pop() }); break;            // TUPLE1
                case 0x86: { var b = Pop(); var a = Pop(); stack.Add(new[] { a, b }); break; }               // TUPLE2
                case 0x87: { var c = Pop(); var b = Pop(); var a = Pop(); stack.Add(new[] { a, b, c }); break; }  // TUPLE3
                case (byte)'d':                                          // DICT
                {
                    var dict = new Dictionary<object, object?>();
                    SetItems(dict, PopMark());
                    stack.Add(dict);
                    break;
                }
                case (byte)'a':                                          // APPEND
                {
                    var v = Pop();
                    if (Top() is not List<object?> list) throw Bad("is damaged");
                    list.Add(v);
                    break;
                }
                case (byte)'e':                                          // APPENDS
                {
                    var items = PopMark();
                    if (Top() is not List<object?> list) throw Bad("is damaged");
                    list.AddRange(items);
                    break;
                }
                case (byte)'s':                                          // SETITEM
                {
                    var v = Pop();
                    var k = Pop();
                    SetItems(Top(), new List<object?> { k, v });
                    break;
                }
                case (byte)'u':                                          // SETITEMS
                {
                    var items = PopMark();
                    SetItems(Top(), items);
                    break;
                }
                // Python 3 writes bytes in protocol 2 as calls: bytes() for b"", and
                // _codecs.encode(text, "latin1") for the rest. Those two are let through (as the
                // bytes they make); any other name is refused below.
                case (byte)'c':                                          // GLOBAL
                {
                    var name = Line() + "." + Line();
                    if (name is not ("__builtin__.bytes" or "builtins.bytes" or "_codecs.encode")) throw Code(op, name);
                    stack.Add(new Callable(name));
                    break;
                }
                case (byte)'R':                                          // REDUCE
                {
                    var args = Pop();
                    if (Pop() is not Callable f || args is not object?[] a) throw Code(op, null);
                    if (f.Name.EndsWith("bytes") && a.Length == 0) stack.Add(Array.Empty<byte>());
                    else if (f.Name == "_codecs.encode" && a.Length == 2 && a[0] is string s && a[1] is "latin1" or "latin-1") stack.Add(Encoding.Latin1.GetBytes(s));
                    else throw Code(op, f.Name);
                    break;
                }
                case (byte)'0': Pop(); break;                            // POP
                case (byte)'1': PopMark(); break;                        // POP_MARK
                case (byte)'2': stack.Add(Top()); break;                 // DUP
                case (byte)'q': memo[U8()] = Top(); break;               // BINPUT
                case (byte)'r': memo[BinaryPrimitives.ReadUInt32LittleEndian(Take(4))] = Top(); break;  // LONG_BINPUT
                case (byte)'p': memo[long.Parse(Line())] = Top(); break; // PUT
                case 0x94: memo[memo.Count] = Top(); break;              // MEMOIZE
                case (byte)'h': stack.Add(memo.TryGetValue(U8(), out var h) ? h : throw Bad("is damaged")); break;  // BINGET
                case (byte)'j': stack.Add(memo.TryGetValue(BinaryPrimitives.ReadUInt32LittleEndian(Take(4)), out var j) ? j : throw Bad("is damaged")); break;
                case (byte)'g': stack.Add(memo.TryGetValue(long.Parse(Line()), out var g) ? g : throw Bad("is damaged")); break;
                default:
                    // BUILD, INST, OBJ, NEWOBJ, STACK_GLOBAL, EXT*, PERSID, ... : code, not data.
                    throw Code(op, null);
            }
        }
    }

    private sealed record Callable(string Name);

    private static InvalidDataException Code(byte op, string? name) =>
        new($"The game's index holds something other than plain data (pickle opcode 0x{op:X2}{(name != null ? ", " + name : "")}); MMOD doesn't read it.");

    private static readonly Encoding StrictUtf8 = new UTF8Encoding(false, throwOnInvalidBytes: true);

    private static object Key(object? k, Dictionary<string, byte[]>? bytesKeys)
    {
        switch (k)
        {
            case string or BigInteger or bool or double:
                return k;
            case byte[] b:  // Python 2's str: UTF-8 text (as Ren'Py's names), else one byte a character
            {
                string text;
                try { text = StrictUtf8.GetString(b); }
                catch (DecoderFallbackException) { text = Encoding.Latin1.GetString(b); }
                if (bytesKeys != null) bytesKeys[text] = b;
                return text;
            }
            default:
                throw Bad("has a key MMOD doesn't read");
        }
    }

    private static string Unescape(string s)
    {
        var sb = new StringBuilder(s.Length);
        for (var i = 0; i < s.Length; ++i)
        {
            if (s[i] != '\\' || i + 1 >= s.Length)
            {
                sb.Append(s[i]);
                continue;
            }
            var c = s[++i];
            if (c == 'u' && i + 4 < s.Length) { sb.Append((char)Convert.ToInt32(s.Substring(i + 1, 4), 16)); i += 4; }
            else if (c == 'U' && i + 8 < s.Length) { sb.Append(char.ConvertFromUtf32(Convert.ToInt32(s.Substring(i + 1, 8), 16))); i += 8; }
            else if (c == 'n') sb.Append('\n');
            else sb.Append(c);
        }
        return sb.ToString();
    }

    private static InvalidDataException Bad(string what) => new($"The game's index {what}.");

    // ---- Writing (protocol 2 opcodes) ---------------------------------------------------------

    public sealed class Writer
    {
        private readonly MemoryStream m_ = new();

        public Writer() => m_.Write(new byte[] { 0x80, 2 });
        public byte[] Finish()
        {
            m_.WriteByte((byte)'.');
            return m_.ToArray();
        }

        public void Mark() => m_.WriteByte((byte)'(');
        public void EmptyDict() => m_.WriteByte((byte)'}');
        public void EmptyList() => m_.WriteByte((byte)']');
        public void SetItems() => m_.WriteByte((byte)'u');
        public void Appends() => m_.WriteByte((byte)'e');
        public void Tuple() => m_.WriteByte((byte)'t');

        public void Text(string s)
        {
            var b = Encoding.UTF8.GetBytes(s);
            m_.WriteByte((byte)'X');
            Span<byte> n = stackalloc byte[4];
            BinaryPrimitives.WriteUInt32LittleEndian(n, (uint)b.Length);
            m_.Write(n);
            m_.Write(b);
        }

        // Bytes: Python 2's str (SHORT_BINSTRING/BINSTRING), or Python 3's bytes (protocol 3 opcodes)
        // when the game's own index used them.
        public void Bytes(byte[] b, bool python3)
        {
            Span<byte> n = stackalloc byte[4];
            if (b.Length < 256)
            {
                m_.WriteByte(python3 ? (byte)'C' : (byte)'U');
                m_.WriteByte((byte)b.Length);
            }
            else
            {
                m_.WriteByte(python3 ? (byte)'B' : (byte)'T');
                BinaryPrimitives.WriteInt32LittleEndian(n, b.Length);
                m_.Write(n);
            }
            m_.Write(b);
        }

        public void Integer(BigInteger v)
        {
            var b = v.ToByteArray(isUnsigned: false, isBigEndian: false);
            m_.WriteByte(0x8A);  // LONG1
            m_.WriteByte((byte)b.Length);
            m_.Write(b);
        }
    }
}
