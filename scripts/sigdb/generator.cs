using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;

public static class SigdbGenerator
{
    [StructLayout(LayoutKind.Sequential)] private struct CXCursor { public int kind; public int xdata; public IntPtr d0, d1, d2; }
    [StructLayout(LayoutKind.Sequential)] private struct CXType { public int kind; public IntPtr d0, d1; }
    [StructLayout(LayoutKind.Sequential)] private struct CXString { public IntPtr data; public uint flags; }
    [StructLayout(LayoutKind.Sequential)] private struct CXSourceLocation { public IntPtr p0, p1; public uint data; }
    [StructLayout(LayoutKind.Sequential)] private struct CXSourceRange { public IntPtr p0, p1; public uint start, end; }
    /// <summary>接收 libclang 在语法树中访问的子游标。</summary>
    /// <param name="c">当前子游标。</param>
    /// <param name="parent">当前游标的父游标。</param>
    /// <param name="data">发起遍历时传入的应用数据。</param>
    /// <returns>libclang 的停止、继续或递归动作值。</returns>
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] private delegate int ChildVisitor(CXCursor c, CXCursor parent, IntPtr data);
    /// <summary>接收 libclang 在记录类型中访问的字段游标。</summary>
    /// <param name="c">当前字段的游标。</param>
    /// <param name="data">发起遍历时传入的应用数据。</param>
    /// <returns>libclang 的字段遍历停止或继续动作值。</returns>
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] private delegate int FieldVisitor(CXCursor c, IntPtr data);

    const string L = "libclang.dll";

    /// <summary>加载指定的本机 DLL，供生成器后续的 libclang 调用使用。</summary>
    /// <param name="path">要加载的 DLL 路径。</param>
    /// <returns>成功时为模块句柄，失败时为零。</returns>
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr LoadLibraryW(string path);
    /// <summary>创建承载各 SDK 采集组翻译单元的 Clang 索引。</summary>
    /// <param name="excludePch">是否从遍历中排除预编译头中的声明。</param>
    /// <param name="diagnostics">是否由 libclang 显示解析诊断。</param>
    /// <returns>需要在全部翻译单元释放后销毁的索引。</returns>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern IntPtr clang_createIndex(int excludePch, int diagnostics);
    /// <summary>按指定的语言、目标和头文件环境解析一个 SDK 采集组。</summary>
    /// <param name="index">持有结果的 Clang 索引。</param>
    /// <param name="file">采集组的 C 或 C++ 源文件路径。</param>
    /// <param name="args">传给 Clang 的编译选项数组。</param>
    /// <param name="count">编译选项数组中的元素数。</param>
    /// <param name="unsaved">内存中的源码覆盖项数组，本生成器传零。</param>
    /// <param name="unsavedCount">内存覆盖项的元素数。</param>
    /// <param name="options">libclang 翻译单元选项位。</param>
    /// <returns>需由调用方释放的翻译单元，无法创建翻译单元时为零。</returns>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern IntPtr clang_parseTranslationUnit(IntPtr index, [MarshalAs(UnmanagedType.LPStr)] string file,
        [MarshalAs(UnmanagedType.LPArray, ArraySubType = UnmanagedType.LPStr)] string[] args, int count, IntPtr unsaved, uint unsavedCount, uint options);
    /// <summary>取得解析产生的诊断条数。</summary>
    /// <param name="tu">已解析的翻译单元。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_getNumDiagnostics(IntPtr tu);
    /// <summary>取得一条诊断，供读取严重级别和格式化。</summary>
    /// <param name="tu">已解析的翻译单元。</param>
    /// <param name="i">诊断的零起始下标。</param>
    /// <returns>需由调用方释放的诊断句柄。</returns>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern IntPtr clang_getDiagnostic(IntPtr tu, uint i);
    /// <summary>读取诊断严重级别，生成器用它识别解析错误。</summary>
    /// <param name="d">当前诊断的句柄。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern int clang_getDiagnosticSeverity(IntPtr d);
    /// <summary>按 libclang 的显示选项将诊断格式化为可输出文本。</summary>
    /// <param name="d">待格式化的诊断句柄。</param>
    /// <param name="options">控制源码位置等内容的格式标志。</param>
    /// <returns>交给 Str 转换和释放的 CXString。</returns>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_formatDiagnostic(IntPtr d, uint options);
    /// <summary>取得翻译单元的根游标，作为采集遍历的入口。</summary>
    /// <param name="tu">根游标所属的翻译单元。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXCursor clang_getTranslationUnitCursor(IntPtr tu);
    /// <summary>遍历语法树游标的子项，按回调的动作继续或递归。</summary>
    /// <param name="c">遍历起点的父游标。</param>
    /// <param name="v">逐子项执行的本机调用约定回调。</param>
    /// <param name="data">透传给回调的应用数据。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_visitChildren(CXCursor c, ChildVisitor v, IntPtr data);
    /// <summary>读取语法树游标的类别。</summary>
    /// <param name="c">待分类的游标。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern int clang_getCursorKind(CXCursor c);
    /// <summary>取得声明的拼写名称。</summary>
    /// <param name="c">待提取名称的声明游标。</param>
    /// <returns>交给 Str 转换和释放的 CXString。</returns>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_getCursorSpelling(CXCursor c);
    /// <summary>取得声明的统一符号标识，生成器将其用于区分同名类型。</summary>
    /// <param name="c">待识别的类型声明游标。</param>
    /// <returns>交给 Str 转换和释放的 CXString。</returns>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_getCursorUSR(CXCursor c);
    /// <summary>取得链接器使用的符号名称，供区分裸 C 名称和 C++ 实体。</summary>
    /// <param name="c">待采集的函数声明游标。</param>
    /// <returns>交给 Str 转换和释放的 CXString。</returns>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_Cursor_getMangling(CXCursor c);
    /// <summary>读取声明的链接属性，供采集器筛选外部函数。</summary>
    /// <param name="c">待判断链接属性的声明游标。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_getCursorLinkage(CXCursor c);
    /// <summary>判断类型在生成器使用的 Clang 语言规则下是否为 POD。</summary>
    /// <param name="t">待判定的聚合类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_isPODType(CXType t);
    /// <summary>释放一个 SDK 采集组的翻译单元及其解析数据。</summary>
    /// <param name="tu">后续不再访问其游标和类型的翻译单元。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern void clang_disposeTranslationUnit(IntPtr tu);
    /// <summary>释放采集组共用的 Clang 索引。</summary>
    /// <param name="index">所辖翻译单元均已释放的索引句柄。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern void clang_disposeIndex(IntPtr index);
    /// <summary>释放已消费的 Clang 诊断记录。</summary>
    /// <param name="diagnostic">从翻译单元取得的单条诊断句柄。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern void clang_disposeDiagnostic(IntPtr diagnostic);
    /// <summary>从声明游标读取该声明的类型。</summary>
    /// <param name="c">函数、参数、字段或其他类型相关声明的游标。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getCursorType(CXCursor c);
    /// <summary>判断当前游标是否指向实体的定义。</summary>
    /// <param name="c">待筛选的函数或其他声明游标。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_isCursorDefinition(CXCursor c);
    /// <summary>判断函数声明是否带内联语义。</summary>
    /// <param name="c">待采集的函数声明游标。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_Cursor_isFunctionInlined(CXCursor c);
    /// <summary>取得游标标记的源码位置。</summary>
    /// <param name="c">来源位置用于提取原声明或参数的游标。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXSourceLocation clang_getCursorLocation(CXCursor c);
    /// <summary>将 Clang 位置分解为声明实际拼写所在的文件位置。</summary>
    /// <param name="l">待分解的源码位置。</param>
    /// <param name="file">接收拼写文件句柄。</param>
    /// <param name="line">接收文件中的行号。</param>
    /// <param name="column">接收行内列号。</param>
    /// <param name="offset">接收距文件起点的字节偏移。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern void clang_getSpellingLocation(CXSourceLocation l, out IntPtr file, out uint line, out uint column, out uint offset);
    /// <summary>将 Clang 位置分解为宏展开处的文件位置，供查找原参数片段。</summary>
    /// <param name="l">待分解的参数或声明位置。</param>
    /// <param name="file">接收展开文件句柄。</param>
    /// <param name="line">接收文件中的行号。</param>
    /// <param name="column">接收行内列号。</param>
    /// <param name="offset">接收距文件起点的字节偏移。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern void clang_getExpansionLocation(CXSourceLocation l, out IntPtr file, out uint line, out uint column, out uint offset);
    /// <summary>读取游标所在声明覆盖的源码范围。</summary>
    /// <param name="c">待定位完整声明范围的游标。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXSourceRange clang_getCursorExtent(CXCursor c);
    /// <summary>取得范围的排他结束位置。</summary>
    /// <param name="r">用于划分相邻参数的源码范围。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXSourceLocation clang_getRangeEnd(CXSourceRange r);
    /// <summary>取得已解析源码文件的路径。</summary>
    /// <param name="file">翻译单元借出的文件句柄。</param>
    /// <returns>交给 Str 转换和释放的 CXString。</returns>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_getFileName(IntPtr file);
    /// <summary>取得 Clang 字符串的底层字符指针。</summary>
    /// <param name="s">提供字符存储的 CXString。</param>
    /// <returns>只在 CXString 释放前有效的借用指针。</returns>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern IntPtr clang_getCString(CXString s);
    /// <summary>释放 libclang 交付的字符串资源。</summary>
    /// <param name="s">字符内容已消费的 CXString。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern void clang_disposeString(CXString s);
    /// <summary>取得消除 typedef 等源码表示差异后的规范类型。</summary>
    /// <param name="t">存在声明修饰的 Clang 类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getCanonicalType(CXType t);
    /// <summary>读取类型别名的名称，供识别宽字符、状态值和句柄。</summary>
    /// <param name="t">待展开的 typedef 类型。</param>
    /// <returns>交给 Str 转换和释放的 CXString。</returns>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_getTypedefName(CXType t);
    /// <summary>取得 Clang 类型的可显示拼写。</summary>
    /// <param name="t">用于比较类型身份或识别日志类型的类型。</param>
    /// <returns>交给 Str 转换和释放的 CXString。</returns>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXString clang_getTypeSpelling(CXType t);
    /// <summary>从带 struct 等类型关键字的 elaborated 类型中取出实际命名类型。</summary>
    /// <param name="t">待去除 elaborated 修饰的类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_Type_getNamedType(CXType t);
    /// <summary>从属性类型中取得其修饰的底层类型。</summary>
    /// <param name="t">待去除 attributed 包装的类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_Type_getModifiedType(CXType t);
    /// <summary>取得类型关联的声明游标。</summary>
    /// <param name="t">待定位声明实体的 Clang 类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXCursor clang_getTypeDeclaration(CXType t);
    /// <summary>取得 typedef 声明指向的底层类型。</summary>
    /// <param name="c">typedef 声明游标。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getTypedefDeclUnderlyingType(CXCursor c);
    /// <summary>取得枚举在目标 ABI 下使用的整数类型。</summary>
    /// <param name="c">枚举声明游标。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getEnumDeclIntegerType(CXCursor c);
    /// <summary>读取指针或引用所指向的声明类型。</summary>
    /// <param name="t">指针或引用类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getPointeeType(CXType t);
    /// <summary>取得函数原型的返回类型。</summary>
    /// <param name="t">待生成返回描述的函数原型类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getResultType(CXType t);
    /// <summary>取得原型中有类型声明的参数数量。</summary>
    /// <param name="t">待生成签名的函数原型类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern int clang_getNumArgTypes(CXType t);
    /// <summary>读取函数原型中指定参数的类型。</summary>
    /// <param name="t">包含该参数的函数原型类型。</param>
    /// <param name="i">参数的零起始索引。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getArgType(CXType t, uint i);
    /// <summary>判断函数原型是否有可变参数。</summary>
    /// <param name="t">待确定能否生成布局的函数类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_isFunctionTypeVariadic(CXType t);
    /// <summary>取得函数类型的实际调用约定编号。</summary>
    /// <param name="t">用于分配参数和返回位置的函数原型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern int clang_getFunctionTypeCallingConv(CXType t);
    /// <summary>取得数组的元素类型。</summary>
    /// <param name="t">定长或不定长的数组类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getArrayElementType(CXType t);
    /// <summary>读取定长数组的元素数，用于描述或遍历布局。</summary>
    /// <param name="t">具有固定长度的数组类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern long clang_getArraySize(CXType t);
    /// <summary>取得向量的元素类型。</summary>
    /// <param name="t">向量类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern CXType clang_getElementType(CXType t);
    /// <summary>取得向量的元素数。</summary>
    /// <param name="t">向量类型。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern long clang_getNumElements(CXType t);
    /// <summary>读取类型在目标 ABI 下的字节数。</summary>
    /// <param name="t">待计算大小的 Clang 类型。</param>
    /// <returns>以字节为单位的大小，无法取得布局时为负值。</returns>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern long clang_Type_getSizeOf(CXType t);
    /// <summary>按声明顺序遍历记录类型的实际字段。</summary>
    /// <param name="t">字段所属的结构体或联合体类型。</param>
    /// <param name="v">接收各字段游标的本机调用约定回调。</param>
    /// <param name="data">透传给回调的应用数据。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_Type_visitFields(CXType t, FieldVisitor v, IntPtr data);
    /// <summary>取得字段相对所在记录起点的位偏移。</summary>
    /// <param name="c">待定位的字段声明游标。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern long clang_Cursor_getOffsetOfField(CXCursor c);
    /// <summary>判定记录成员是否为位域，以选择宽度来源。</summary>
    /// <param name="c">字段声明游标。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_Cursor_isBitField(CXCursor c);
    /// <summary>判定记录声明是否表示 C 的匿名结构体或联合体。</summary>
    /// <param name="c">从字段类型取得的记录声明游标。</param>
    [DllImport(L, CallingConvention = CallingConvention.Cdecl)] static extern uint clang_Cursor_isAnonymousRecordDecl(CXCursor c);
    /// <summary>取得位域声明给出的位宽。</summary>
    /// <param name="c">位域声明游标。</param>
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

    /// <summary>将 libclang 字符串复制到托管字符串并释放原字符串。</summary>
    /// <param name="s">本次调用接手释放的 libclang 字符串。</param>
    /// <returns>转换后的文本，无文本时为空串。</returns>
    static string Str(CXString s)
    {
        string r = Marshal.PtrToStringAnsi(clang_getCString(s));
        clang_disposeString(s);
        return r ?? "";
    }

    /// <summary>按类型身份共享已有节点，或将新节点加入类型图。</summary>
    /// <param name="key">当前类型图内使用的节点去重键。</param>
    /// <param name="n">未命中已有键时要登记的节点。</param>
    /// <returns>类型图内的节点下标。</returns>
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

    /// <summary>按日志类别和宽度复用不含子节点的类型。</summary>
    /// <param name="kind">输出给后端的 API_VALUE 类别常量。</param>
    /// <param name="size">该类型在目标 ABI 下的字节数。</param>
    /// <returns>类型图内的节点下标。</returns>
    static int Scalar(string kind, long size) { Node n = new Node(); n.kind = kind; n.size = size; return Add(kind + size, n); }

    /// <summary>沿声明类型识别宽字符，保留 C 中展开为 unsigned short 的 wchar_t typedef 身份。</summary>
    /// <param name="t">待判定的 Clang 类型，可保留原始 typedef 或类型修饰。</param>
    /// <returns>类型表示 wchar_t 时为 true。</returns>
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

    /// <summary>从声明类型建立日志内容布局，保留有日志意义的句柄和状态值类别。</summary>
    /// <param name="t">待分类的声明类型，含原始 typedef 和目标 ABI 布局。</param>
    /// <returns>类型图内的节点下标。</returns>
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
            // 功能：建立当前结构体字段的日志节点并记录在父结构中的位偏移与宽度。
            // 参数 f：当前字段的 Clang 游标。
            // 参数 data：本次未使用的遍历应用数据。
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

    /// <summary>识别签名不能按标量位置描述的按值聚合或向量。</summary>
    /// <param name="t">待判定的参数或返回类型。</param>
    /// <returns>规范类型是结构体、联合体、定长数组或向量时为 true。</returns>
    static bool Aggregate(CXType t)
    {
        int k = clang_getCanonicalType(t).kind;
        return k == T_RECORD || k == T_VECTOR || k == T_CONSTARRAY;
    }

    /// <summary>从原始源码读取参数前缀，供识别预处理时丢失的 SAL 标注。</summary>
    /// <param name="start">前缀起点，取自声明起始位置或上一个参数的结束位置。</param>
    /// <param name="end">当前参数位置，作为前缀的排他结束位置。</param>
    /// <returns>同一文件内的前缀文本并去除注释，无可用范围时为空串。</returns>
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

    /// <summary>按直接、无条件的 SAL 标注记录输出指针和缓冲区长度。</summary>
    /// <param name="declaration">提供参数游标及原始标注的声明。</param>
    /// <param name="signature">就地更新的参数日志类型和长度参数索引，可引用同一声明的其他形参。</param>
    static void ParameterAnnotations(CXCursor declaration, Signature signature)
    {
        List<CXCursor> parameters = new List<CXCursor>();
        // 功能：按声明顺序收集直接参数游标。
        // 参数 child：当前子游标。
        // 参数 parent、data：本次未使用的父游标和遍历应用数据。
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

    /// <summary>在日志类型图中共享只展示地址的本 ABI 指针类型。</summary>
    /// <returns>不透明指针类型的节点下标。</returns>
    static int OpaquePointer()
    {
        Node identity = new Node();
        identity.kind = "API_VALUE_POINTER";
        identity.size = pointerSize;
        identity.element = Scalar("API_VALUE_UNKNOWN", 0);
        return Add("opaque pointer", identity);
    }

    /// <summary>按当前签名表的查询键范围决定是否纳入名称。</summary>
    /// <param name="key">后端用于日志查找的完整名称键。</param>
    /// <param name="wow64NT">是否按区分大小写的 Nt、Zw 前缀收录。</param>
    /// <returns>当前生成范围包含该键时为 true。</returns>
    static bool IncludeName(string key, bool wow64NT)
    {
        return !wow64NT || key.StartsWith("Nt", StringComparison.Ordinal)
            || key.StartsWith("Zw", StringComparison.Ordinal);
    }

    /// <summary>为可观察的外部函数声明生成签名，并按链接身份登记查询键和别名。</summary>
    /// <param name="cursor">候选函数声明的游标。</param>
    /// <param name="wow64NT">是否将主键和别名分别限定在 Nt、Zw 前缀内。</param>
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

    /// <summary>组合参数和返回的 ABI 位置与日志内容类型。</summary>
    /// <param name="t">函数原型类型。</param>
    /// <param name="objectMethod">是否按 COM 对象方法处理首个对象指针参数。</param>
    /// <param name="declaration">用于读取参数原始标注的函数或 Vtbl 字段声明。</param>
    /// <returns>可解码的签名，原型或 ABI 未覆盖时返回 null。</returns>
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

    /// <summary>从 COM 接口的 Vtbl 记录采集固定方法原型和查询键。</summary>
    /// <param name="cursor">候选 Vtbl 结构声明的游标。</param>
    /// <param name="wow64NT">是否按 Nt、Zw 前缀筛选完整方法查询键。</param>
    static void Interface(CXCursor cursor, bool wow64NT)
    {
        string record = Str(clang_getCursorSpelling(cursor));
        if (!record.EndsWith("Vtbl", StringComparison.Ordinal))
            return;
        string name = record.Substring(0, record.Length - 4);
        // 功能：用接口名和字段名登记可收录的 COM 方法签名。
        // 参数 field：当前 Vtbl 字段游标。
        // 参数 data：本次未使用的遍历应用数据。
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

    /// <summary>识别 ABI 位置分配中的浮点标量。</summary>
    /// <param name="t">待判定的规范类型。</param>
    /// <returns>类型是 float、double 或 long double 时为 true。</returns>
    static bool Floating(CXType t) { return t.kind == T_FLOAT || t.kind == T_DOUBLE || t.kind == T_LONGDOUBLE; }

    /// <summary>识别 ABI 可直接传递的候选聚合宽度。</summary>
    /// <param name="size">聚合对象的字节数。</param>
    /// <returns>宽度为 1、2、4 或 8 字节时为 true。</returns>
    static bool RegisterSize(long size) { return size == 1 || size == 2 || size == 4 || size == 8; }

    /// <summary>识别按记录类聚合布局处理的类型。</summary>
    /// <param name="t">待判定的规范类型。</param>
    /// <returns>类型是结构体、联合体或定长数组时为 true。</returns>
    static bool Record(CXType t) { return t.kind == T_RECORD || t.kind == T_CONSTARRAY; }

    /// <summary>判断规范类型的 ABI 位置能否由当前签名生成器表达。</summary>
    /// <param name="t">待判定的参数或结果类型。</param>
    /// <param name="result">当前类型是否用作返回值，决定 void 和记录类型的接受条件。</param>
    /// <returns>生成器支持该位置上的类型时为 true。</returns>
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

    /// <summary>递归取出候选同质聚合的叶类型和偏移，登记不满足条件的成员供调用方判定。</summary>
    /// <param name="t">当前聚合或叶成员的类型。</param>
    /// <param name="offset">当前成员相对最外层聚合起点的字节偏移。</param>
    /// <param name="result">按成员遍历顺序追加的叶信息列表。</param>
    static void HomogeneousFields(CXType t, long offset, List<Homogeneous> result)
    {
        t = clang_getCanonicalType(t);
        if (t.kind == T_RECORD && clang_getTypeDeclaration(t).kind != 3) {
            // 功能：向下收集普通字段的叶类型，并将位域记为不符合条件的成员。
            // 参数 field：当前字段游标。
            // 参数 data：本次未使用的遍历应用数据。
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

    /// <summary>为 vectorcall 的同质浮点或向量聚合提取可分别占用寄存器的成员。</summary>
    /// <param name="t">候选聚合的规范类型。</param>
    /// <returns>按值内偏移排序的成员列表，不满足同质条件时返回 null。</returns>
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

    /// <summary>描述如何将实际 ABI 的一个片段装入参数或返回值。</summary>
    /// <param name="space">片段来源类别，如通用寄存器、向量寄存器、x87 或栈。</param>
    /// <param name="index">该类别中的寄存器或位置编号。</param>
    /// <param name="source">片段在来源中的字节偏移，栈来源相对于参数区基址。</param>
    /// <param name="value">片段在逻辑值中的目标字节偏移。</param>
    /// <param name="size">片段的字节数。</param>
    /// <returns>供后端生成 ABI 读取描述的片段。</returns>
    static AbiPiece Piece(string space, int index, long source, long value, long size)
    {
        AbiPiece p = new AbiPiece(); p.space = space; p.index = index;
        p.source = source; p.value = value; p.size = size; return p;
    }
    /// <summary>用一个从值首字节开始的片段描述直接取值位置。</summary>
    /// <param name="space">片段来源类别。</param>
    /// <param name="index">来源类别中的位置编号。</param>
    /// <param name="offset">片段在来源中的字节偏移。</param>
    /// <param name="size">片段的字节数。</param>
    /// <returns>含单个片段的直接位置描述。</returns>
    static AbiLocation Direct(string space, int index, long offset, long size)
    {
        AbiLocation l = new AbiLocation(); l.pieces.Add(Piece(space, index, offset, 0, size)); return l;
    }
    /// <summary>按寻址方式与片段顺序共享 ABI 位置描述。</summary>
    /// <param name="location">待登记的直接或间接位置。</param>
    /// <returns>输出位置表中的下标。</returns>
    static int Location(AbiLocation location)
    {
        StringBuilder key = new StringBuilder(location.indirect ? "I" : "D");
        foreach (AbiPiece p in location.pieces)
            key.Append("/" + p.space + ":" + p.index + ":" + p.source + ":" + p.value + ":" + p.size);
        int id;
        if (locationKeys.TryGetValue(key.ToString(), out id)) return id;
        id = locations.Count; locations.Add(location); locationKeys.Add(key.ToString(), id); return id;
    }

    /// <summary>按声明调用约定确定参数与返回值在目标寄存器和栈上的位置。</summary>
    /// <param name="function">携带调用约定、参数及返回类型的 Clang 函数原型。</param>
    /// <param name="signature">接收参数和结果位置表下标的签名。</param>
    /// <returns>受支持的原型完成位置分配后为 true。</returns>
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

    /// <summary>解析各 SDK 采集组，并生成目标 ABI 的日志签名源文件和声明头。</summary>
    /// <param name="libclang">签名生成器加载的 libclang.dll 路径。</param>
    /// <param name="groups">包含 C 和 C++ 采集组输入文件的目录。</param>
    /// <param name="output">输出 C 源文件的路径，声明头写入同目录。</param>
    /// <param name="target">传给 Clang 的目标 MSVC 三元组。</param>
    /// <param name="pointer">目标 ABI 的指针字节数。</param>
    /// <param name="includes">按构建环境顺序传给 Clang 的系统头文件目录。</param>
    /// <param name="wow64NT">是否只收录查询键以 Nt 或 Zw 开头的项。</param>
    /// <returns>写出结果后为 0，采集组有解析错误时为 1。</returns>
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
            // 功能：按采集组语言处理函数和 Vtbl 声明，递归进入命名空间和 extern C。
            // 参数 c：当前声明游标。
            // 参数 parent、data：本次未使用的父游标和遍历应用数据。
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

    /// <summary>为生成源文件中的类型表节点构造 C 地址表达式。</summary>
    /// <param name="id">输出类型表中的节点下标。</param>
    /// <returns>引用该静态节点的 C 表达式。</returns>
    static string Type(int id) { return "&sigdb_types[" + id + "]"; }

    /// <summary>输出静态类型图、ABI 位置、名称索引及同目标声明头。</summary>
    /// <param name="output">生成 C 文件的路径，也决定 sigdb_exports.h 所在目录。</param>
    /// <param name="target">记录在生成源文件注释中的目标三元组。</param>
    static void Emit(string output, string target)
    {
        string prefix = pointerSize == 8 ? "sigdb_x64" : "sigdb_x86";
        List<string> names = new List<string>(signatures.Keys);
        names.Sort(string.CompareOrdinal);
        StringBuilder b = new StringBuilder();
        b.Append("/* 生成文件：scripts/gen-sigdb.ps1（" + target + "），仅供承载 ABI，不入库。契约见 docs/modules/L2-runtime/api.md#签名生成器。 */\n");
        b.Append("#include \"backend/runtime/api/signature.h\"\n\n");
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
        declarations.Append("#include \"backend/runtime/api/signature.h\"\n\n");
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
