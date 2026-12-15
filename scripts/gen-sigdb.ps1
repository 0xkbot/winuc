# 签名生成器（docs/trace/signatures.md#签名生成器）：以指定的 libclang 解析 scripts\sigdb.h，
# 输出目标位数的签名表源文件。由 CMake 在 MSVC 构建环境中调用（include 路径取 INCLUDE）。
# 用法：powershell -File scripts/gen-sigdb.ps1 -Arch x64|x86 -Libclang <libclang.dll> -Header <sigdb.h> -Out <sigdb_x64.c>
param(
    [Parameter(Mandatory = $true)][string]$Arch,
    [Parameter(Mandatory = $true)][string]$Libclang,
    [Parameter(Mandatory = $true)][string]$Header,
    [Parameter(Mandatory = $true)][string]$Out
)
$ErrorActionPreference = 'Stop'
# x64 libclang 只能由 64 位进程加载；构建工具（VS BuildTools 的 32 位 cmake / ninja）拉起的是 SysWOW64 的
# 32 位 PowerShell，此时经 Sysnative 改由 64 位 PowerShell 重新执行本脚本。
if (-not [Environment]::Is64BitProcess) {
    & "$env:SystemRoot\Sysnative\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath `
        -Arch $Arch -Libclang $Libclang -Header $Header -Out $Out
    exit $LASTEXITCODE
}

# Windows PowerShell 5.1 的 Add-Type 使用 C# 5 编译器：不使用字符串插值、out var 等新语法。
$source = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;

public static class SigdbGenerator
{
    [StructLayout(LayoutKind.Sequential)] public struct CXCursor { public int kind; public int xdata; public IntPtr d0, d1, d2; }
    [StructLayout(LayoutKind.Sequential)] public struct CXType { public int kind; public IntPtr d0, d1; }
    [StructLayout(LayoutKind.Sequential)] public struct CXString { public IntPtr data; public uint flags; }
    [StructLayout(LayoutKind.Sequential)] public struct CXSourceLocation { public IntPtr p0, p1; public uint data; }
    [StructLayout(LayoutKind.Sequential)] public struct CXSourceRange { public IntPtr p0, p1; public uint start, end; }
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate int ChildVisitor(CXCursor c, CXCursor parent, IntPtr data);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate int FieldVisitor(CXCursor c, IntPtr data);

