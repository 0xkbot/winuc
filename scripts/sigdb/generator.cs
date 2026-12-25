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
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_getCursorUSR(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_Cursor_getMangling(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_getCursorLinkage(CXCursor c);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_isPODType(CXType t);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern void clang_disposeTranslationUnit(IntPtr tu);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern void clang_disposeIndex(IntPtr index);
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern void clang_disposeDiagnostic(IntPtr diagnostic);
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
              T_FLOAT = 21, T_DOUBLE = 22, T_LONGDOUBLE = 23, T_POINTER = 101, T_LVALUEREF = 103, T_RVALUEREF = 104, T_RECORD = 105, T_ENUM = 106,
              T_TYPEDEF = 107, T_FUNCNOPROTO = 110, T_FUNCPROTO = 111, T_CONSTARRAY = 112, T_VECTOR = 113,
              T_INCOMPLETEARRAY = 114, T_ELABORATED = 119, T_ATTRIBUTED = 163;
    const int CURSOR_STRUCT = 2, CURSOR_UNION = 3, CURSOR_FUNCTION = 8, CURSOR_PARAMETER = 10;
    const int CC_C = 1, CC_STDCALL = 2, CC_FASTCALL = 3, CC_THISCALL = 4, CC_WIN64 = 10, CC_VECTORCALL = 12;

    class Node { public string kind; public long size; public int element = -1; public long count; public int fields = -1; }
    class Field { public string name; public int type; public long bitOffset, bitSize; }
    class Signature { public int[] args, extents; public int ret; public int[] locations; public int resultLocation; }

    static List<Node> nodes = new List<Node>();
    static Dictionary<string, int> nodeKeys = new Dictionary<string, int>();
    static List<Field> fields = new List<Field>();
    static Dictionary<string, Signature> signatures = new Dictionary<string, Signature>();
    static Dictionary<IntPtr, string> sources = new Dictionary<IntPtr, string>();
    static long pointerSize;
    static string resourceDir, parseKey;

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
        while (true) {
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
        while (true) {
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
        case T_POINTER: case T_LVALUEREF: case T_RVALUEREF: {
            CXType pointee = (cur.kind == T_POINTER || cur.kind == T_LVALUEREF || cur.kind == T_RVALUEREF) ? clang_getPointeeType(cur) : clang_getPointeeType(c);
            CXType pc = clang_getCanonicalType(pointee);
            if (pc.kind == T_FUNCPROTO || pc.kind == T_FUNCNOPROTO)
                return Scalar("API_VALUE_FUNCTION_POINTER", pointerSize);
            if (pc.kind == T_CHAR_S || pc.kind == T_CHAR_U)
                return Scalar("API_VALUE_ANSI", pointerSize);
            if (Wide(pointee))
                return Scalar("API_VALUE_UTF16", pointerSize);
            if (pc.kind == T_RECORD) {
                string record = Str(clang_getCursorSpelling(clang_getTypeDeclaration(pc)));
                switch (record) {
                case "sockaddr":
                    return Scalar("API_VALUE_SOCKADDR_POINTER", pointerSize);
                case "_iobuf":
                case "__crt_locale_pointers":
                case "localeinfo_struct":
                case "_Mbstatet":
                    return OpaquePointer();
                }
                if (record.EndsWith("__", StringComparison.Ordinal))
                    return Scalar("API_VALUE_UNSIGNED", pointerSize); // DECLARE_HANDLE
            }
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
            string kind = clang_getCursorKind(clang_getTypeDeclaration(c)) == CURSOR_UNION ? "API_VALUE_UNION"
                        : spelling == "struct _UNICODE_STRING" ? "API_VALUE_UNICODE_STRING"
                        : spelling == "struct _STRING" ? "API_VALUE_ANSI_STRING"
                        : spelling == "struct hostent" ? "API_VALUE_HOSTENT" : "API_VALUE_RECORD";
            string key = "R:" + parseKey + ":" + Str(clang_getCursorUSR(clang_getTypeDeclaration(c)));
            int id;
            if (nodeKeys.TryGetValue(key, out id))
                return id;
            Node n = new Node(); n.kind = kind; n.size = size;
            id = Add(key, n); // 先登记，自引用成员经节点下标成环
            if (kind == "API_VALUE_UNION" || kind == "API_VALUE_HOSTENT") return id;
            List<Field> local = new List<Field>();
            FieldVisitor visitor = delegate(CXCursor f, IntPtr data) {
                Field field = new Field();
                // C11 匿名结构 / 联合成员没有成员名，运行时直接展开其子成员；libclang 为其拼写合成名，不能按空串判断。
                CXType ft = clang_getCursorType(f);
                bool anonymous = clang_Cursor_isAnonymousRecordDecl(clang_getTypeDeclaration(clang_getCanonicalType(ft))) != 0;
                field.name = anonymous ? null : Str(clang_getCursorSpelling(f));
                field.type = spelling == "struct _WSABUF" && field.name == "buf" ? OpaquePointer() : Classify(ft);
                field.bitOffset = clang_Cursor_getOffsetOfField(f);
                field.bitSize = clang_Cursor_isBitField(f) != 0 ? clang_getFieldDeclBitWidth(f) : nodes[field.type].size * 8;
                if (field.bitSize != 0) local.Add(field);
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
        string function = Str(clang_getCursorSpelling(declaration));
        CXSourceLocation start = clang_getCursorLocation(declaration);
        for (int i = 0; i < parameters.Count; i++) {
            CXCursor parameter = parameters[i];
            string prefix = ParameterPrefix(start, clang_getCursorLocation(parameter));
            start = clang_getRangeEnd(clang_getCursorExtent(parameter));
            int kind = clang_getCanonicalType(clang_getCursorType(parameter)).kind;
            if (kind != T_POINTER && kind != T_LVALUEREF && kind != T_RVALUEREF)
                continue;
            if (nodes[signature.args[i]].kind == "API_VALUE_ANSI" &&
                (((function == "send" || function == "sendto") && names[i] == "buf") ||
                 (function == "setsockopt" && names[i] == "optval") ||
                 (function == "gethostbyaddr" && names[i] == "addr")))
                signature.args[i] = Scalar("API_VALUE_BYTES_POINTER", pointerSize);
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
                bool reads = annotation.StartsWith("_In_reads_", StringComparison.Ordinal);
                bool bytes = annotation.IndexOf("_bytes_", StringComparison.Ordinal) >= 0;
                string kindName = nodes[signature.args[i]].kind;
                bool text = kindName == "API_VALUE_ANSI" || kindName == "API_VALUE_UTF16";
                if ((reads && bytes && (kindName == "API_VALUE_SOCKADDR_POINTER" || kindName == "API_VALUE_BYTES_POINTER")) ||
                    (text && (reads || annotation.StartsWith("_Inout_updates_", StringComparison.Ordinal)))) {
                    int index = Array.IndexOf(names, token.Groups[2].Value.Trim());
                    if (index < 0)
                        continue;
                    Node length = nodes[signature.args[index]];
                    if (length.kind != "API_VALUE_SIGNED" && length.kind != "API_VALUE_UNSIGNED")
                        continue;
                    count = bytes ? -(index + 1) : index + 1;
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

    static bool IncludeName(string key, bool wow64NT)
    {
        return !wow64NT || key.StartsWith("Nt", StringComparison.Ordinal)
            || key.StartsWith("Zw", StringComparison.Ordinal);
    }

    static void Function(CXCursor cursor, bool wow64NT)
    {
        if (clang_isCursorDefinition(cursor) != 0 || clang_Cursor_isFunctionInlined(cursor) != 0 || clang_getCursorLinkage(cursor) != 4)
            return;
        IntPtr file; uint line, column, offset;
        clang_getSpellingLocation(clang_getCursorLocation(cursor), out file, out line, out column, out offset);
        if (file == IntPtr.Zero)
            return; // builtin
        string path = Str(clang_getFileName(file)).Replace('/', '\\');
        if (path.StartsWith(resourceDir, StringComparison.OrdinalIgnoreCase))
            return; // clang 自带头文件（intrinsic 等）
        string name = Str(clang_getCursorSpelling(cursor));
        string mangled = Str(clang_Cursor_getMangling(cursor));
        // Both fixed targets use MSVC linkage: C++ identities start with '?'.
        // Bare C export names remain available alongside their own decoration.
        bool cpp = mangled.StartsWith("?", StringComparison.Ordinal);
        string key = cpp ? mangled : name;
        if (signatures.ContainsKey(key))
            return;
        // 先按查询键筛选，以免未收录声明的类型和位置进入输出图。
        bool primary = IncludeName(key, wow64NT);
        bool alias = !cpp && mangled != "" && mangled != key &&
            IncludeName(mangled, wow64NT) && !signatures.ContainsKey(mangled);
        if (!primary && !alias)
            return;
        Signature signature = BuildSignature(clang_getCursorType(cursor), false, cursor);
        if (signature == null)
            return;
        if (primary)
            signatures.Add(key, signature);
        if (alias)
            signatures.Add(mangled, signature);
    }

    static Signature BuildSignature(CXType t, bool objectMethod, CXCursor declaration)
    {
        while (t.kind == T_ATTRIBUTED)
            t = clang_Type_getModifiedType(t);
        if (t.kind != T_FUNCPROTO || clang_isFunctionTypeVariadic(t) != 0)
            return null;
        CXType result = clang_getResultType(t);
        int count = clang_getNumArgTypes(t);
        if (objectMethod) {
            if (Aggregate(result)) return null;
            for (uint i = 0; i < count; i++) if (Aggregate(clang_getArgType(t, i))) return null;
        }
        Signature s = new Signature();
        if (!Plan(t, s)) return null;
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
        return s;
    }

    static void Interface(CXCursor cursor, bool wow64NT)
    {
        string record = Str(clang_getCursorSpelling(cursor));
        if (!record.EndsWith("Vtbl", StringComparison.Ordinal))
            return;
        string name = record.Substring(0, record.Length - 4);
        FieldVisitor visitor = delegate(CXCursor field, IntPtr data) {
            CXType t = clang_getCursorType(field);
            while (t.kind == T_ATTRIBUTED)
                t = clang_Type_getModifiedType(t);
            string key = name + "::" + Str(clang_getCursorSpelling(field));
            if (t.kind == T_POINTER && IncludeName(key, wow64NT) && !signatures.ContainsKey(key)) {
                Signature signature = BuildSignature(clang_getPointeeType(t), true, field);
                if (signature != null)
                    signatures.Add(key, signature);
            }
            return 1;
        };
        clang_Type_visitFields(clang_getCursorType(cursor), visitor, IntPtr.Zero);
        GC.KeepAlive(visitor);
    }

    class AbiPiece {
        public string space;
        public int index;
        public long source, value, size;
    }
    class AbiLocation {
        public bool indirect;
        public List<AbiPiece> pieces = new List<AbiPiece>();
    }
    class Homogeneous { public CXType type; public long offset; }
    static List<AbiLocation> locations = new List<AbiLocation>();
    static Dictionary<string, int> locationKeys = new Dictionary<string, int>();

    static bool Floating(CXType t) { return t.kind == T_FLOAT || t.kind == T_DOUBLE || t.kind == T_LONGDOUBLE; }
    static bool RegisterSize(long size) { return size == 1 || size == 2 || size == 4 || size == 8; }
    static bool Record(CXType t) { return t.kind == T_RECORD || t.kind == T_CONSTARRAY; }
    static bool AbiType(CXType t, bool result)
    {
        if (t.kind == T_VOID)
            return result;
        long size = clang_Type_getSizeOf(t);
        if (t.kind == T_VECTOR)
            return size == 8 || size == 16 || size == 32;
        if (Record(t))
            return size > 0 && (result || clang_isPODType(t) != 0);
        return size > 0 && size <= 8 &&
            (t.kind >= T_BOOL && t.kind <= T_LONGDOUBLE || t.kind == T_ENUM ||
             t.kind == T_POINTER || t.kind == T_LVALUEREF || t.kind == T_RVALUEREF);
    }

    static void HomogeneousFields(CXType t, long offset, List<Homogeneous> result)
    {
        t = clang_getCanonicalType(t);
        if (t.kind == T_RECORD && clang_getTypeDeclaration(t).kind != 3) {
            FieldVisitor visitor = delegate(CXCursor field, IntPtr data) {
                if (clang_Cursor_isBitField(field) != 0) {
                    Homogeneous invalid = new Homogeneous(); invalid.type = t; result.Add(invalid);
                } else {
                    HomogeneousFields(clang_getCursorType(field), offset + clang_Cursor_getOffsetOfField(field) / 8, result);
                }
                return 1;
            };
            clang_Type_visitFields(t, visitor, IntPtr.Zero);
            GC.KeepAlive(visitor);
        } else if (t.kind == T_CONSTARRAY) {
            CXType element = clang_getArrayElementType(t);
            long count = clang_getArraySize(t), size = clang_Type_getSizeOf(element);
            if (count > 4) {
                Homogeneous invalid = new Homogeneous(); invalid.type = t; result.Add(invalid);
            } else {
                for (long i = 0; i < count; i++) HomogeneousFields(element, offset + i * size, result);
            }
        } else {
            Homogeneous leaf = new Homogeneous(); leaf.type = t; leaf.offset = offset; result.Add(leaf);
        }
    }

    static List<Homogeneous> HomogeneousAggregate(CXType t)
    {
        if (t.kind != T_RECORD || clang_isPODType(t) == 0)
            return null;
        List<Homogeneous> leaves = new List<Homogeneous>();
        HomogeneousFields(t, 0, leaves);
        if (leaves.Count == 0 || leaves.Count > 4)
            return null;
        CXType first = leaves[0].type;
        if (!Floating(first) && first.kind != T_VECTOR)
            return null;
        long size = clang_Type_getSizeOf(first);
        string identity = Str(clang_getTypeSpelling(first));
        for (int i = 0; i < leaves.Count; i++)
            if (Str(clang_getTypeSpelling(leaves[i].type)) != identity || leaves[i].offset != i * size)
                return null;
        return clang_Type_getSizeOf(t) == leaves.Count * size && size <= 32 ? leaves : null;
    }

    static AbiPiece Piece(string space, int index, long source, long value, long size)
    {
        AbiPiece p = new AbiPiece(); p.space = space; p.index = index;
        p.source = source; p.value = value; p.size = size; return p;
    }
    static AbiLocation Direct(string space, int index, long offset, long size)
    {
        AbiLocation l = new AbiLocation(); l.pieces.Add(Piece(space, index, offset, 0, size)); return l;
    }
    static int Location(AbiLocation location)
    {
        StringBuilder key = new StringBuilder(location.indirect ? "I" : "D");
        foreach (AbiPiece p in location.pieces)
            key.Append("/" + p.space + ":" + p.index + ":" + p.source + ":" + p.value + ":" + p.size);
        int id;
        if (locationKeys.TryGetValue(key.ToString(), out id)) return id;
        id = locations.Count; locations.Add(location); locationKeys.Add(key.ToString(), id); return id;
    }

    static bool Plan(CXType function, Signature signature)
    {
        int cc = clang_getFunctionTypeCallingConv(function);
        bool vector = cc == CC_VECTORCALL;
        bool fast = cc == CC_FASTCALL || vector;
        bool supported = pointerSize == 8 ? cc == CC_C || cc == CC_STDCALL || cc == CC_WIN64 || vector :
            cc == CC_C || cc == CC_STDCALL || cc == CC_FASTCALL || cc == CC_THISCALL || vector;
        if (!supported) return false;
        CXType result = clang_getCanonicalType(clang_getResultType(function));
        if (!AbiType(result, true)) return false;
        int count = clang_getNumArgTypes(function);
        CXType[] types = new CXType[count];
        AbiLocation[] args = new AbiLocation[count];
        List<Homogeneous>[] aggregates = new List<Homogeneous>[count];
        for (uint i = 0; i < count; i++) {
            types[i] = clang_getCanonicalType(clang_getArgType(function, i));
            if (!AbiType(types[i], false)) return false;
            aggregates[i] = vector ? HomogeneousAggregate(types[i]) : null;
        }
        List<Homogeneous> returnAggregate = vector ? HomogeneousAggregate(result) : null;
        long resultSize = clang_Type_getSizeOf(result);
        bool hidden = Record(result) && returnAggregate == null &&
            (!RegisterSize(resultSize) || clang_isPODType(result) == 0);
        bool hiddenRegister = hidden && (pointerSize == 8 || fast);
        int ordinalBase = hidden ? 1 : 0;
        long stack = hidden && !hiddenRegister ? pointerSize : 0;
        int integers = hiddenRegister && pointerSize == 4 ? 1 : 0;
        bool[] vectors = new bool[6];
        int nextVector = 0;
        // Primitive vector arguments reserve their positions before HVA allocation.
        for (int i = 0; i < count; i++) {
            CXType type = types[i];
            bool vectorArgument = vector && (Floating(type) || type.kind == T_VECTOR);
            bool legacyVector = !vector && pointerSize == 4 && type.kind == T_VECTOR;
            if (!vectorArgument && !legacyVector) continue;
            int slot = pointerSize == 8 ? i + ordinalBase : nextVector++;
            if (slot < (vector ? 6 : 3)) {
                args[i] = Direct("API_ABI_VECTOR", slot, 0, clang_Type_getSizeOf(type));
                vectors[slot] = true;
            }
        }
        for (int i = 0; i < count; i++) {
            List<Homogeneous> hva = aggregates[i];
            if (hva == null) continue;
            List<int> available = new List<int>();
            for (int slot = 0; slot < vectors.Length; slot++) if (!vectors[slot]) available.Add(slot);
            if (available.Count < hva.Count) continue;
            AbiLocation location = new AbiLocation();
            for (int j = 0; j < hva.Count; j++) {
                int slot = available[j]; vectors[slot] = true;
                location.pieces.Add(Piece("API_ABI_VECTOR", slot, 0, hva[j].offset, clang_Type_getSizeOf(hva[j].type)));
            }
            args[i] = location;
        }
        // Allocate every remaining argument in declaration order, including spilled references.
        for (int i = 0; i < count; i++) {
            if (args[i] != null) continue;
            CXType type = types[i]; long size = clang_Type_getSizeOf(type);
            if (pointerSize == 8) {
                int ordinal = ordinalBase + i;
                bool indirect = type.kind == T_VECTOR || Record(type) && !RegisterSize(size);
                args[i] = ordinal < 4 ? Direct("API_ABI_GPR", new int[] {1, 2, 8, 9}[ordinal], 0, indirect ? pointerSize : size) :
                    Direct("API_ABI_STACK", 0, (ordinal - 4) * 8L, indirect ? pointerSize : size);
                if (Floating(type) && ordinal < 4 && !vector)
                    args[i] = Direct("API_ABI_VECTOR", ordinal, 0, size);
                args[i].indirect = indirect;
            } else {
                bool indirect = type.kind == T_VECTOR || aggregates[i] != null;
                bool integer = indirect || !Record(type) && !Floating(type) && size <= 4;
                if (cc == CC_THISCALL && i == 0) {
                    args[i] = Direct("API_ABI_GPR", 1, 0, size);
                } else if (fast && integer && integers < 2) {
                    args[i] = Direct("API_ABI_GPR", integers++ == 0 ? 1 : 2, 0, indirect ? pointerSize : size);
                } else {
                    args[i] = Direct("API_ABI_STACK", 0, stack, indirect ? pointerSize : size);
                    stack += indirect ? pointerSize : (size + 3) & ~3L;
                }
                args[i].indirect = indirect;
            }
        }
        signature.locations = new int[count];
        for (int i = 0; i < count; i++) signature.locations[i] = Location(args[i]);
        if (result.kind == T_VOID) { signature.resultLocation = -1; return true; }
        AbiLocation ret = new AbiLocation();
        if (hidden) {
            ret = hiddenRegister ? Direct("API_ABI_GPR", 1, 0, pointerSize) : Direct("API_ABI_STACK", 0, 0, pointerSize);
            ret.indirect = true;
        } else if (returnAggregate != null) {
            for (int i = 0; i < returnAggregate.Count; i++)
                ret.pieces.Add(Piece("API_ABI_VECTOR", i, 0, returnAggregate[i].offset, clang_Type_getSizeOf(returnAggregate[i].type)));
        } else if (Floating(result)) {
            ret = Direct(pointerSize == 8 || vector ? "API_ABI_VECTOR" : "API_ABI_X87", 0, 0, resultSize);
        } else if (result.kind == T_VECTOR) {
            ret = Direct("API_ABI_VECTOR", 0, 0, resultSize);
        } else if (pointerSize == 4 && resultSize == 8) {
            ret.pieces.Add(Piece("API_ABI_GPR", 0, 0, 0, 4)); ret.pieces.Add(Piece("API_ABI_GPR", 2, 0, 4, 4));
        } else { ret = Direct("API_ABI_GPR", 0, 0, resultSize); }
        signature.resultLocation = Location(ret);
        return true;
    }

    public static int Run(string libclang, string groups, string output, string target, long pointer, string[] includes, bool wow64NT)
    {
        if (LoadLibraryW(libclang) == IntPtr.Zero)
            throw new Exception("LoadLibraryW " + libclang + " failed: " + Marshal.GetLastWin32Error());
        pointerSize = pointer;
        resourceDir = Path.GetFullPath(Path.Combine(Path.GetDirectoryName(libclang), "..", "lib", "clang")) + "\\";
        string[] resources = Directory.GetDirectories(resourceDir);
        Array.Sort(resources, StringComparer.Ordinal);
        string resource = resources[resources.Length - 1];
        string[] headers = Directory.GetFiles(groups);
        Array.Sort(headers, StringComparer.Ordinal);
        IntPtr index = clang_createIndex(0, 0);
        foreach (string header in headers) {
            string extension = Path.GetExtension(header);
            if (extension != ".c" && extension != ".cpp") continue;
            bool cpp = extension == ".cpp";
            parseKey = target + ":" + Path.GetFileName(header);
            List<string> args = new List<string>();
            args.Add("-x"); args.Add(cpp ? "c++" : "c"); args.Add("--target=" + target);
            args.Add("-fms-extensions"); args.Add("-fms-compatibility"); args.Add("-mavx");
            args.Add("-resource-dir=" + resource);
            args.Add("-isystem"); args.Add(Path.Combine(resource, "include"));
            foreach (string inc in includes) { args.Add("-isystem"); args.Add(inc); }
            IntPtr tu = clang_parseTranslationUnit(index, header, args.ToArray(), args.Count, IntPtr.Zero, 0, 0x40);
            if (tu == IntPtr.Zero) throw new Exception("clang_parseTranslationUnit " + header + " failed");
            int errors = 0;
            for (uint i = 0; i < clang_getNumDiagnostics(tu); i++) {
                IntPtr d = clang_getDiagnostic(tu, i);
                if (clang_getDiagnosticSeverity(d) >= 3) {
                    Console.Error.WriteLine(Str(clang_formatDiagnostic(d, 0x3)));
                    errors++;
                }
                clang_disposeDiagnostic(d);
            }
            if (errors != 0) { clang_disposeTranslationUnit(tu); clang_disposeIndex(index); return 1; }
            int before = signatures.Count;
            ChildVisitor visitor = delegate(CXCursor c, CXCursor parent, IntPtr data) {
                if (c.kind == CURSOR_FUNCTION) Function(c, wow64NT);
                else if (!cpp && c.kind == CURSOR_STRUCT) Interface(c, wow64NT);
                return c.kind == 22 || c.kind == 23 ? 2 : 1; // namespace / extern C only
            };
            clang_visitChildren(clang_getTranslationUnitCursor(tu), visitor, IntPtr.Zero);
            GC.KeepAlive(visitor);
            Console.WriteLine(Path.GetFileName(header) + ": +" + (signatures.Count - before) + " signature names");
            sources.Clear();
            clang_disposeTranslationUnit(tu);
        }
        clang_disposeIndex(index);
        Emit(output, target);
        Console.WriteLine("sigdb " + target + ": " + signatures.Count + " names, " + nodes.Count + " types, " + locations.Count + " locations");
        return 0;
    }

    static string Type(int id) { return "&sigdb_types[" + id + "]"; }

    static void Emit(string output, string target)
    {
        string prefix = pointerSize == 8 ? "sigdb_x64" : "sigdb_x86";
        List<string> names = new List<string>(signatures.Keys);
        names.Sort(string.CompareOrdinal);
        StringBuilder b = new StringBuilder();
        b.Append("/* 生成文件：scripts/gen-sigdb.ps1（" + target + "），仅供承载 ABI，不入库。契约见 docs/modules/L2-runtime/api.md#签名生成器。 */\n");
        b.Append("#include \"backend/runtime/api/api.h\"\n\n");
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
        b.Append("static const api_abi_piece_t sigdb_pieces[] = {\n");
        List<int> pieceStarts = new List<int>();
        int pieceCount = 0;
        foreach (AbiLocation location in locations) {
            pieceStarts.Add(pieceCount);
            foreach (AbiPiece piece in location.pieces) {
                b.Append("    {" + piece.space + ", " + piece.index + ", " + piece.source + ", " + piece.value + ", " + piece.size + "},\n");
                pieceCount++;
            }
        }
        b.Append("};\nstatic const api_abi_location_t sigdb_locations[] = {\n");
        for (int i = 0; i < locations.Count; i++)
            b.Append("    {" + (locations[i].indirect ? "API_ABI_INDIRECT" : "API_ABI_DIRECT") + ", " + locations[i].pieces.Count + ", &sigdb_pieces[" + pieceStarts[i] + "]},\n");
        b.Append("};\nstatic const api_parameter_t sigdb_args[] = {\n");
        List<int> starts = new List<int>();
        Dictionary<Signature, int> argumentStarts = new Dictionary<Signature, int>();
        int argCount = 0;
        foreach (string name in names) {
            Signature signature = signatures[name];
            int start;
            if (argumentStarts.TryGetValue(signature, out start)) { starts.Add(start); continue; }
            starts.Add(argCount);
            argumentStarts.Add(signature, argCount);
            for (int i = 0; i < signature.args.Length; i++) {
                b.Append("    {{" + Type(signature.args[i]) + ", &sigdb_locations[" + signature.locations[i] + "]}, " +
                    (signature.extents == null ? 0 : signature.extents[i]) + "},\n");
                argCount++;
            }
        }
        b.Append("};\n");
        StringBuilder declarations = new StringBuilder();
        declarations.Append("/* Generated with the same target as sigdb source. */\n#pragma once\n");
        List<string> symbols = new List<string>();
        for (int i = 0; i < names.Count; i++) {
            string symbol = Regex.IsMatch(names[i], @"^[A-Za-z_][A-Za-z0-9_]*$")
                ? prefix + "_signature_" + names[i] : prefix + "_mangled_" + i;
            symbols.Add(symbol);
            Signature signature = signatures[names[i]];
            b.Append("const api_signature_t " + symbol + " = {\"" + names[i] + "\", " + signature.args.Length + ", " +
                (signature.args.Length == 0 ? "NULL" : "&sigdb_args[" + starts[i] + "]") + ", {" +
                (signature.ret < 0 ? "NULL, NULL" : Type(signature.ret) + ", &sigdb_locations[" + signature.resultLocation + "]") + "}};\n");
            declarations.Append("extern const api_signature_t " + symbol + ";\n");
        }
        b.Append("const api_signature_t * const " + prefix + "_table[] = {\n");
        foreach (string symbol in symbols) b.Append("    &" + symbol + ",\n");
        b.Append("};\nconst size_t " + prefix + "_count = " + names.Count + ";\n");
        File.WriteAllText(Path.Combine(Path.GetDirectoryName(Path.GetFullPath(output)), "sigdb_exports.h"),
            declarations.ToString(), new UTF8Encoding(false));
        File.WriteAllText(output, b.ToString(), new UTF8Encoding(false));
    }
}
