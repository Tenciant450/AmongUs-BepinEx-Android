using System;
using System.Collections.Generic;
using System.Linq;
using Mono.Cecil;
using Mono.Cecil.Cil;

// Android 版 Il2CppInterop 兼容补丁：
// 1) InjectorHelpers 里按名字找 il2cpp 模块 -> Android 上叫 libil2cpp.so
// 2) NativeLibrary.Load("GameAssembly") -> libil2cpp.so
// 3) 进程里 libil2cpp.so 可能被映射多次，Single() 会抛"多个匹配" -> 改 First()
class Program
{
    static int Main(string[] args)
    {
      try { return Run(args); }
      catch (Exception e) { Console.WriteLine("FAILED: " + e); return 3; }
    }

    static int Run(string[] args)
    {
        if (args.Length < 2)
        {
            Console.WriteLine("usage: InteropPatch <in.dll> <out.dll>");
            return 1;
        }

        var asm = AssemblyDefinition.ReadAssembly(args[0]);
        int strings = 0, singles = 0;

        foreach (var type in AllTypes(asm.MainModule))
        {
            foreach (var m in type.Methods)
            {
                if (!m.HasBody) continue;
                var il = m.Body.Instructions;
                for (int i = 0; i < il.Count; i++)
                {
                    var ins = il[i];
                    if (ins.OpCode == OpCodes.Ldstr && ins.Operand is string s &&
                        (s == "GameAssembly" || s == "GameAssembly.dll" || s == "UserAssembly.dll"))
                    {
                        ins.Operand = "libil2cpp.so";
                        strings++;
                    }
                    if ((ins.OpCode == OpCodes.Call || ins.OpCode == OpCodes.Callvirt) &&
                        ins.Operand is MethodReference mr &&
                        mr.Name == "Single" && mr.DeclaringType.FullName == "System.Linq.Enumerable" &&
                        type.FullName == "Il2CppInterop.Runtime.Injection.InjectorHelpers")
                    {
                        MethodReference baseMr = mr is GenericInstanceMethod gim0 ? gim0.ElementMethod : mr;
                        Console.WriteLine($"  hit type={mr.GetType().Name} params={baseMr.Parameters.Count} gparams={baseMr.GenericParameters.Count} isGIM={mr is GenericInstanceMethod}");
                        var first = MakeFirst(baseMr);
                        if (mr is GenericInstanceMethod gim)
                        {
                            var spec = new GenericInstanceMethod(first);
                            foreach (var ga in gim.GenericArguments) spec.GenericArguments.Add(ga);
                            ins.Operand = spec;
                        }
                        else
                        {
                            ins.Operand = first;
                        }
                        singles++;
                    }
                }
            }
        }

        // 跳过 Android 上无法定位的 GenericMethod::GetMethod 两个 hook（x86 特征码扫描在 ARM64 失效）
        var ih = asm.MainModule.GetType("Il2CppInterop.Runtime.Injection.InjectorHelpers");
        int skipped = 0;
        foreach (var m in ih.Methods.Where(x => x.Name == "Setup"))
        {
            foreach (var ins in m.Body.Instructions)
            {
                if (ins.OpCode != OpCodes.Callvirt || ins.Operand is not MethodReference mr2) continue;
                var dfn = mr2.DeclaringType?.FullName ?? "";
                if (dfn.Contains("GenericMethod_GetMethod") || dfn.Contains("Class_GetFieldDefaultValue_Hook"))
                {
                    ins.OpCode = OpCodes.Pop;
                    ins.Operand = null;
                    skipped++;
                    Console.WriteLine($"  [skip] Setup hook: {dfn}");
                }
            }
        }
        Console.WriteLine($"  skipped hooks={skipped}");

        // 把 4 个 hook 的目标定位改为调用 BepInEx.AndroidShim（ARM64 扫描）
        var shimRef = new AssemblyNameReference("BepInEx.AndroidShim", new Version(1, 0, 0, 0));
        asm.MainModule.AssemblyReferences.Add(shimRef);
        var shimType = new TypeReference("BepInEx.AndroidShim", "Arm64Hooks", asm.MainModule, shimRef);
        var redirects = new (string type, string shimMethod)[]
        {
            ("Il2CppInterop.Runtime.Injection.Hooks.Class_FromIl2CppType_Hook", "FindFromIl2CppType"),
            ("Il2CppInterop.Runtime.Injection.Hooks.Class_FromName_Hook", "FindFromName"),
            ("Il2CppInterop.Runtime.Injection.Hooks.MetadataCache_GetTypeInfoFromTypeDefinitionIndex_Hook", "FindGetTypeInfo"),
            ("Il2CppInterop.Runtime.Injection.Hooks.Class_GetFieldDefaultValue_Hook", "FindGetFieldDefaultValue"),
        };
        foreach (var rd in redirects)
        {
            var ht = AllTypes(asm.MainModule).FirstOrDefault(t => t.FullName == rd.type);
            var hm = ht?.Methods.FirstOrDefault(x => x.Name == "FindTargetMethod");
            if (hm == null) { Console.WriteLine($"  [miss-hook] {rd.type}"); continue; }
            var ilp = hm.Body.GetILProcessor();
            hm.Body.Instructions.Clear();
            hm.Body.ExceptionHandlers.Clear();
            hm.Body.Variables.Clear();
            var targetRef = new MethodReference(rd.shimMethod, asm.MainModule.TypeSystem.IntPtr, shimType) { HasThis = false };
            ilp.Append(ilp.Create(OpCodes.Call, targetRef));
            ilp.Append(ilp.Create(OpCodes.Ret));
            hm.Body.MaxStackSize = 1;
            Console.WriteLine($"  [hook] {rd.type} -> {rd.shimMethod}");
        }

        asm.Write(args[1]);
        Console.WriteLine($"patched strings={strings} single->first={singles} -> {args[1]}");

        // 可选：给 BepInEx.Unity.IL2CPP 的 Initialize 开头插入 PluginFixer.FixAll()
        if (args.Length >= 4)
        {
            var be = AssemblyDefinition.ReadAssembly(args[2]);
            var beShimRef = new AssemblyNameReference("BepInEx.AndroidShim", new Version(1, 0, 0, 0));
            if (!be.MainModule.AssemblyReferences.Any(r => r.Name == "BepInEx.AndroidShim"))
                be.MainModule.AssemblyReferences.Add(beShimRef);
            var beShimType = new TypeReference("BepInEx.AndroidShim", "PluginFixer", be.MainModule, beShimRef);
            var cl = be.MainModule.GetType("BepInEx.Unity.IL2CPP.IL2CPPChainloader");
            var init = cl?.Methods.FirstOrDefault(m => m.Name == "Initialize");
            if (init != null)
            {
                var ilp = init.Body.GetILProcessor();
                var call = ilp.Create(OpCodes.Call, new MethodReference("FixAll", be.MainModule.TypeSystem.Void, beShimType) { HasThis = false });
                ilp.InsertBefore(init.Body.Instructions[0], call);
                Console.WriteLine("  [chainloader] Initialize <- PluginFixer.FixAll()");
            }
            be.Write(args[3]);
            Console.WriteLine($"chainloader written -> {args[3]}");
        }
        return 0;
    }

