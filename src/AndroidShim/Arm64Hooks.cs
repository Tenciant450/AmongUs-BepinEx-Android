using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;

namespace BepInEx.AndroidShim
{
    /// <summary>
    /// ARM64 版的 Il2CppInterop hook 目标定位（替代 x86 特征码/xref 扫描）
    /// </summary>
    public static class Arm64Hooks
    {
        static readonly string LogPath = "/storage/emulated/0/.BepInEx/arm64hook.log";
        static IntPtr _base;
        static IntPtr _handle;

        static void Log(string s)
        {
            try { File.AppendAllText(LogPath, DateTime.Now.ToString("HH:mm:ss.fff ") + s + "\n"); } catch { }
        }

        static IntPtr Base
        {
            get
            {
                if (_base != IntPtr.Zero) return _base;
                foreach (ProcessModule m in Process.GetCurrentProcess().Modules)
                    if (m.ModuleName == "libil2cpp.so") { _base = m.BaseAddress; break; }
                Log($"libil2cpp base=0x{_base.ToInt64():X}");
                return _base;
            }
        }

        static IntPtr Export(string name)
        {
            if (_handle == IntPtr.Zero) _handle = NativeLibrary.Load("libil2cpp.so");
            if (!NativeLibrary.TryGetExport(_handle, name, out var p))
                throw new EntryPointNotFoundException(name);
            Log($"export {name}=0x{p.ToInt64():X}");
            return p;
        }

        // ---------- ARM64 线性反汇编：收集函数开头的 B/BL 目标 ----------
        public static List<IntPtr> JumpTargets(IntPtr code, bool ignoreRetn = false)
        {
            var list = new List<IntPtr>();
            bool firstFlow = true;
            for (int i = 0; i < 256; i++)
            {
                int ins = Marshal.ReadInt32(code, i * 4);
                if (ins == 0) break;

                uint u = (uint)ins;

                // RET
                if ((u & 0xFFFFFC1Fu) == 0xD65F0000u)
                {
                    if (!ignoreRetn) break;
                    firstFlow = false;
                    continue;
                }
                // BR / BLR：无法解析，停止
                if ((u & 0xFFFFFC1Fu) == 0xD61F0000u || (u & 0xFFFFFC1Fu) == 0xD63F0000u)
                    break;

                bool isCall = (u & 0xFC000000u) == 0x94000000u; // BL
                bool isB = (u & 0xFC000000u) == 0x14000000u;    // B
                if (isCall || isB)
                {
                    long imm = (int)(u << 6) >> 6; // sign-extend 26 bit
                    long target = code.ToInt64() + (long)i * 4 + imm * 4;
                    list.Add(new IntPtr(target));
                    if (isB && firstFlow) break;
                    firstFlow = false;
                    continue;
                }

                // B.cond / CBZ / CBNZ / TBZ / TBNZ：条件跳转，不收集
                bool cond = (u & 0xFF000010u) == 0x54000000u
                         || (u & 0x7E000000u) == 0x34000000u
                         || (u & 0x7E000000u) == 0x36000000u;
                if (cond) { firstFlow = false; continue; }
            }
            return list;
        }

        // 若目标本身是 b 跳板，跟到真正的函数体
        static IntPtr FollowThunk(IntPtr p)
        {
            for (int i = 0; i < 8 && p != IntPtr.Zero; i++)
            {
                uint u = (uint)Marshal.ReadInt32(p);
                if ((u & 0xFC000000u) != 0x14000000u) break;
                long imm = (int)(u << 6) >> 6;
                var next = new IntPtr(p.ToInt64() + imm * 4);
                Log($"thunk 0x{p.ToInt64():X} -> 0x{next.ToInt64():X}");
                p = next;
            }
            return p;
        }

        // ---------- 各 hook ----------
        public static IntPtr FindFromIl2CppType()
        {
            try
            {
                var api = Export("il2cpp_class_from_il2cpp_type");
                var t = JumpTargets(api);
                Log($"FromIl2CppType targets=[{string.Join(",", t.Select(x => "0x" + x.ToInt64().ToString("X")))}]");
                return FollowThunk(t.FirstOrDefault());
            }
            catch (Exception e) { Log("FindFromIl2CppType FAILED " + e); return IntPtr.Zero; }
        }

