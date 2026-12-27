# Among Us · BepInEx 6 on Android (arm64)

把 BepInEx 6（IL2CPP / CoreCLR）移植到 Android 端的 Among Us：**单 APK、免 root、免电脑**，
装好后把 PC 端的插件 dll 丢进 `plugins/` 就能用。

**中文** ｜ [English](#english)

---

## 中文

### 这是什么

Among Us 的 Android 版本体是 IL2CPP + arm64-v8a（Unity 2022.3.62f3，metadata v31；当前适配 2026.12.1 / versionCode 7794）。
本仓库是让它跑 BepInEx 6 的那套"转义层"与注入器的源码：

- 用自写的 `libmain.so` 替换 APK 里的原生库，构造函数里 `dlopen` 原库并 hook `il2cpp_init`，
  再拉起 UnityDoorstop → CoreCLR → BepInEx；
- BepInEx 运行时（core + .NET 运行时）打包进 `assets/bepinex.tar.gz`，首次启动自解包到
  `/storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx`，所以不需要 root、不需要 adb 推文件；
- Il2CppInterop 在 ARM64 上失效的 hook 定位用自写反汇编器接管，PC 端编译的纯 IL 插件
  改个 PE 头就能加载。

> 本仓库**不包含**游戏本体、整合好的 APK 或任何 Among Us 资源文件。请使用你自己购买/拥有的副本。

### 下载

运行时附件在 [Releases](https://github.com/Tenciant450/AmongUs-BepinEx-Android/releases/tag/v1.1.0)：
`BepInEx-arm64-part1-runtime.zip`（core / dotnet11 / clr）与 `BepInEx-arm64-part2-interop.zip`
（interop / unity-libs / game / config / plugins），两卷解压到**同一个** `BepInEx` 目录，
安装步骤见 `Install.txt`。装好整合包的用户不需要这两个 zip，它们只用于手动更新运行时或自己打包。

### 特性

- **单 APK 安装**：不需要 Split 安装器、不需要 root、不需要电脑。
- **免 root 根目录**：`/storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx`。它在应用私有目录里，所以华为/无 GMS 设备用 OurPlay 之类的容器运行时也能直接看到并往里丢插件；只需"所有文件访问权限"。
- **拖 dll 即用**：`plugins/**/*.dll` 在 chainloader 初始化时自动把 `0x8664/0x014C` 的纯 IL
  程序集改成 `0xAA64`（`PluginFixer`），不需要手动改。
- **ARM64 hook 定位**：`Arm64Hooks` 自带 ARM64 线性反汇编（B/BL/B.cond/CBZ/CBNZ/TBZ/TBNZ/RET/BR/BLR），
  用导出桩 + xref 链找到 `Class::FromIl2CppType`、`Class::FromName`、
  `MetadataCache::GetTypeInfoFromTypeDefinitionIndex`；后者还带 24 字节函数头指纹扫描，
  游戏更新导致偏移变化时能自己重新定位。
- **SAF 文件对话框**：插件的"另存为 / 选择文件"通过 `libsaf.so`（JNI）→ `DexClassLoader` →
  `android.app.Fragment` 拉起系统 SAF，结果经文件回传给 C# 的 `Saf.Tick()` 轮询。

### 限制（重要）

- 只支持 **arm64-v8a**，minSdk 26。
- 只支持 **纯托管 IL** 插件；BepInEx 5（Mono）插件、带 x64 原生 dll 或混合模式程序集不行。
- `GenericMethod::GetMethod`（两个变体）和 `Class::GetFieldDefaultValue` 三个 hook 目前是跳过的，
  依赖"泛型方法解析 / 注入枚举默认值"的插件可能行为不完整。
- `MetadataCache::GetTypeInfoFromTypeDefinitionIndex` 的已知偏移是 `0x1B210D4`
  （带指纹校验和扫描回退），换游戏版本时建议看 `arm64hook.log` 里的 `delta=`。
- 改装包签名变了：Play 商店账号联动、内购、星星购买不可用（`Account Error` / `PurchasingUnavailable`）。

### 工作原理

```
libmain.so (替换 APK 原生库)
  └─ JNI_OnLoad → dlopen 真正的 libmain.so
  └─ Dobby inline hook il2cpp_init
        └─ my_il2cpp_init
             ├─ resolve_root(): getExternalFilesDir()/.BepInEx → /storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx → /storage/emulated/0/.BepInEx
             ├─ ensure_payload(): assets/bepinex.tar.gz 解包
             ├─ 设 BEPINEX_ROOT / DOORSTOP_* / MONOMOD_DMD_TYPE=cecil / DOTNET_EnableWriteXorExecute=0
             └─ Doorstop → hostfxr → CoreCLR → BepInEx.Unity.IL2CPP
                   └─ IL2CPPChainloader.Initialize
                        ├─ PluginFixer.FixAll()           // 自动修 PE 架构
                        └─ Il2CppInterop.Setup()          // 4 个 hook 走 Arm64Hooks 定位
```

`InteropPatch`（Cecil）对 `Il2CppInterop.Runtime.dll` 做的事：`GameAssembly*` → `libil2cpp.so`、
`Single` → `First`、把 `Setup()` 里两个 GenericMethod hook 和 GetFieldDefaultValue hook 的
`callvirt ApplyHook()` 改成 `pop`（保持栈平衡）、把 4 个 `FindTargetMethod` 整体重写成
`call BepInEx.AndroidShim.Arm64Hooks.*; ret`。

### 从源码构建

需要：Windows、.NET 8 SDK、Android NDK r26d、JDK 17+、Android SDK build-tools、一个自己的签名 keystore。

1. 自备 Among Us 的 `base.apk`、`split_config.arm64_v8a.apk`、`split_UnityDataAssetPack.apk`。
2. 构建 BepInEx 6 的 `Unity.IL2CPP` 版本和 `microsoft.netcore.app.runtime.android-arm64`，
   整理成 `BepInEx/core` + `dotnet11/`。
3. 编译补丁工具（把 `<HintPath>` 改成你自己的 interop 目录）：
   ```
   dotnet build src/InteropPatch -c Release
   dotnet build src/PluginPatch -c Release
   dotnet build src/AndroidShim -c Release
   ```
4. 打补丁：
   ```
   InteropPatch <原始 Il2CppInterop.Runtime.dll> <输出> BepInEx.Unity.IL2CPP.dll <输出2>
   PluginPatch  <原始插件.dll> <输出> /system/bin/Neon-Data /storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx/Neon-Data <interop目录>
   ```
5. 编 `libmain.so`：
   ```
   ndk-build -C src/native/loader NDK_PROJECT_PATH=. APP_BUILD_SCRIPT=jni/Android.mk APP_APPLICATION_MK=jni/Application.mk
   ```
   （`main_stub.cpp` 里按需改 `BEPINEX_GAME_ASSEMBLY_PATH`、Unity 版本等环境变量。）
6. 把 `BepInEx/{core,dotnet11,plugins,interop,game,config,unity-libs}` 打成 `assets/bepinex.tar.gz`
   （压缩包顶层必须是 `BepInEx/`）。
7. 合并 split 进 base、替换 `lib/arm64-v8a/libmain.so`、`zipalign -p 4`、`apksigner sign`，安装。
8. 首次启动后给"所有文件访问权限"，再重启游戏。

### 目录

```
src/AndroidShim/     BepInEx.AndroidShim.dll：Arm64Hooks / PluginFixer / Saf / NeonSaf
src/InteropPatch/    Cecil 工具：修补 Il2CppInterop.Runtime.dll 与 IL2CPP chainloader
src/PluginPatch/     Cecil 工具：改写插件里的路径 getter、接 SAF、修 PE
src/native/loader/   libmain.so 注入 stub（Dobby + Doorstop + CoreCLR）
src/native/saf/      libsaf.so：JNI 取 Activity、DexClassLoader 加载 SafBridge
src/java/            SafBridge.java：SAF Fragment，结果写文件
```

### 日志

```
/storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx/LogOutput.log    BepInEx 与插件
/storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx/boot.log         注入 / CLR
/storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx/arm64hook.log    转义层 / SAF / PE 修复
```

### 容器环境（OurPlay 等，无 GMS 设备）

华为这类没有 GMS 的机器通常靠 OurPlay（`com.excean.splay`）跑游戏。容器会把
`getExternalFilesDir()` 重定向到宿主，所以真实的插件目录变成：

```
/storage/emulated/0/Android/data/com.excean.splay/gameplugins/com.innersloth.spacemafia/files/.BepInEx/plugins/
```

判断依据：游戏自己写的 `player.amogus`、`settings.amogus`、`regionInfo.json` 就在那个 `files/` 里，
而 `persistentDataPath` 在 Android 上等于 `getExternalFilesDir(null)`，所以 `.BepInEx` 必然建在同一层。

步骤：

1. **先把改装包装进容器并启动一次**，等它自解包完成，`files/` 下出现 `.BepInEx/` 和 `boot.log`。
2. 再用能读写 `Android/data` 的工具（MT 管理器 + SAF 授权、或容器自带的文件入口）把 dll 丢进 `plugins/`。
3. 重启游戏，`LogOutput.log` 出现 `Chainloader startup complete` 即成功。

排障顺序：

- `files/` 下没有 `.BepInEx` → stub 没跑起来，先确认装的是改装包而不是商店原版。
- 有 `.BepInEx` 但没有 `LogOutput.log` → 注入成功、卡在解包或根目录判定，看 `boot.log` 的 `external candidate:` 行。
- `boot.log` 也没有 → `JNI_OnLoad` 没进，容器的虚拟加载器可能没走正常 `dlopen` 路径。

注意 `/storage/emulated/0/.com.excean.splay`（带点，隐藏）是容器的虚拟 sdcard 根，只有 `apk/`、`extra/`、`game_res/`，
不是插件目录；`extra/<包名>/` 通常为空，别往那儿放。

### 声明

仅用于学习和自己设备的 Mod 开发。请勿分发游戏本体或整合包；使用前请确认符合游戏的
服务条款与当地法律。代码以 LGPL-2.1 许可发布（与上游 BepInEx 保持一致），与 Innersloth、BepInEx 团队无隶属关系。

---

## English

### What is this

Among Us on Android is IL2CPP + arm64-v8a (Unity 2022.3.62f3, metadata v31; currently targeting 2026.12.1 / versionCode 7794). This repo contains
the "translation layer" and injector that make BepInEx 6 run on it:

- A custom `libmain.so` replaces the game's native lib, `dlopen`s the real one, hooks
  `il2cpp_init` with Dobby, then boots UnityDoorstop → CoreCLR → BepInEx.
- The BepInEx runtime (`core` + .NET runtime) ships inside `assets/bepinex.tar.gz` and is
  extracted on first launch to `/storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx` — no root, no adb push.
- Il2CppInterop's x86-pattern hooks are replaced by an ARM64 disassembler, and plain-IL plugins
  built for PC are auto-converted (PE machine) so they load as-is.

> This repo does **not** ship the game, a prebuilt all-in-one APK, or any Among Us assets.
> Use your own copy.

### Features

- **Single APK**, no split installer, no root, no PC required.
- Root at `/storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx` (app-private dir, visible from container runtimes such as OurPlay on GMS-less Huawei devices; only needs "All files access").
- **Drop-in plugins**: `PluginFixer` rewrites PE machine `0x8664/0x014C` → `0xAA64` for IL-only
  assemblies during chainloader init.
- **ARM64 hook location**: `Arm64Hooks` decodes B/BL/B.cond/CBZ/CBNZ/TBZ/TBNZ/RET/BR/BLR, follows
  export thunks and xrefs to find `Class::FromIl2CppType`, `Class::FromName` and
  `MetadataCache::GetTypeInfoFromTypeDefinitionIndex`; the last one also has a 24-byte function-head
  signature scan so a game update that moves the offset can be handled automatically.
- **SAF dialogs**: plugin "Save as / Open" goes through `libsaf.so` (JNI) → `DexClassLoader` →
  `android.app.Fragment`, result is written to a file and polled by `Saf.Tick()`.

### Limitations

- arm64-v8a only, minSdk 26.
- IL-only managed plugins only. BepInEx 5 (Mono) plugins and plugins with x64 native deps won't load.
- `GenericMethod::GetMethod` (both variants) and `Class::GetFieldDefaultValue` hooks are skipped;
  plugins relying on generic method resolution or injected-enum defaults may misbehave.
- Known offset for `GetTypeInfoFromTypeDefinitionIndex` is `0x1B210D4` (signature-checked with scan
  fallback). Check `delta=` in `arm64hook.log` after a game update.
- Re-signed APK: Play Store account linking, IAP and star purchases are unavailable.

### Build

Requirements: Windows, .NET 8 SDK, Android NDK r26d, JDK 17+, Android SDK build-tools, your own keystore.

1. Prepare `base.apk`, `split_config.arm64_v8a.apk`, `split_UnityDataAssetPack.apk` from your own copy.
2. Build BepInEx 6 `Unity.IL2CPP` plus `microsoft.netcore.app.runtime.android-arm64` into
   `BepInEx/core` and `dotnet11/`.
3. Build the tools (adjust `<HintPath>` to your interop folder):
   ```
   dotnet build src/InteropPatch -c Release
   dotnet build src/PluginPatch -c Release
   dotnet build src/AndroidShim -c Release
   ```
4. Patch:
   ```
   InteropPatch <Il2CppInterop.Runtime.dll> <out> BepInEx.Unity.IL2CPP.dll <out2>
   PluginPatch  <plugin.dll> <out> /system/bin/Neon-Data /storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx/Neon-Data <interop>
   ```
5. Build the loader:
   ```
   ndk-build -C src/native/loader NDK_PROJECT_PATH=. APP_BUILD_SCRIPT=jni/Android.mk APP_APPLICATION_MK=jni/Application.mk
   ```
6. Pack `BepInEx/{core,dotnet11,plugins,interop,game,config,unity-libs}` into `assets/bepinex.tar.gz`
   (the archive root must be `BepInEx/`).
7. Merge splits into base, replace `lib/arm64-v8a/libmain.so`, `zipalign -p 4`, `apksigner sign`, install.
8. On first launch grant "All files access", then restart the game.

### Layout

```
src/AndroidShim/     BepInEx.AndroidShim.dll: Arm64Hooks / PluginFixer / Saf / NeonSaf
src/InteropPatch/    Cecil tool: patches Il2CppInterop.Runtime.dll and the IL2CPP chainloader
src/PluginPatch/     Cecil tool: rewrites path getters, wires SAF, fixes PE machine
src/native/loader/   libmain.so stub (Dobby + Doorstop + CoreCLR)
src/native/saf/      libsaf.so: JNI activity lookup + DexClassLoader for SafBridge
src/java/            SafBridge.java: SAF fragment, writes the result to a file
```

### Logs

```
/storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx/LogOutput.log    BepInEx + plugins
/storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx/boot.log         injection / CLR bootstrap
/storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx/arm64hook.log    translation layer / SAF / PE fixes
```

### Container runtimes (OurPlay and similar, no-GMS devices)

On devices without GMS, the game usually runs inside a container such as OurPlay
(`com.excean.splay`). The container redirects `getExternalFilesDir()` to the host, so the real
plugin folder is:

```
/storage/emulated/0/Android/data/com.excean.splay/gameplugins/com.innersloth.spacemafia/files/.BepInEx/plugins/
```

How to tell: the game's own `player.amogus`, `settings.amogus` and `regionInfo.json` live in that
`files/` folder, and on Android `persistentDataPath` equals `getExternalFilesDir(null)`, so
`.BepInEx` is always created next to them.

1. Install the patched APK **inside the container and launch it once**, let the payload unpack.
2. Then copy plugins into `plugins/` with a tool that can write `Android/data` (MT Manager with SAF
   grant, or the container's own file browser).
3. Relaunch; `LogOutput.log` should end with `Chainloader startup complete`.

Diagnostics: no `.BepInEx` means the stub never ran (check you installed the patched build); no
`LogOutput.log` but a `boot.log` means injection worked and it failed during unpack or root
resolution — read the `external candidate:` line; no `boot.log` at all means `JNI_OnLoad` was never
reached.

Note: `/storage/emulated/0/.com.excean.splay` (leading dot, hidden) is the container's virtual sdcard
root and only holds `apk/`, `extra/`, `game_res/` — it is not the plugin folder.

### Legal

For learning and modding your own device only. Do not redistribute the game or bundled APKs.
Check the game's Terms of Service and your local law before use. Code is LGPL-2.1 licensed (matching upstream BepInEx); not
affiliated with Innersloth or the BepInEx team.