    static MethodReference MakeFirst(MethodReference single)
    {
        var first = new MethodReference("First", single.ReturnType, single.DeclaringType)
        {
            HasThis = false,
            ExplicitThis = false
        };
        var map = new Dictionary<GenericParameter, GenericParameter>();
        foreach (var gp in single.GenericParameters)
        {
            var ngp = new GenericParameter(gp.Name, first);
            first.GenericParameters.Add(ngp);
            map[gp] = ngp;
        }
        first.ReturnType = MapType(single.ReturnType, map);
        foreach (var p in single.Parameters)
            first.Parameters.Add(new ParameterDefinition(p.Name, p.Attributes, MapType(p.ParameterType, map)));
        return first;
    }

    static TypeReference MapType(TypeReference t, Dictionary<GenericParameter, GenericParameter> map)
    {
        if (t is GenericParameter gp && map.TryGetValue(gp, out var ngp)) return ngp;
        if (t is GenericInstanceType git)
        {
            var ni = new GenericInstanceType(MapType(git.ElementType, map));
            foreach (var a in git.GenericArguments) ni.GenericArguments.Add(MapType(a, map));
            return ni;
        }
        if (t is ArrayType at) return new ArrayType(MapType(at.ElementType, map));
        if (t is ByReferenceType br) return new ByReferenceType(MapType(br.ElementType, map));
        return t;
    }

    static IEnumerable<TypeDefinition> AllTypes(ModuleDefinition module)
    {
        var stack = new Stack<TypeDefinition>(module.Types);
        while (stack.Count > 0)
        {
            var t = stack.Pop();
            yield return t;
            foreach (var n in t.NestedTypes) stack.Push(n);
        }
    }
}