        public static IntPtr FindFromName()
        {
            try
            {
                var api = Export("il2cpp_class_from_name");
                var t = JumpTargets(api);
                Log($"FromName targets=[{string.Join(",", t.Select(x => "0x" + x.ToInt64().ToString("X")))}]");
                return FollowThunk(t.FirstOrDefault());
            }
            catch (Exception e) { Log("FindFromName FAILED " + e); return IntPtr.Zero; }
        }

        // MetadataCache::GetTypeInfoFromTypeDefinitionIndex 的函数头指纹（Unity 2022.3.62f3 / arm64-v8a）
        // FE0F1DF8 str x30,[sp,#-0x30]!  F65701A9 stp x22,x21,[sp,#0x10] ...
        static readonly byte[] GetTypeInfoSig =
        {
            0xFE, 0x0F, 0x1D, 0xF8, 0xF6, 0x57, 0x01, 0xA9,
            0xF4, 0x4F, 0x02, 0xA9, 0xC8, 0x72, 0x01, 0xD0,
            0x15, 0xA1, 0x42, 0xF9, 0xB4, 0xDA, 0x60, 0xF8,
        };

        static bool SigMatch(IntPtr p)
        {
            for (int i = 0; i < GetTypeInfoSig.Length; i++)
                if (Marshal.ReadByte(p, i) != GetTypeInfoSig[i]) return false;
            return true;
        }

        /// <summary>libil2cpp.so 的可执行映射区间（maps 里的 r-xp），只在真实映射内扫描，避免空洞 SIGSEGV</summary>
        static List<long[]> ExecRanges()
        {
            var list = new List<long[]>();
            try
            {
                foreach (var line in File.ReadAllLines("/proc/self/maps"))
                {
                    if (line.IndexOf("libil2cpp.so", StringComparison.Ordinal) < 0) continue;
                    int sp = line.IndexOf(' ');
                    if (sp < 0 || line.Length < sp + 5) continue;
                    var perms = line.Substring(sp + 1, 4);
                    if (!perms.StartsWith("r-x")) continue;
                    var range = line.Substring(0, sp).Split('-');
                    list.Add(new[] { Convert.ToInt64(range[0], 16), Convert.ToInt64(range[1], 16) });
                }
            }
            catch (Exception ex) { Log("ExecRanges failed " + ex.Message); }
            return list;
        }

        /// <summary>整模块扫描函数头指纹，用于游戏更新后偏移变化时自动定位</summary>
        static IntPtr ScanGetTypeInfo()
        {
            var ranges = ExecRanges();
            long total = 0;
            foreach (var r in ranges) total += r[1] - r[0];
            Log($"scan ranges={ranges.Count} total=0x{total:X}");
            const int chunk = 64 * 1024, overlap = 64;
            var buf = new byte[chunk + overlap];
            var sig = new ReadOnlySpan<byte>(GetTypeInfoSig);
            foreach (var r in ranges)
            {
                for (long off = r[0]; off < r[1]; off += chunk)
                {
                    int len = (int)Math.Min(chunk + overlap, r[1] - off);
                    Marshal.Copy(new IntPtr(off), buf, 0, len);
                    int idx = new ReadOnlySpan<byte>(buf, 0, len).IndexOf(sig);
                    if (idx >= 0)
                    {
                        var addr = new IntPtr(off + idx);
                        Log($"sig scan hit 0x{addr.ToInt64():X} (delta=0x{addr.ToInt64() - Base.ToInt64():X})");
                        return addr;
                    }
                }
            }
            Log("sig scan miss");
            return IntPtr.Zero;
        }

