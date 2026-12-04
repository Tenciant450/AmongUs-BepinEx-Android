using System;
using System.IO;
using System.Reflection;

namespace BepInEx.AndroidShim
{
    /// <summary>
    /// NeonAU 房间预设的 Android 版另存为/读取（SAF），通过反射调用插件本身的 RoomPreset/GameApi。
    /// </summary>
    public static class NeonSaf
    {
        const string AsmName = "NeonAU-CheatEnder";

        static Type T(string name) => Type.GetType($"NeonAU.CheatEnder.{name}, {AsmName}", false);

        static object Prop(Type t, string name) =>
            t?.GetProperty(name, BindingFlags.Public | BindingFlags.Static)?.GetValue(null);

        public static void SavePreset()
        {
            try
            {
                var rp = T("RoomPreset");
                if (rp == null) { Notice("[NeonAU] 找不到 RoomPreset"); return; }
                var dir = (string)Prop(rp, "DirectoryPath");
                Directory.CreateDirectory(dir);
                var def = (string)Prop(rp, "DefaultSavePath");
                var name = string.IsNullOrEmpty(def) ? "preset.json" : Path.GetFileName(def);
                var resultFile = Path.Combine(dir, ".saf_pick.tmp");

                Saf.Pick("save", name, resultFile, uri =>
                {
                    if (string.IsNullOrEmpty(uri)) return;
                    if (uri.StartsWith("ERR:")) { Notice("[NeonAU] 另存为失败：" + uri.Substring(4)); return; }
                    var path = ToPath(uri);
                    if (path == null) { Notice("[NeonAU] 只支持本机存储位置"); return; }
                    var msg = Call(rp, "TrySave", path);
                    Notice("[NeonAU] " + msg);
                });
            }
            catch (Exception e) { Notice("[NeonAU] 保存异常：" + e.Message); }
        }

        public static void LoadPreset()
        {
            try
            {
                var rp = T("RoomPreset");
                if (rp == null) { Notice("[NeonAU] 找不到 RoomPreset"); return; }
                var dir = (string)Prop(rp, "DirectoryPath");
                var resultFile = Path.Combine(dir, ".saf_pick.tmp");

                Saf.Pick("open", "preset.json", resultFile, uri =>
                {
                    if (string.IsNullOrEmpty(uri)) return;
                    if (uri.StartsWith("ERR:")) { Notice("[NeonAU] 选择文件失败：" + uri.Substring(4)); return; }
                    var path = ToPath(uri);
                    if (path == null) { Notice("[NeonAU] 只支持本机存储位置"); return; }
                    var msg = Call(rp, "TryLoad", path);
                    Notice("[NeonAU] " + msg);
                });
            }
            catch (Exception e) { Notice("[NeonAU] 读取异常：" + e.Message); }
        }

        static string Call(Type rp, string method, string path)
        {
            var m = rp.GetMethod(method, BindingFlags.Public | BindingFlags.Static, null,
                new[] { typeof(string), typeof(string).MakeByRefType() }, null);
            if (m == null) return method + " 不存在";
            var args = new object[] { path, null };
            m.Invoke(null, args);
            return (string)args[1] ?? "";
        }

        static void Notice(string s)
        {
            try
            {
                T("GameApi")?.GetMethod("ShowDisconnectNotice", new[] { typeof(string) })
                    ?.Invoke(null, new object[] { s });
            }
            catch { }
        }

        static string ToPath(string uri)
        {
            try
            {
                if (uri.StartsWith("file://")) return new Uri(uri).LocalPath;
                var decoded = Uri.UnescapeDataString(uri);
                int i = decoded.IndexOf("/document/", StringComparison.Ordinal);
                if (i < 0) i = decoded.IndexOf("/tree/", StringComparison.Ordinal);
                if (i < 0) return null;
                var id = decoded.Substring(i + (decoded.Substring(i).StartsWith("/tree/") ? 6 : 10));
                if (id.StartsWith("primary:")) return "/storage/emulated/0/" + id.Substring("primary:".Length);
                if (id.StartsWith("raw:")) return id.Substring(4);
                return null;
            }
            catch { return null; }
        }
    }
}