    const string L = "libclang.dll";
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr LoadLibraryW(string path);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern IntPtr clang_createIndex(int excludePch, int diagnostics);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern IntPtr clang_parseTranslationUnit(IntPtr index, [MarshalAs(UnmanagedType.LPStr)] string file,
        [MarshalAs(UnmanagedType.LPArray, ArraySubType = UnmanagedType.LPStr)] string[] args, int count, IntPtr unsaved, uint unsavedCount, uint options);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_getNumDiagnostics(IntPtr tu);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern IntPtr clang_getDiagnostic(IntPtr tu, uint i);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern int clang_getDiagnosticSeverity(IntPtr d);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_formatDiagnostic(IntPtr d, uint options);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXCursor clang_getTranslationUnitCursor(IntPtr tu);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_visitChildren(CXCursor c, ChildVisitor v, IntPtr data);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern int clang_getCursorKind(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_getCursorSpelling(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getCursorType(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_isCursorDefinition(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_Cursor_isFunctionInlined(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXSourceLocation clang_getCursorLocation(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern void clang_getSpellingLocation(CXSourceLocation l, out IntPtr file, out uint line, out uint column, out uint offset);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern void clang_getExpansionLocation(CXSourceLocation l, out IntPtr file, out uint line, out uint column, out uint offset);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXSourceRange clang_getCursorExtent(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXSourceLocation clang_getRangeEnd(CXSourceRange r);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_getFileName(IntPtr file);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern IntPtr clang_getCString(CXString s);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern void clang_disposeString(CXString s);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getCanonicalType(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_getTypedefName(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_getTypeSpelling(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_Type_getNamedType(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_Type_getModifiedType(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXCursor clang_getTypeDeclaration(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getTypedefDeclUnderlyingType(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getEnumDeclIntegerType(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getPointeeType(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getResultType(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern int clang_getNumArgTypes(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getArgType(CXType t, uint i);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_isFunctionTypeVariadic(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern int clang_getFunctionTypeCallingConv(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getArrayElementType(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern long clang_getArraySize(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getElementType(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern long clang_getNumElements(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern long clang_Type_getSizeOf(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_Type_visitFields(CXType t, FieldVisitor v, IntPtr data);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern long clang_Cursor_getOffsetOfField(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_Cursor_isBitField(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_Cursor_isAnonymousRecordDecl(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern int clang_getFieldDeclBitWidth(CXCursor c);

    // CXTypeKind / CXCursorKind / CXCallingConv 取值（clang-c/Index.h，ABI 稳定）。
    const int T_VOID = 2, T_BOOL = 3, T_CHAR_U = 4, T_UINT128 = 12, T_CHAR_S = 13, T_WCHAR = 15, T_INT128 = 20,
              T_FLOAT = 21, T_DOUBLE = 22, T_LONGDOUBLE = 23, T_POINTER = 101, T_RECORD = 105, T_ENUM = 106,
              T_TYPEDEF = 107, T_FUNCNOPROTO = 110, T_FUNCPROTO = 111, T_CONSTARRAY = 112, T_VECTOR = 113,
              T_INCOMPLETEARRAY = 114, T_ELABORATED = 119, T_ATTRIBUTED = 163;
    const int CURSOR_STRUCT = 2, CURSOR_FUNCTION = 8, CURSOR_PARAMETER = 10;
    const int CC_C = 1, CC_STDCALL = 2, CC_WIN64 = 10;

    class Node { public string kind; public long size; public int element = -1; public long count; public int fields = -1; }
    class Field { public string name; public int type; public long bitOffset, bitSize; }
    class Signature { public string name; public int[] args, extents; public int ret; }

    static List<Node> nodes = new List<Node>();
    static Dictionary<string, int> nodeKeys = new Dictionary<string, int>();
    static List<Field> fields = new List<Field>();
    static Dictionary<string, Signature> signatures = new Dictionary<string, Signature>();
    static Dictionary<IntPtr, string> sources = new Dictionary<IntPtr, string>();
    static long pointerSize;
    static string resourceDir;

    static string Str(CXString s)
    {
        string r = Marshal.PtrToStringAnsi(clang_getCString(s));
        clang_disposeString(s);
        return r ?? "";
    }

    static int Add(string key, Node n)
    {
        int id;
        if (nodeKeys.TryGetValue(key, out id))
            return id;
        id = nodes.Count;
        nodes.Add(n);
        nodeKeys[key] = id;
        return id;
    }

    static int Scalar(string kind, long size) { Node n = new Node(); n.kind = kind; n.size = size; return Add(kind + size, n); }

    // C 模式下 wchar_t 是 unsigned short 的 typedef（规范类型为 UShort）：沿糖衣链按 typedef 名识别宽字符。
    static bool Wide(CXType t)
    {
        CXType cur = t;
        for (;;) {
            if (cur.kind == T_TYPEDEF) {
                if (Str(clang_getTypedefName(cur)) == "wchar_t")
                    return true;
                cur = clang_getTypedefDeclUnderlyingType(clang_getTypeDeclaration(cur));
            } else if (cur.kind == T_ELABORATED) {
                cur = clang_Type_getNamedType(cur);
            } else if (cur.kind == T_ATTRIBUTED) {
                cur = clang_Type_getModifiedType(cur);
            } else {
                return clang_getCanonicalType(cur).kind == T_WCHAR;
            }
        }
    }

    // 去掉 typedef / elaborated / attributed 糖衣，途中按 typedef 名识别句柄与状态值。
    static int Classify(CXType t)
    {
        CXType cur = t;
        for (;;) {
            if (cur.kind == T_TYPEDEF) {
                string name = Str(clang_getTypedefName(cur));
                if (name == "NTSTATUS" || name == "HRESULT")
                    return Scalar("API_VALUE_STATUS", 4);
                if (name == "HANDLE")
                    return Scalar("API_VALUE_UNSIGNED", pointerSize);
                if (name == "HFILE")
                    return Scalar("API_VALUE_UNSIGNED", clang_Type_getSizeOf(cur));
                cur = clang_getTypedefDeclUnderlyingType(clang_getTypeDeclaration(cur));
            } else if (cur.kind == T_ELABORATED) {
                cur = clang_Type_getNamedType(cur);
            } else if (cur.kind == T_ATTRIBUTED) {
                cur = clang_Type_getModifiedType(cur);
            } else {
                break;
            }
        }
        CXType c = clang_getCanonicalType(cur);
        long size = clang_Type_getSizeOf(c);
        switch (c.kind) {
        case T_POINTER: {
            CXType pointee = cur.kind == T_POINTER ? clang_getPointeeType(cur) : clang_getPointeeType(c);
            CXType pc = clang_getCanonicalType(pointee);
            if (pc.kind == T_FUNCPROTO || pc.kind == T_FUNCNOPROTO)
                return Scalar("API_VALUE_FUNCTION_POINTER", pointerSize);
            if (pc.kind == T_CHAR_S || pc.kind == T_CHAR_U)
                return Scalar("API_VALUE_ANSI", pointerSize);
            if (Wide(pointee))
                return Scalar("API_VALUE_UTF16", pointerSize);
            if (pc.kind == T_RECORD && Str(clang_getTypeSpelling(pc)).EndsWith("__"))
                return Scalar("API_VALUE_UNSIGNED", pointerSize); // DECLARE_HANDLE
            int element;
            if (pc.kind == T_VOID || clang_Type_getSizeOf(pc) < 0)
                element = Scalar("API_VALUE_UNKNOWN", 0);
            else
                element = Classify(pointee);
            Node n = new Node(); n.kind = "API_VALUE_POINTER"; n.size = pointerSize; n.element = element;
            return Add("P:" + element, n);
        }
        case T_RECORD: {
            if (size < 0)
                return Scalar("API_VALUE_UNKNOWN", 0);
            string spelling = Str(clang_getTypeSpelling(c));
            string kind = spelling == "struct _UNICODE_STRING" ? "API_VALUE_UNICODE_STRING"
                        : spelling == "struct _STRING" ? "API_VALUE_ANSI_STRING" : "API_VALUE_RECORD";
            string key = "R:" + spelling;
            int id;
            if (nodeKeys.TryGetValue(key, out id))
                return id;
            Node n = new Node(); n.kind = kind; n.size = size;
            id = Add(key, n); // 先登记，自引用成员经节点下标成环
            List<Field> local = new List<Field>();
            FieldVisitor visitor = delegate(CXCursor f, IntPtr data) {
                Field field = new Field();
                // C11 匿名结构 / 联合成员没有成员名，运行时直接展开其子成员；libclang 为其拼写合成名，不能按空串判断。
                CXType ft = clang_getCursorType(f);
                bool anonymous = clang_Cursor_isAnonymousRecordDecl(clang_getTypeDeclaration(clang_getCanonicalType(ft))) != 0;
                field.name = anonymous ? null : Str(clang_getCursorSpelling(f));
                field.type = Classify(clang_getCursorType(f));
                field.bitOffset = clang_Cursor_getOffsetOfField(f);
                field.bitSize = clang_Cursor_isBitField(f) != 0 ? clang_getFieldDeclBitWidth(f) : nodes[field.type].size * 8;
                local.Add(field);
                return 1; // CXVisit_Continue
            };
            clang_Type_visitFields(c, visitor, IntPtr.Zero);
            GC.KeepAlive(visitor);
            n.fields = fields.Count;
            n.count = local.Count;
            fields.AddRange(local);
            return id;
        }
        case T_ENUM:
            return Classify(clang_getEnumDeclIntegerType(clang_getTypeDeclaration(c)));
        case T_CONSTARRAY:
        case T_INCOMPLETEARRAY:
        case T_VECTOR: {
            CXType e = c.kind == T_VECTOR ? clang_getElementType(cur) : clang_getArrayElementType(cur);
            long count = c.kind == T_VECTOR ? clang_getNumElements(c) : c.kind == T_CONSTARRAY ? clang_getArraySize(c) : 0;
            CXType ec = clang_getCanonicalType(e);
            int element = ec.kind == T_CHAR_S || ec.kind == T_CHAR_U ? Scalar("API_VALUE_ANSI", 1)
                        : Wide(e) ? Scalar("API_VALUE_UTF16", 2) : Classify(e);
            Node n = new Node(); n.kind = "API_VALUE_ARRAY"; n.size = size < 0 ? 0 : size; n.element = element; n.count = count;
            return Add("[" + count + "]:" + element, n);
        }
        case T_FLOAT: case T_DOUBLE: case T_LONGDOUBLE:
            return Scalar("API_VALUE_FLOAT", size);
        default:
            if (c.kind == T_BOOL || (c.kind >= T_CHAR_U && c.kind <= T_UINT128) || c.kind == T_WCHAR)
                return Scalar("API_VALUE_UNSIGNED", size);
            if (c.kind >= T_CHAR_S && c.kind <= T_INT128)
                return Scalar("API_VALUE_SIGNED", size);
            return Scalar("API_VALUE_UNKNOWN", size < 0 ? 0 : size);
        }
    }

    // 按值聚合与向量不能按根类别从寄存器 / 栈槽取值；聚合返回带隐藏返回参数。
    static bool Aggregate(CXType t)
    {
        int k = clang_getCanonicalType(t).kind;
        return k == T_RECORD || k == T_VECTOR || k == T_CONSTARRAY;
    }

    // The preprocessed type omits SAL. Only direct, unconditional annotations on
    // a parameter clause control logging. Count references must name another parameter.
    static string ParameterPrefix(CXSourceLocation start, CXSourceLocation end)
    {
        IntPtr firstFile, lastFile; uint line, column, first, last;
        clang_getExpansionLocation(start, out firstFile, out line, out column, out first);
        clang_getExpansionLocation(end, out lastFile, out line, out column, out last);
        if (firstFile == IntPtr.Zero || firstFile != lastFile || first >= last)
            return "";
        string source;
        if (!sources.TryGetValue(firstFile, out source)) {
            source = Encoding.ASCII.GetString(File.ReadAllBytes(Str(clang_getFileName(firstFile))));
            sources.Add(firstFile, source);
        }
        return Regex.Replace(source.Substring((int)first, (int)(last - first)), @"/\*[\s\S]*?\*/|//[^\r\n]*", "");
    }

    static void ParameterAnnotations(CXCursor declaration, Signature signature)
    {
        List<CXCursor> parameters = new List<CXCursor>();
        ChildVisitor visitor = delegate(CXCursor child, CXCursor parent, IntPtr data) {
            if (child.kind == CURSOR_PARAMETER)
                parameters.Add(child);
            return 1;
        };
        clang_visitChildren(declaration, visitor, IntPtr.Zero);
        GC.KeepAlive(visitor);
        if (parameters.Count != signature.args.Length)
            return;

        string[] names = new string[parameters.Count];
        for (int i = 0; i < names.Length; i++)
            names[i] = Str(clang_getCursorSpelling(parameters[i]));
        CXSourceLocation start = clang_getCursorLocation(declaration);
        for (int i = 0; i < parameters.Count; i++) {
            CXCursor parameter = parameters[i];
            string prefix = ParameterPrefix(start, clang_getCursorLocation(parameter));
            start = clang_getRangeEnd(clang_getCursorExtent(parameter));
            int kind = clang_getCanonicalType(clang_getCursorType(parameter)).kind;
            if (kind != T_POINTER)
                continue;
            int count = 0;
            foreach (Match token in Regex.Matches(prefix,
                     @"\b(_[A-Za-z0-9_]+)\b(?:\s*\(((?:[^()]|\([^()]*\))*)\))?")) {
                string annotation = token.Groups[1].Value;
                if (annotation.StartsWith("_Out_", StringComparison.Ordinal) ||
                    annotation.StartsWith("_Outptr_", StringComparison.Ordinal) ||
                    annotation.StartsWith("_Deref_out_", StringComparison.Ordinal)) {
                    signature.args[i] = OpaquePointer();
                    count = 0;
                    break;
                }
                if ((annotation.StartsWith("_In_reads_", StringComparison.Ordinal) ||
                     annotation.StartsWith("_Inout_updates_", StringComparison.Ordinal)) &&
                    (nodes[signature.args[i]].kind == "API_VALUE_ANSI" ||
                     nodes[signature.args[i]].kind == "API_VALUE_UTF16")) {
                    int index = Array.IndexOf(names, token.Groups[2].Value.Trim());
                    if (index < 0)
                        continue;
                    Node length = nodes[signature.args[index]];
                    if (length.kind != "API_VALUE_SIGNED" && length.kind != "API_VALUE_UNSIGNED")
                        continue;
                    count = annotation.IndexOf("_bytes_", StringComparison.Ordinal) >= 0 ? -(index + 1) : index + 1;
                }
            }
            if (count != 0) {
                if (signature.extents == null)
                    signature.extents = new int[parameters.Count];
                signature.extents[i] = count;
            }
        }
    }

    static int OpaquePointer()
    {
        Node identity = new Node();
        identity.kind = "API_VALUE_POINTER";
        identity.size = pointerSize;
        identity.element = Scalar("API_VALUE_UNKNOWN", 0);
        return Add("opaque pointer", identity);
    }

    static void Function(CXCursor cursor)
    {
        if (clang_isCursorDefinition(cursor) != 0 || clang_Cursor_isFunctionInlined(cursor) != 0)
            return;
        IntPtr file; uint line, column, offset;
        clang_getSpellingLocation(clang_getCursorLocation(cursor), out file, out line, out column, out offset);
        if (file == IntPtr.Zero)
            return; // builtin
        string path = Str(clang_getFileName(file)).Replace('/', '\\');
        if (path.StartsWith(resourceDir, StringComparison.OrdinalIgnoreCase))
            return; // clang 自带头文件（intrinsic 等）
        string name = Str(clang_getCursorSpelling(cursor));
        SignatureOf(name, clang_getCursorType(cursor), false, cursor);
    }

    static void SignatureOf(string name, CXType t, bool objectMethod, CXCursor declaration)
    {
        if (signatures.ContainsKey(name))
            return;
        while (t.kind == T_ATTRIBUTED)
            t = clang_Type_getModifiedType(t);
        if (t.kind != T_FUNCPROTO || clang_isFunctionTypeVariadic(t) != 0)
            return;
        int cc = clang_getFunctionTypeCallingConv(t);
        bool supported = pointerSize == 8 ? (cc == CC_C || cc == CC_STDCALL || cc == CC_WIN64) : (cc == CC_C || cc == CC_STDCALL);
        if (!supported)
            return;
        CXType result = clang_getResultType(t);
        if (Aggregate(result))
            return;
        int count = clang_getNumArgTypes(t);
        for (uint i = 0; i < count; i++)
            if (Aggregate(clang_getArgType(t, i)))
                return;
        Signature s = new Signature();
        s.name = name;
        s.args = new int[count];
        for (uint i = 0; i < count; i++) {
            if (objectMethod && i == 0) {
                s.args[i] = OpaquePointer();
            } else {
                s.args[i] = Classify(clang_getArgType(t, i));
            }
        }
        ParameterAnnotations(declaration, s);
        s.ret = clang_getCanonicalType(result).kind == T_VOID ? -1 : Classify(result);
        signatures[name] = s;
    }

    static void Interface(CXCursor cursor)
    {
        string record = Str(clang_getCursorSpelling(cursor));
        if (!record.EndsWith("Vtbl", StringComparison.Ordinal))
            return;
        string name = record.Substring(0, record.Length - 4);
        FieldVisitor visitor = delegate(CXCursor field, IntPtr data) {
            CXType t = clang_getCursorType(field);
            while (t.kind == T_ATTRIBUTED)
                t = clang_Type_getModifiedType(t);
            if (t.kind == T_POINTER)
                SignatureOf(name + "::" + Str(clang_getCursorSpelling(field)), clang_getPointeeType(t), true, field);
            return 1;
        };
        clang_Type_visitFields(clang_getCursorType(cursor), visitor, IntPtr.Zero);
        GC.KeepAlive(visitor);
    }

    public static int Run(string libclang, string header, string output, string target, long pointer, string[] includes)
    {
        if (LoadLibraryW(libclang) == IntPtr.Zero)
            throw new Exception("LoadLibraryW " + libclang + " failed: " + Marshal.GetLastWin32Error());
        pointerSize = pointer;
        resourceDir = Path.GetFullPath(Path.Combine(Path.GetDirectoryName(libclang), "..", "lib", "clang")) + "\\";
        List<string> args = new List<string>();
        args.Add("-x"); args.Add("c"); args.Add("--target=" + target);
        args.Add("-fms-extensions"); args.Add("-fms-compatibility");
        foreach (string inc in includes) { args.Add("-isystem"); args.Add(inc); }
        IntPtr index = clang_createIndex(0, 0);
        IntPtr tu = clang_parseTranslationUnit(index, header, args.ToArray(), args.Count, IntPtr.Zero, 0, 0x40 /* SkipFunctionBodies */);
        if (tu == IntPtr.Zero)
            throw new Exception("clang_parseTranslationUnit failed");
        uint diagnostics = clang_getNumDiagnostics(tu);
        int errors = 0;
        for (uint i = 0; i < diagnostics; i++) {
            IntPtr d = clang_getDiagnostic(tu, i);
            if (clang_getDiagnosticSeverity(d) >= 3) {
                Console.Error.WriteLine(Str(clang_formatDiagnostic(d, 0x3)));
                errors++;
            }
        }
        if (errors != 0)
            return 1;
        ChildVisitor visitor = delegate(CXCursor c, CXCursor parent, IntPtr data) {
            if (clang_getCursorKind(c) == CURSOR_FUNCTION)
                Function(c);
            else if (clang_getCursorKind(c) == CURSOR_STRUCT)
                Interface(c);
            return 1; // CXChildVisit_Continue
        };
        clang_visitChildren(clang_getTranslationUnitCursor(tu), visitor, IntPtr.Zero);
        GC.KeepAlive(visitor);
        Emit(output, target);
        Console.WriteLine("sigdb " + target + ": " + signatures.Count + " signatures, " + nodes.Count + " types, " + fields.Count + " fields");
        return 0;
    }

    static string Type(int id) { return "&sigdb_types[" + id + "]"; }

    static void Emit(string output, string target)
    {
        string prefix = pointerSize == 8 ? "sigdb_x64" : "sigdb_x86";
        List<string> names = new List<string>(signatures.Keys);
        names.Sort(string.CompareOrdinal);
        StringBuilder b = new StringBuilder();
        b.Append("/* 生成文件：scripts/gen-sigdb.ps1（" + target + "），不入库。契约见 docs/trace/signatures.md#签名生成器。 */\n");
        b.Append("#include \"backend/trace/trace.h\"\n\n");
        b.Append("static const api_value_field_t sigdb_fields[" + Math.Max(fields.Count, 1) + "];\n");
        b.Append("static const api_value_type_t sigdb_types[" + nodes.Count + "] = {\n");
        foreach (Node n in nodes)
            b.Append("    {" + n.kind + ", " + n.size + ", " + (n.element < 0 ? "NULL" : Type(n.element)) + ", " + n.count + ", " +
                     (n.fields < 0 ? "NULL" : "&sigdb_fields[" + n.fields + "]") + "},\n");
        b.Append("};\n");
        b.Append("static const api_value_field_t sigdb_fields[" + Math.Max(fields.Count, 1) + "] = {\n");
        foreach (Field f in fields)
            b.Append("    {" + (f.name == null ? "NULL" : "\"" + f.name + "\"") + ", " + Type(f.type) + ", " + f.bitOffset + ", " + f.bitSize + "},\n");
        b.Append("};\n");
        List<int> args = new List<int>();
        List<int> starts = new List<int>();
        foreach (string name in names) {
            starts.Add(args.Count);
            args.AddRange(signatures[name].args);
        }
        b.Append("static const api_value_type_t *const sigdb_args[" + Math.Max(args.Count, 1) + "] = {\n");
        foreach (int a in args)
            b.Append("    " + Type(a) + ",\n");
        b.Append("};\n");
        List<int> extents = new List<int>();
        Dictionary<string, int> extentStarts = new Dictionary<string, int>();
        foreach (string name in names) {
            if (signatures[name].extents == null)
                continue;
            extentStarts.Add(name, extents.Count);
            extents.AddRange(signatures[name].extents);
        }
        if (extents.Count != 0) {
            b.Append("static const int sigdb_text_extents[] = {\n");
            foreach (int extent in extents)
                b.Append("    " + extent + ",\n");
            b.Append("};\n");
        }
        b.Append("const api_signature_t " + prefix + "_table[" + names.Count + "] = {\n");
        for (int i = 0; i < names.Count; i++) {
            Signature s = signatures[names[i]];
            int extentStart;
            string extentTable = extentStarts.TryGetValue(s.name, out extentStart) ? "&sigdb_text_extents[" + extentStart + "]" : "NULL";
            b.Append("    {\"" + s.name + "\", " + s.args.Length + ", " + (s.args.Length == 0 ? "NULL" : "&sigdb_args[" + starts[i] + "]") + ", " +
                     (s.ret < 0 ? "NULL" : Type(s.ret)) + ", " + extentTable + "},\n");
        }
        b.Append("};\n");
        b.Append("const size_t " + prefix + "_count = " + names.Count + ";\n");
        File.WriteAllText(output, b.ToString(), new UTF8Encoding(false));
    }
}
'@
Add-Type -TypeDefinition $source -Language CSharp
$target = @{ x64 = 'x86_64-pc-windows-msvc'; x86 = 'i686-pc-windows-msvc' }[$Arch]
$pointer = @{ x64 = 8; x86 = 4 }[$Arch]
$includes = @($env:INCLUDE -split ';' | Where-Object { $_ -ne '' })
exit [SigdbGenerator]::Run((Resolve-Path $Libclang).Path, (Resolve-Path $Header).Path, $Out, $target, $pointer, $includes)
