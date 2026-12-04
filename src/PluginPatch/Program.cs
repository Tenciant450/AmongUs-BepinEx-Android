using Mono.Cecil;
using Mono.Cecil.Cil;

class Program
{
    static int Main(string[] args)
    {
        try { return Run(args); }
        catch (Exception e) { Console.WriteLine("FAILED: " + e); return 3; }
    }

    static int Run(string[] args)
    {
        string src = args[0], dst = args[1];
        string oldPrefix = args.Length > 2 ? args[2] : "/system/bin/Neon-Data";
        string newPrefix = args.Length > 3 ? args[3] : "/storage/emulated/0/.BepInEx/Neon-Data";

        var resolver = new DefaultAssemblyResolver();
        if (args.Length > 4) resolver.AddSearchDirectory(args[4]);
        var rp = new ReaderParameters { AssemblyResolver = resolver };
        var asm = AssemblyDefinition.ReadAssembly(src, rp);

        // 把 get_ConfigPath / get_FilePath / get_DirectoryPath 改写为固定路径
        var fixups = new (string type, string method, string value)[]
        {
            ("NeonAU.CheatEnder.ConfigManager", "get_ConfigPath", "/storage/emulated/0/.BepInEx/Neon-Data/ac_config.json"),
            ("NeonAU.CheatEnder.PermissionManager", "get_FilePath", "/storage/emulated/0/.BepInEx/Neon-Data/permissions.json"),
            ("NeonAU.CheatEnder.RoomPreset", "get_DirectoryPath", "/storage/emulated/0/.BepInEx/Neon-Saved"),
        };
        int fixedCount = 0;
        foreach (var f in fixups)
        {
            var t = asm.MainModule.GetType(f.type);
            var m = t?.Methods.FirstOrDefault(x => x.Name == f.method);
            if (m == null) { Console.WriteLine($"  [miss] {f.type}::{f.method}"); continue; }
            var ilp = m.Body.GetILProcessor();
            m.Body.Instructions.Clear();
            m.Body.ExceptionHandlers.Clear();
            m.Body.Variables.Clear();
            ilp.Append(ilp.Create(OpCodes.Ldstr, f.value));
            ilp.Append(ilp.Create(OpCodes.Ret));
            m.Body.MaxStackSize = 1;
            fixedCount++;
            Console.WriteLine($"  [fix] {f.type}::{f.method} -> {f.value}");
        }
        Console.WriteLine($"  path getters fixed={fixedCount}");

        int n = 0;
        foreach (var t in asm.MainModule.GetTypes())
            foreach (var m in t.Methods)
            {
                if (!m.HasBody) continue;
                foreach (var i in m.Body.Instructions)
                    if (i.OpCode == OpCodes.Ldstr && i.Operand is string s && s.Contains(oldPrefix))
                    {
                        i.Operand = s.Replace(oldPrefix, newPrefix);
                        n++;
                        Console.WriteLine($"  {t.FullName}::{m.Name}: {s} -> {i.Operand}");
                    }
            }
        // ---- SAF：SaveRoomPreset/LoadRoomPreset 改走 NeonSaf，Update 每帧 Tick ----
        var shimRef = asm.MainModule.AssemblyReferences.FirstOrDefault(a => a.Name == "BepInEx.AndroidShim");
        if (shimRef == null)
        {
            shimRef = new AssemblyNameReference("BepInEx.AndroidShim", new Version(1, 0, 0, 0));
            asm.MainModule.AssemblyReferences.Add(shimRef);
        }
        var neonSafType = new TypeReference("BepInEx.AndroidShim", "NeonSaf", asm.MainModule, shimRef, false);
        var safType = new TypeReference("BepInEx.AndroidShim", "Saf", asm.MainModule, shimRef, false);
        MethodReference Shim(string name)
        {
            var mr = new MethodReference(name, asm.MainModule.TypeSystem.Void, neonSafType) { HasThis = false };
            return asm.MainModule.ImportReference(mr);
        }

        var inGame = asm.MainModule.GetType("NeonAU.CheatEnder.UI.InGameMenu");
        foreach (var pair in new[] { ("SaveRoomPreset", "SavePreset"), ("LoadRoomPreset", "LoadPreset") })
        {
            var m = inGame?.Methods.FirstOrDefault(x => x.Name == pair.Item1);
            if (m == null) { Console.WriteLine($"  [saf-miss] InGameMenu::{pair.Item1}"); continue; }
            var ilp = m.Body.GetILProcessor();
            m.Body.Instructions.Clear();
            m.Body.ExceptionHandlers.Clear();
            m.Body.Variables.Clear();
            ilp.Append(ilp.Create(OpCodes.Call, Shim(pair.Item2)));
            ilp.Append(ilp.Create(OpCodes.Ret));
            m.Body.MaxStackSize = 1;
            Console.WriteLine($"  [saf] InGameMenu::{pair.Item1} -> NeonSaf.{pair.Item2}");
        }

        var tickRef = asm.MainModule.ImportReference(new MethodReference("Tick", asm.MainModule.TypeSystem.Void, safType) { HasThis = false });
        var upd = asm.MainModule.GetType("NeonAU.CheatEnder.UI.MenuInjector")?.Methods.FirstOrDefault(x => x.Name == "Update");
        if (upd != null && upd.HasBody)
        {
            var ilp = upd.Body.GetILProcessor();
            ilp.InsertBefore(upd.Body.Instructions[0], ilp.Create(OpCodes.Call, tickRef));
            Console.WriteLine("  [saf] MenuInjector::Update + Saf.Tick()");
        }
        else Console.WriteLine("  [saf-miss] MenuInjector::Update");

        asm.Write(dst);
        Console.WriteLine($"  strings replaced={n}");
        if (n == 0)
            foreach (var t in asm.MainModule.GetTypes())
                foreach (var m in t.Methods)
                {
                    if (!m.HasBody) continue;
                    foreach (var i in m.Body.Instructions)
                        if (i.OpCode == OpCodes.Ldstr && i.Operand is string s2 &&
                            (s2.Contains("Neon") || s2.Contains("/system") || s2.Contains("ac_config")))
                            Console.WriteLine($"  [dump] {t.FullName}::{m.Name}: {s2}");
                }

        // PE Machine -> ARM64 (0xAA64)
        var b = File.ReadAllBytes(dst);
        int pe = BitConverter.ToInt32(b, 0x3C);
        ushort mach = BitConverter.ToUInt16(b, pe + 4);
        Console.WriteLine($"  PE machine before=0x{mach:X4}");
        b[pe + 4] = 0x64; b[pe + 5] = 0xAA;
        File.WriteAllBytes(dst, b);
        Console.WriteLine($"strings={n} -> {dst}");
        return 0;
    }
}

