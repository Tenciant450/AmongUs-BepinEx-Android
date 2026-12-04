using System;
using System.IO;

namespace BepInEx.AndroidShim
{
    /// <summary>
    /// 让 PC 端编译的插件 dll 能在 arm64 Android 上直接加载：
    /// 把 PE 头 Machine 从 x64/x86 改成 ARM64（仅对纯 IL 程序集有意义）
    /// </summary>
    public static class PluginFixer
    {
        public static void FixAll()
        {
            try
            {
                var root = Environment.GetEnvironmentVariable("BEPINEX_ROOT");
                if (string.IsNullOrEmpty(root)) root = "/storage/emulated/0/.BepInEx";
                var dir = Path.Combine(root, "plugins");
                if (!Directory.Exists(dir)) { Log("no plugins dir"); return; }
                int total = 0, patched = 0, arm = 0, native = 0, bad = 0;
                foreach (var f in Directory.GetFiles(dir, "*.dll", SearchOption.AllDirectories))
                {
                    total++;
                    switch (FixOne(f))
                    {
                        case Result.Patched: patched++; break;
                        case Result.AlreadyArm: arm++; break;
                        case Result.Native: native++; break;
                        case Result.NotManaged: bad++; break;
                    }
                }
                Log($"scan done: total={total} patched={patched} alreadyArm64={arm} nativeOrMixed={native} notManaged={bad}");
            }
            catch (Exception e)
            {
                Log("FixAll failed: " + e.Message);
            }
        }

        enum Result { Patched, AlreadyArm, Native, NotManaged, Ignored }

        static Result FixOne(string path)
        {
            try
            {
                var b = File.ReadAllBytes(path);
                if (b.Length < 0x100 || b[0] != 'M' || b[1] != 'Z')
                {
                    Log($"not a PE, skip: {Path.GetFileName(path)}");
                    return Result.NotManaged;
                }
                int pe = BitConverter.ToInt32(b, 0x3C);
                if (pe <= 0 || pe + 0x60 > b.Length) return Result.Ignored;
                ushort machine = BitConverter.ToUInt16(b, pe + 4);
                if (machine == 0xAA64) return Result.AlreadyArm;
                if (machine != 0x8664 && machine != 0x014C) return Result.Ignored;

                // 必须是纯 IL 程序集（COR20 Flags & ILONLY）
                if (!IsIlOnly(b, pe)) { Log($"skip native/mixed: {Path.GetFileName(path)}"); return Result.Native; }

                b[pe + 4] = 0x64;
                b[pe + 5] = 0xAA;
                File.WriteAllBytes(path, b);
                Log($"patched PE machine 0x{machine:X4}->0xAA64: {Path.GetFileName(path)}");
                return Result.Patched;
            }
            catch (Exception e)
            {
                Log($"FixOne {Path.GetFileName(path)} failed: {e.Message}");
                return Result.Ignored;
            }
        }

        static bool IsIlOnly(byte[] b, int pe)
        {
            try
            {
                int opt = pe + 24;
                ushort magic = BitConverter.ToUInt16(b, opt);
                int dd = opt + (magic == 0x20B ? 112 : 96);
                int cor20 = dd + 14 * 8;
                int rva = BitConverter.ToInt32(b, cor20);
                if (rva == 0) return false;
                int off = RvaToOffset(b, pe, rva);
                if (off <= 0) return false;
                int flags = BitConverter.ToInt32(b, off + 16);
                return (flags & 1) != 0;
            }
            catch { return false; }
        }

        static int RvaToOffset(byte[] b, int pe, int rva)
        {
            int nsec = BitConverter.ToUInt16(b, pe + 6);
            int optSize = BitConverter.ToUInt16(b, pe + 20);
            int sec = pe + 24 + optSize;
            for (int i = 0; i < nsec; i++)
            {
                int s = sec + i * 40;
                int va = BitConverter.ToInt32(b, s + 12);
                int size = BitConverter.ToInt32(b, s + 8);
                int raw = BitConverter.ToInt32(b, s + 20);
                if (rva >= va && rva < va + size) return raw + (rva - va);
            }
            return rva;
        }

        static readonly string LogPath = "/storage/emulated/0/.BepInEx/arm64hook.log";
        static void Log(string s)
        {
            try { File.AppendAllText(LogPath, DateTime.Now.ToString("HH:mm:ss.fff ") + "[PluginFixer] " + s + "\n"); } catch { }
        }
    }
}