        public static IntPtr FindGetTypeInfo()
        {
            try
            {
                // 1) 已知偏移 + 函数头指纹双重校验（快路径）
                var known = new IntPtr(Base.ToInt64() + 0x1EC1D98);
                uint pro = (uint)Marshal.ReadInt32(known);
                bool forceScan = File.Exists("/storage/emulated/0/.BepInEx/force_scan");
                bool ok = !forceScan && pro == 0xF81D0FFEu && SigMatch(known);
                Log($"known candidate 0x{known.ToInt64():X} prologue=0x{pro:X8} sig={ok}");
                if (ok) return known;

                // 2) 偏移失效：全模块指纹扫描（游戏更新后仍能命中）
                var scanned = ScanGetTypeInfo();
                if (scanned != IntPtr.Zero) return scanned;
                Log("sig scan missed, fallback to xref chain");

                var api = Export("il2cpp_image_get_class");
                var imageGetType = JumpTargets(api).FirstOrDefault();
                Log($"Image::GetType=0x{imageGetType.ToInt64():X}");
                if (imageGetType == IntPtr.Zero) return IntPtr.Zero;

                var xrefs = JumpTargets(imageGetType);
                Log($"Image::GetType xrefs=[{string.Join(",", xrefs.Select(x => "0x" + x.ToInt64().ToString("X")))}]");
                IntPtr result;
                if (xrefs.Count == 0)
                {
                    result = imageGetType; // 内联
                }
                else
                {
                    result = xrefs[0];
                    if ((result.ToInt64() & 0xF) != 0)
                    {
                        Log("Image::GetType xref 未对齐，尝试 icall 路径（跳过）");
                        return IntPtr.Zero;
                    }
                    if (xrefs.Count > 1)
                    {
                        // metadata v29+：handle 路径
                        var getTypeInfoFromHandle = xrefs.Count == 2 ? xrefs.Last() : xrefs.First();
                        Log($"GetTypeInfoFromHandle=0x{getTypeInfoFromHandle.ToInt64():X}");
                        var handleXrefs = JumpTargets(getTypeInfoFromHandle);
                        Log($"handle xrefs=[{string.Join(",", handleXrefs.Select(x => "0x" + x.ToInt64().ToString("X")))}]");
                        if (handleXrefs.Count != 1)
                        {
                            result = getTypeInfoFromHandle;
                        }
                        else
                        {
                            result = handleXrefs[0];
                            int guard = 0;
                            while (guard++ < 16 && JumpTargets(result).Count == 1)
                                result = JumpTargets(result)[0];
                        }
                    }
                }

                // ELF 中 GetTypeInfoFromHandle 常常是独立跳板，跟随只跳一个目标的转发函数
                for (int guard = 0; guard < 16 && result != IntPtr.Zero; guard++)
                {
                    var tg = JumpTargets(result);
                    if (tg.Count < 2 || tg.Distinct().Count() != 1) break;
                    Log($"relay 0x{result.ToInt64():X} -> 0x{tg[0].ToInt64():X}");
                    result = tg[0];
                }

                result = FollowThunk(result);
                Log($"GetTypeInfoFromTypeDefinitionIndex=0x{result.ToInt64():X}");
                return result;
            }
            catch (Exception e) { Log("FindGetTypeInfo FAILED " + e); return IntPtr.Zero; }
        }

        public static IntPtr FindGetFieldDefaultValue()
        {
            try
            {
                var api = Export("il2cpp_field_static_get_value");
                var staticGetValue = JumpTargets(api).FirstOrDefault();
                Log($"Field::StaticGetValue=0x{staticGetValue.ToInt64():X}");
                if (staticGetValue == IntPtr.Zero) return IntPtr.Zero;

                var targets = JumpTargets(staticGetValue);
                Log($"StaticGetValue targets=[{string.Join(",", targets.Select(x => "0x" + x.ToInt64().ToString("X")))}]");
                if (targets.Count > 4) return targets[targets.Count - 2];

                var internalFn = targets.LastOrDefault();
                if (internalFn == IntPtr.Zero) return IntPtr.Zero;
                var inner = JumpTargets(internalFn);
                Log($"StaticGetValueInternal=0x{internalFn.ToInt64():X} inner=[{string.Join(",", inner.Select(x => "0x" + x.ToInt64().ToString("X")))}]");
                if (inner.Count == 0) return IntPtr.Zero;
                return inner.Count == 3 ? inner.Last() : inner.First();
            }
            catch (Exception e) { Log("FindGetFieldDefaultValue FAILED " + e); return IntPtr.Zero; }
        }
    }
}







