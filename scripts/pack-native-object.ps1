param(
    [Parameter(Mandatory = $true)][string]$InputObject,
    [Parameter(Mandatory = $true)][string]$OutputObject
)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
public static class WinUcNativeObject
{
    static ushort U16(byte[] b, int at) { return BitConverter.ToUInt16(b, at); }
    static uint U32(byte[] b, int at) { return BitConverter.ToUInt32(b, at); }
    static void W16(byte[] b, int at, ushort value) { Buffer.BlockCopy(BitConverter.GetBytes(value), 0, b, at, 2); }
    static void W32(byte[] b, int at, uint value) { Buffer.BlockCopy(BitConverter.GetBytes(value), 0, b, at, 4); }
    static string Name(byte[] b, int at, int length)
    {
        int end = at;
        while (end < at + length && b[end] != 0) end++;
        return Encoding.ASCII.GetString(b, at, end - at);
    }
    static void SectionName(byte[] b, int at, string name)
    {
        Array.Clear(b, at, 8);
        byte[] encoded = Encoding.ASCII.GetBytes(name);
        Buffer.BlockCopy(encoded, 0, b, at, encoded.Length);
    }
    public static void Pack(string input, string output)
    {
        byte[] b = File.ReadAllBytes(input);
        int sections = U16(b, 2), symbols = (int)U32(b, 8), count = (int)U32(b, 12);
        W16(b, 0, 0x14c);
        for (int i = 0; i < sections; i++)
        {
            int header = 20 + 40 * i;
            string name = Name(b, header, 8);
            switch (name)
            {
                case ".text": case ".text$mn": SectionName(b, header, ".hgtext"); break;
                case ".pdata": SectionName(b, header, ".hgpda$M"); break;
                case ".xdata": SectionName(b, header, ".hgxda$M"); break;
            }
            int raw = (int)U32(b, header + 20), relocations = (int)U32(b, header + 24);
            int relocationCount = U16(b, header + 32);
            for (int j = 0; j < relocationCount; j++)
            {
                int relocation = relocations + 10 * j;
                int offset = (int)U32(b, relocation);
                ushort kind = U16(b, relocation + 8), replacement;
                switch (kind)
                {
                    case 0: replacement = 0; break;
                    case 2: replacement = 6; break;
                    case 3: replacement = 7; break;
                    case 4: case 5: case 6: case 7: case 8: case 9:
                        replacement = 0x14;
                        if (kind != 4)
                            W32(b, raw + offset, unchecked(U32(b, raw + offset) - (uint)(kind - 4)));
                        break;
                    default: throw new InvalidDataException("Native COFF relocation is not implemented: " + kind);
                }
                W16(b, relocation + 8, replacement);
            }
        }
        int strings = symbols + 18 * count, oldSize = (int)U32(b, strings);
        var text = new List<byte>();
        for (int i = strings + 4; i < strings + oldSize; i++) text.Add(b[i]);
        for (int i = 0; i < count;)
        {
            int symbol = symbols + 18 * i;
            string name;
            if (U32(b, symbol) == 0)
            {
                int at = strings + (int)U32(b, symbol + 4), end = at;
                while (b[end] != 0) end++;
                name = Encoding.ASCII.GetString(b, at, end - at);
            }
            else name = Name(b, symbol, 8);
            if (b[symbol + 16] == 2)
            {
                uint offset = (uint)(4 + text.Count);
                text.AddRange(Encoding.ASCII.GetBytes("_" + name));
                text.Add(0);
                W32(b, symbol, 0);
                W32(b, symbol + 4, offset);
            }
            i += 1 + b[symbol + 17];
        }
        byte[] names = text.ToArray();
        using (var stream = new FileStream(output, FileMode.Create, FileAccess.Write))
        {
            stream.Write(b, 0, strings);
            byte[] length = BitConverter.GetBytes((uint)(4 + names.Length));
            stream.Write(length, 0, length.Length);
            stream.Write(names, 0, names.Length);
            stream.Write(b, strings + oldSize, b.Length - strings - oldSize);
        }
    }
}
'@
[WinUcNativeObject]::Pack($InputObject, $OutputObject)
