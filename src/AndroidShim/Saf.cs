using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;

namespace BepInEx.AndroidShim
{
    /// <summary>
    /// SAF 选择/另存为：原生 libsaf.so 通过 JNI 拉起 com.neonau.saf.SafBridge（Fragment），
    /// 结果写文件，主线程 Tick() 取回。全程不引用 UnityEngine，避免 Roslyn 在 interop 程序集上崩溃。
    /// </summary>
    public static class Saf
    {
        const string Root = "/storage/emulated/0/.BepInEx";

        static readonly List<Pending> Pendings = new List<Pending>();
        static IntPtr _lib;
        static StartFn _start;

        class Pending
        {
            public string File;
            public Action<string> Done;
            public int Frames;
        }

        delegate int StartFn(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string mode,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string name,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string dexPath);

        static string PrivateDir()
        {
            try
            {
                var cmd = File.ReadAllText("/proc/self/cmdline").TrimEnd('\0');
                int i = cmd.IndexOf(':');
                if (i > 0) cmd = cmd.Substring(0, i);
                var d = "/data/data/" + cmd + "/files";
                Directory.CreateDirectory(d);
                return d;
            }
            catch (Exception e)
            {
                Log("PrivateDir failed " + e.Message);
                return null;
            }
        }

        static bool EnsureNative()
        {
            if (_start != null) return true;
            try
            {
                var dir = PrivateDir();
                if (dir == null) return false;
                var so = Path.Combine(dir, "libsaf.so");
                var jar = Path.Combine(dir, "saf.jar");
                CopyIfNewer(Path.Combine(Root, "core", "libsaf.so"), so);
                CopyIfNewer(Path.Combine(Root, "core", "saf.jar"), jar);

                _lib = NativeLibrary.Load(so);
                var fn = NativeLibrary.GetExport(_lib, "bpx_saf_start");
                _start = Marshal.GetDelegateForFunctionPointer<StartFn>(fn);
                Log("libsaf loaded from " + so);
                return true;
            }
            catch (Exception e)
            {
                Log("EnsureNative failed " + e);
                return false;
            }
        }

        static void CopyIfNewer(string src, string dst)
        {
            if (!File.Exists(src)) return;
            try
            {
                if (File.Exists(dst) && new FileInfo(dst).Length == new FileInfo(src).Length) return;
                File.Copy(src, dst, true);
                Log("copied " + Path.GetFileName(src));
            }
            catch (Exception e) { Log("copy " + src + " failed " + e.Message); }
        }

        public static void Pick(string mode, string name, string resultFile, Action<string> done)
        {
            try
            {
                if (File.Exists(resultFile)) File.Delete(resultFile);
                if (!EnsureNative())
                {
                    done("ERR:libsaf 未加载");
                    return;
                }
                var dex = Path.Combine(PrivateDir(), "saf.jar");
                int rc = _start(mode, name ?? "preset.json", resultFile, dex);
                lock (Pendings) Pendings.Add(new Pending { File = resultFile, Done = done });
                Log("Saf.Pick " + mode + " rc=" + rc);
            }
            catch (Exception e)
            {
                Log("Saf.Pick failed " + e);
                done("ERR:" + e.Message);
            }
        }

        static bool _selfTested;

        /// <summary>每帧调用（主线程）</summary>
        public static void Tick()
        {
            if (Pendings.Count == 0) return;
            List<Pending> snapshot;
            lock (Pendings) snapshot = new List<Pending>(Pendings);
            foreach (var p in snapshot)
            {
                p.Frames++;
                if (p.Frames > 60 * 300)
                {
                    lock (Pendings) Pendings.Remove(p);
                    try { p.Done(null); } catch { }
                    continue;
                }
                if (!File.Exists(p.File)) continue;
                string res = null;
                try { res = File.ReadAllText(p.File); } catch { }
                try { File.Delete(p.File); } catch { }
                lock (Pendings) Pendings.Remove(p);
                Log("Saf result: " + res);
                try { p.Done(res); } catch (Exception e) { Log("Saf done " + e); }
            }
        }

        static readonly string LogPath = Root + "/arm64hook.log";
        static void Log(string s)
        {
            try { File.AppendAllText(LogPath, DateTime.Now.ToString("HH:mm:ss.fff ") + "[Saf] " + s + "\n"); } catch { }
        }
    }
}


