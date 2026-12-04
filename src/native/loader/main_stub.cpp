// libmain.so 替身：Unity 的 System.loadLibrary("main") 会加载本文件。
// 构造函数里把 Doorstop 拉起来并 hook il2cpp_init，JNI_OnLoad 转发给原库。
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <cstdio>
#include <dlfcn.h>
#include <dirent.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <jni.h>
#include <android/log.h>
#include <signal.h>
#include <string>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <ucontext.h>

#define LOGI(...) do { __android_log_print(ANDROID_LOG_INFO, "BepInExLoader", __VA_ARGS__); flog("I", __VA_ARGS__); } while(0)
#define LOGE(...) do { __android_log_print(ANDROID_LOG_ERROR, "BepInExLoader", __VA_ARGS__); flog("E", __VA_ARGS__); } while(0)

static char g_root[512] = "/data/data/com.innersloth.spacemafia/files/BepInEx";
static char g_logpath[512] = "/data/data/com.innersloth.spacemafia/files/boot.log";

static void apply_root(const char *libdir);
static char g_libdir[512] = {0};

static void flog(const char *lvl, const char *fmt, ...) {
    FILE *f = fopen(g_logpath, "a");
    if (!f) f = fopen("/sdcard/Android/data/com.innersloth.spacemafia/files/boot.log", "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(f, "[%s] ", lvl);
    vfprintf(f, fmt, ap);
    fprintf(f, "\n");
    va_end(ap);
    fclose(f);
}

// 调试用：把 SIGILL/SIGSEGV 的出错指令机器码打出来
static int map_of(unsigned long a, char *out, size_t n) {
    FILE *m = fopen("/proc/self/maps", "r");
    if (!m) return 0;
    char ml[512];
    unsigned long lo, hi;
    int found = 0;
    while (fgets(ml, sizeof(ml), m)) {
        if (sscanf(ml, "%lx-%lx", &lo, &hi) == 2 && a >= lo && a < hi) {
            snprintf(out, n, "%s", ml);
            found = 1;
            break;
        }
    }
    fclose(m);
    return found;
}

static void crash_probe(int sig, siginfo_t *si, void *uc) {
    ucontext_t *u = (ucontext_t *)uc;
    unsigned long pc = (unsigned long)u->uc_mcontext.pc;
    unsigned int *p = (unsigned int *)pc;
    char line[512];
    int n = snprintf(line, sizeof(line), "SIG %d addr=%p pc=%p", sig, si->si_addr, (void *)pc);
    for (int i = -6; i < 10; i++)
        n += snprintf(line + n, sizeof(line) - n, " %08x", p[i]);
    flog("E", "%s", line);
    for (int i = 0; i <= 30; i += 2)
        flog("E", "REG x%d=%016lx x%d=%016lx", i, (unsigned long)u->uc_mcontext.regs[i],
             i + 1, (unsigned long)u->uc_mcontext.regs[i + 1]);
    {
        char mm[512];
        if (map_of(pc, mm, sizeof(mm))) flog("E", "MAP %s", mm);
        unsigned long sp = (unsigned long)u->uc_mcontext.sp;
        unsigned long *stk = (unsigned long *)sp;
        int shown = 0;
        for (int i = 0; i < 1024 && shown < 24; i++) {
            unsigned long v = stk[i];
            if (v < 0x1000) continue;
            if (!map_of(v, mm, sizeof(mm))) continue;
            if (!strstr(mm, " xp ")) continue;
            flog("E", "STK +%04x %016lx %s", i * 8, v, strrchr(mm, '/') ? strrchr(mm, '/') : mm);
            shown++;
        }
    }
    _exit(9);
}

static void install_crash_probe() {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crash_probe;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGILL, &sa, nullptr);
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
}

// CoreCLR 的原生库必须放内部存储：Android linker 命名空间不允许从 /storage/emulated/0 dlopen
static const char *g_clrdir = "/data/data/com.innersloth.spacemafia/files/clr";
static void copy_if_missing(const char *src, const char *dst);

typedef int (*il2cpp_init_t)(const char *);
static il2cpp_init_t g_orig_init = nullptr;
static JavaVM *g_vm = nullptr;
static bool g_booted = false;

// ---------------------------------------------------------------------------
// 免 root 自解压：负载以 assets/bepinex.tar.gz 随包分发，首次启动解到 BepInEx 根目录
// ---------------------------------------------------------------------------
#include <zlib.h>
#include <jni.h>
#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>

static bool mkdirs(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) { /* keep going */ }
        *p = '/';
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
    struct stat st;
    return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool dir_writable(const char *path) {
    if (!mkdirs(path)) {
        LOGI("mkdirs failed: %s errno=%d (%s)", path, errno, strerror(errno));
        return false;
    }
    char probe[600];
    snprintf(probe, sizeof(probe), "%s/.wtest", path);
    int fd = open(probe, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        LOGI("write probe failed: %s errno=%d (%s)", probe, errno, strerror(errno));
        return false;
    }
    close(fd);
    unlink(probe);
    return true;
}

static void pick_root() {
    const char *cands[] = {
        "/storage/emulated/0/.BepInEx",
        "/storage/emulated/0/Android/data/com.innersloth.spacemafia/files/.BepInEx",
        "/data/data/com.innersloth.spacemafia/files/BepInEx",
    };
    for (size_t i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
        if (dir_writable(cands[i])) {
            snprintf(g_root, sizeof(g_root), "%s", cands[i]);
            snprintf(g_logpath, sizeof(g_logpath), "%s/boot.log", g_root);
            LOGI("root selected: %s", g_root);
            return;
        }
        LOGI("root not writable: %s", cands[i]);
    }
    LOGI("root fallback: %s", g_root);
}

// --- 极简 tar 解包（配合 gzip 流） ---
struct TarCtx {
    char root[512];
    int fd = -1;
    long long dataLeft = 0;     // 还要写入文件的字节
    long long blockLeft = 0;    // 含 padding 的块内剩余
    int hdrFill = 0;
    unsigned char hdr[512];
    char pendingName[512] = {0};
    bool wantLongName = false;
    int files = 0;
    int dirs = 0;
};

static void tar_close_file(TarCtx *t) {
    if (t->fd >= 0) { close(t->fd); t->fd = -1; }
}

static void tar_begin_entry(TarCtx *t, const unsigned char *h) {
    char name[256];
    memset(name, 0, sizeof(name));
    memcpy(name, h, 100);
    if (t->pendingName[0]) {
        snprintf(name, sizeof(name), "%s", t->pendingName);
        t->pendingName[0] = 0;
    }
    char sizeBuf[16];
    memset(sizeBuf, 0, sizeof(sizeBuf));
    memcpy(sizeBuf, h + 124, 12);
    long long size = strtoll(sizeBuf, nullptr, 8);
    if (size < 0) size = 0;
    long long blocks = ((size + 511) / 512) * 512;
    char type = (char)h[156];
    int mode = (int)strtol((const char *)h + 100, nullptr, 8);
    if (mode <= 0) mode = 0644;

    const char *rel = name;
    if (strncmp(rel, "BepInEx/", 8) == 0) rel += 8;
    if (rel[0] == 0) { t->dataLeft = 0; t->blockLeft = 0; return; }

    if (type == 'L') {  // GNU long name：下一段数据就是长文件名
        t->wantLongName = true;
        t->dataLeft = size;
        t->blockLeft = blocks;
        return;
    }
    if (type == 'x' || type == 'g' || type == 'K') {  // pax / global header：跳过
        t->dataLeft = 0; t->blockLeft = blocks;
        return;
    }

    char full[1024];
    snprintf(full, sizeof(full), "%s/%s", t->root, rel);

    if (type == '5') {
        mkdirs(full);
        t->dirs++;
        t->dataLeft = 0;
        t->blockLeft = blocks;
        return;
    }
    if (type == '0' || type == 0 || type == '7') {
        char *slash = strrchr(full, '/');
        if (slash) { *slash = 0; mkdirs(full); *slash = '/'; }
        t->fd = open(full, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (t->fd >= 0) t->files++;
        t->dataLeft = size;
        t->blockLeft = blocks;
        return;
    }
    // 符号链接等一律跳过
    t->dataLeft = 0;
    t->blockLeft = blocks;
}

static void tar_feed(TarCtx *t, const unsigned char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        if (t->blockLeft > 0 || t->dataLeft > 0) {
            size_t n = (size_t)len - off;
            if (t->dataLeft > 0) {
                size_t w = (size_t)(t->dataLeft < (long long)n ? t->dataLeft : (long long)n);
                if (t->wantLongName) {
                    size_t cur = strlen(t->pendingName);
                    if (cur + w >= sizeof(t->pendingName)) w = sizeof(t->pendingName) - cur - 1;
                    memcpy(t->pendingName + cur, buf + off, w);
                    t->pendingName[cur + w] = 0;
                } else if (t->fd >= 0) {
                    size_t done = 0;
                    while (done < w) {
                        ssize_t r = write(t->fd, buf + off + done, w - done);
                        if (r <= 0) break;
                        done += (size_t)r;
                    }
                }
                t->dataLeft -= (long long)w;
                t->blockLeft -= (long long)w;
                off += w;
                if (t->dataLeft == 0 && !t->wantLongName) tar_close_file(t);
                if (t->dataLeft == 0) t->wantLongName = false;
                continue;
            }
            // padding
            size_t w = (size_t)(t->blockLeft < (long long)n ? t->blockLeft : (long long)n);
            t->blockLeft -= (long long)w;
            off += w;
            continue;
        }
        // 读 header
        size_t need = 512 - (size_t)t->hdrFill;
        size_t w = len - off < need ? len - off : need;
        memcpy(t->hdr + t->hdrFill, buf + off, w);
        t->hdrFill += (int)w;
        off += w;
        if (t->hdrFill == 512) {
            t->hdrFill = 0;
            bool zero = true;
            for (int i = 0; i < 512; i++) if (t->hdr[i]) { zero = false; break; }
            if (!zero) tar_begin_entry(t, t->hdr);
        }
    }
}

// ---------------------------------------------------------------------------
// 直接从 base.apk 里读 assets/bepinex.tar.gz：不依赖 Application/AssetManager，
// 首启（Activity 还没 attach）也能解压。
// ---------------------------------------------------------------------------
static char g_apk[600] = {0};

static uint16_t rd16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool zip_locate(const char *apk, const char *want, uint32_t *method, uint64_t *compSize, uint64_t *dataOff) {
    FILE *f = fopen(apk, "rb");
    if (!f) { LOGE("open apk failed: %s", apk); return false; }
    if (fseeko(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long long fsz = (long long)ftello(f);
    if (fsz <= 22) { fclose(f); return false; }
    long long tailLen = fsz > 66000 ? 66000 : fsz;
    unsigned char *tail = (unsigned char *)malloc((size_t)tailLen);
    if (!tail) { fclose(f); return false; }
    fseeko(f, fsz - tailLen, SEEK_SET);
    size_t got = fread(tail, 1, (size_t)tailLen, f);
    long long eocd = -1;
    for (long long i = (long long)got - 22; i >= 0; --i) {
        if (tail[i] == 0x50 && tail[i + 1] == 0x4b && tail[i + 2] == 0x05 && tail[i + 3] == 0x06) { eocd = i; break; }
    }
    if (eocd < 0) { free(tail); fclose(f); return false; }
    uint32_t cdCount = rd16(tail + eocd + 10);
    uint32_t cdSize = rd32(tail + eocd + 12);
    uint32_t cdOff = rd32(tail + eocd + 16);
    free(tail);
    if (!cdSize) { fclose(f); return false; }
    unsigned char *cd = (unsigned char *)malloc(cdSize);
    if (!cd) { fclose(f); return false; }
    fseeko(f, cdOff, SEEK_SET);
    if (fread(cd, 1, cdSize, f) != cdSize) { free(cd); fclose(f); return false; }

    bool found = false;
    size_t pos = 0;
    for (uint32_t i = 0; i < cdCount && pos + 46 < cdSize; i++) {
        if (rd32(cd + pos) != 0x02014b50) break;
        uint32_t nameLen = rd16(cd + pos + 28);
        uint32_t extraLen = rd16(cd + pos + 30);
        uint32_t cmtLen = rd16(cd + pos + 32);
        if (pos + 46 + nameLen > cdSize) break;
        if (nameLen == strlen(want) && memcmp(cd + pos + 46, want, nameLen) == 0) {
            *method = rd16(cd + pos + 10);
            *compSize = rd32(cd + pos + 20);
            uint32_t localOff = rd32(cd + pos + 42);
            // 读 local header 求数据起点
            unsigned char lh[30];
            fseeko(f, localOff, SEEK_SET);
            if (fread(lh, 1, 30, f) == 30 && rd32(lh) == 0x04034b50) {
                *dataOff = (uint64_t)localOff + 30 + rd16(lh + 26) + rd16(lh + 28);
                found = true;
            }
            break;
        }
        pos += 46 + nameLen + extraLen + cmtLen;
    }
    free(cd);
    fclose(f);
    return found;
}

static bool extract_payload_apk() {
    if (!g_apk[0]) return false;
    uint32_t method = 0;
    uint64_t compSize = 0, dataOff = 0;
    if (!zip_locate(g_apk, "assets/bepinex.tar.gz", &method, &compSize, &dataOff)) {
        LOGE("zip_locate failed in %s", g_apk);
        return false;
    }
    LOGI("apk payload: method=%u comp=%llu off=%llu", method, (unsigned long long)compSize, (unsigned long long)dataOff);

    unsigned char *inBuf = (unsigned char *)malloc(1 << 16);
    unsigned char *outBuf = (unsigned char *)malloc(1 << 16);
    if (!inBuf || !outBuf) { free(inBuf); free(outBuf); return false; }

    // 第一步：把 zip 条目还原成 .tar.gz 落到临时文件（stored 直接拷贝，deflate 先 raw inflate）
    char tmpPath[700];
    snprintf(tmpPath, sizeof(tmpPath), "%s/.payload.tmp", g_root);
    mkdirs(g_root);
    bool firstOk = false;
    FILE *fin = fopen(g_apk, "rb");
    FILE *ftmp = fopen(tmpPath, "wb");
    if (fin && ftmp) {
        fseeko(fin, (off_t)dataOff, SEEK_SET);
        if (method == 0) {
            uint64_t remain = compSize;
            firstOk = true;
            while (remain) {
                size_t want = remain > (1 << 16) ? (1 << 16) : (size_t)remain;
                size_t n = fread(inBuf, 1, want, fin);
                if (!n) { firstOk = false; break; }
                if (fwrite(inBuf, 1, n, ftmp) != n) { firstOk = false; break; }
                remain -= n;
            }
        } else {
            z_stream zs;
            memset(&zs, 0, sizeof(zs));
            if (inflateInit2(&zs, -15) == Z_OK) {
                uint64_t remain = compSize;
                firstOk = true;
                bool fin2 = false;
                while (!fin2) {
                    size_t want = remain > (1 << 16) ? (1 << 16) : (size_t)remain;
                    size_t n = want ? fread(inBuf, 1, want, fin) : 0;
                    remain -= n;
                    zs.next_in = inBuf;
                    zs.avail_in = (uInt)n;
                    int flush = (n == 0 || remain == 0) ? Z_FINISH : Z_NO_FLUSH;
                    do {
                        zs.next_out = outBuf;
                        zs.avail_out = (1 << 16);
                        int rc = inflate(&zs, flush);
                        size_t produced = (1 << 16) - zs.avail_out;
                        if (produced && fwrite(outBuf, 1, produced, ftmp) != produced) { firstOk = false; fin2 = true; break; }
                        if (rc == Z_STREAM_END) { fin2 = true; break; }
                        if (rc != Z_OK && rc != Z_BUF_ERROR) { firstOk = false; fin2 = true; break; }
                    } while (zs.avail_out == 0);
                }
                inflateEnd(&zs);
            }
        }
    }
    if (fin) fclose(fin);
    if (ftmp) fclose(ftmp);
    if (!firstOk) { LOGE("stage1 (zip->tar.gz) failed"); remove(tmpPath); free(inBuf); free(outBuf); return false; }

    // 第二步：.tar.gz -> tar 流式喂给 TarCtx
    static TarCtx ctx;
    snprintf(ctx.root, sizeof(ctx.root), "%s", g_root);
    int total = 0;
    FILE *fg = fopen(tmpPath, "rb");
    if (fg) {
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        if (inflateInit2(&zs, 15 + 16) == Z_OK) {
            bool fin3 = false;
            while (!fin3) {
                size_t n = fread(inBuf, 1, (1 << 16), fg);
                zs.next_in = inBuf;
                zs.avail_in = (uInt)n;
                int flush = (n == 0) ? Z_FINISH : Z_NO_FLUSH;
                do {
                    zs.next_out = outBuf;
                    zs.avail_out = (1 << 16);
                    int rc = inflate(&zs, flush);
                    size_t produced = (1 << 16) - zs.avail_out;
                    if (produced) { tar_feed(&ctx, outBuf, produced); total += (int)produced; }
                    if (rc == Z_STREAM_END) { fin3 = true; break; }
                    if (rc != Z_OK && rc != Z_BUF_ERROR) { LOGE("inflate(gz) rc=%d", rc); fin3 = true; break; }
                } while (zs.avail_out == 0);
            }
            inflateEnd(&zs);
        }
        fclose(fg);
    }
    remove(tmpPath);
    free(inBuf);
    free(outBuf);
    tar_close_file(&ctx);
    LOGI("payload extracted(apk): %d files, %d dirs, %d bytes", ctx.files, ctx.dirs, total);
    return total > 0;
}
static bool extract_payload(JNIEnv *env, jobject app) {
    jclass appCls = env->GetObjectClass(app);
    jmethodID getAssets = env->GetMethodID(appCls, "getAssets", "()Landroid/content/res/AssetManager;");
    if (!getAssets) return false;
    jobject am = env->CallObjectMethod(app, getAssets);
    if (!am) return false;
    AAssetManager *mgr = AAssetManager_fromJava(env, am);
    if (!mgr) return false;
    AAsset *a = AAssetManager_open(mgr, "bepinex.tar.gz", AASSET_MODE_STREAMING);
    if (!a) { LOGE("asset bepinex.tar.gz not found"); return false; }

    static TarCtx ctx;
    snprintf(ctx.root, sizeof(ctx.root), "%s", g_root);
    mkdirs(g_root);

    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, 15 + 16) != Z_OK) { AAsset_close(a); return false; }

    unsigned char inBuf[65536];
    unsigned char outBuf[65536];
    int total = 0;
    for (;;) {
        int n = AAsset_read(a, inBuf, sizeof(inBuf));
        if (n < 0) break;
        zs.next_in = inBuf;
        zs.avail_in = (uInt)n;
        int flush = (n == 0) ? Z_FINISH : Z_NO_FLUSH;
        do {
            zs.next_out = outBuf;
            zs.avail_out = sizeof(outBuf);
            int rc = inflate(&zs, flush);
            size_t produced = sizeof(outBuf) - zs.avail_out;
            if (produced) { tar_feed(&ctx, outBuf, produced); total += (int)produced; }
            if (rc == Z_STREAM_END) goto done;
            if (rc != Z_OK && rc != Z_BUF_ERROR) { LOGE("inflate rc=%d", rc); goto done; }
        } while (zs.avail_out == 0);
        if (n == 0) break;
    }
done:
    inflateEnd(&zs);
    AAsset_close(a);
    tar_close_file(&ctx);
    LOGI("payload extracted: %d files, %d dirs, %d bytes", ctx.files, ctx.dirs, total);
    return total > 0;
}

static jobject current_application(JNIEnv *env) {
    jclass at = env->FindClass("android/app/ActivityThread");
    if (!at) return nullptr;
    jmethodID m = env->GetStaticMethodID(at, "currentApplication", "()Landroid/app/Application;");
    if (!m) return nullptr;
    return env->CallStaticObjectMethod(at, m);
}

// 调 Application.getExternalFilesDir(null)，让系统真正创建 /sdcard/Android/data/<pkg>/files。
// 全新安装后这个目录默认不存在，应用又无权自己 mkdir 包目录，所以必须走 Context API。
static void resolve_root(JNIEnv *env) {
    // 1) 先试用户要求的 /storage/emulated/0/.BepInEx（需要 WRITE_EXTERNAL_STORAGE 或
    //    MANAGE_EXTERNAL_STORAGE，见 manifest）
    {
        const char *pref = "/storage/emulated/0/.BepInEx";
        if (dir_writable(pref)) {
            snprintf(g_root, sizeof(g_root), "%s", pref);
            snprintf(g_logpath, sizeof(g_logpath), "%s/boot.log", g_root);
            LOGI("root selected(public): %s", g_root);
            return;
        }
    }
    if (env) {
        jobject app = current_application(env);
        if (app) {
            jclass cls = env->GetObjectClass(app);
            jmethodID mid = env->GetMethodID(cls, "getExternalFilesDir",
                                             "(Ljava/lang/String;)Ljava/io/File;");
            jobject file = mid ? env->CallObjectMethod(app, mid, (jstring) nullptr) : nullptr;
            if (file) {
                jclass fc = env->GetObjectClass(file);
                jmethodID gp = env->GetMethodID(fc, "getAbsolutePath", "()Ljava/lang/String;");
                jstring s = gp ? (jstring) env->CallObjectMethod(file, gp) : nullptr;
                if (s) {
                    const char *cs = env->GetStringUTFChars(s, nullptr);
                    if (cs) {
                        char cand[700];
                        snprintf(cand, sizeof(cand), "%s/.BepInEx", cs);
                        env->ReleaseStringUTFChars(s, cs);
                        LOGI("external candidate: %s", cand);
                        if (dir_writable(cand)) {
                            snprintf(g_root, sizeof(g_root), "%s", cand);
                            snprintf(g_logpath, sizeof(g_logpath), "%s/boot.log", g_root);
                            LOGI("root selected(external): %s", g_root);
                            return;
                        }
                        LOGI("external not writable: %s", cand);
                    }
                }
            } else {
                LOGI("getExternalFilesDir returned null");
            }
        } else {
            LOGI("resolve_root: no application");
        }
    }
    pick_root();
}

// 版本标记：负载更新后改这个字符串即可触发重新解压
static const char *kPayloadVersion = "bepinex-6.0.0-android-4";

static void ensure_payload(JNIEnv *env) {
    char marker[600];
    snprintf(marker, sizeof(marker), "%s/.bepx_version", g_root);
    char cur[128] = {0};
    FILE *f = fopen(marker, "r");
    if (f) { if (fgets(cur, sizeof(cur), f)) { char *nl = strchr(cur, '\n'); if (nl) *nl = 0; } fclose(f); }
    if (strcmp(cur, kPayloadVersion) == 0) { LOGI("payload up to date"); return; }

    LOGI("extracting payload to %s ...", g_root);
    mkdirs(g_root);
    bool ok = extract_payload_apk();
    if (!ok && env) {
        LOGE("apk extraction failed, falling back to assets");
        jobject app = current_application(env);
        if (app) { ok = extract_payload(env, app); env->DeleteLocalRef(app); }
    }
    if (!ok) { LOGE("extraction failed"); return; }
    f = fopen(marker, "w");
    if (f) { fprintf(f, "%s\n", kPayloadVersion); fclose(f); }
    mkdirs((std::string(g_root) + "/plugins").c_str());
    LOGI("payload ready at %s", g_root);
}

static int my_il2cpp_init(const char *domain) {
    int r = g_orig_init ? g_orig_init(domain) : -1;
    LOGI("il2cpp_init -> %d", r);
    if (!g_booted) {
        g_booted = true;
        JNIEnv *env = nullptr;
        bool attached = false;
        if (g_vm) {
            if (g_vm->GetEnv((void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED) {
                if (g_vm->AttachCurrentThread(&env, nullptr) == JNI_OK) attached = true;
            }
        }
        // 根目录与环境变量放到这里再决定：此时 Activity/Application 一定存在，
        // getExternalFilesDir 能真正创建 /sdcard/Android/data/<pkg>/files
        resolve_root(env);
        apply_root(g_libdir);
        ensure_payload(env);
        if (attached) g_vm->DetachCurrentThread();
        // corelib 必须与 libcoreclr.so 同目录，等负载解压完再拷
        {
            char src[1200], dst[1200];
            snprintf(src, sizeof(src), "%s/dotnet11/System.Private.CoreLib.dll", g_root);
            snprintf(dst, sizeof(dst), "%s/System.Private.CoreLib.dll", g_clrdir);
            copy_if_missing(src, dst);
        }
        void *ds = dlopen("libdoorstop.so", RTLD_NOW);
        if (!ds) { LOGE("dlopen doorstop: %s", dlerror()); return r; }
        typedef void (*boot_t)(void);
        boot_t boot = (boot_t)dlsym(ds, "il2cpp_doorstop_bootstrap");
        if (!boot) { LOGE("no bootstrap: %s", dlerror()); return r; }
        LOGI("bootstrap begin");
        boot();
        LOGI("bootstrap done");
    }
    return r;
}

static void set_env(const char *k, const char *v) {
    setenv(k, v, 1);
    LOGI("env %s=%s", k, v);
}

// 从只读的 nativeLibraryDir 复制到可写目录（同版本已存在则跳过）
static void copy_if_missing(const char *src, const char *dst) {
    struct stat st;
    if (stat(dst, &st) == 0 && st.st_size > 0) return;
    int in = open(src, O_RDONLY);
    if (in < 0) { LOGE("copy: open %s failed", src); return; }
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (out < 0) { LOGE("copy: create %s failed", dst); close(in); return; }
    char buf[65536];
    ssize_t n;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w <= 0) break;
            off += w;
        }
    }
    close(in);
    close(out);
    LOGI("copied %s", dst);
}

static void install_hook();

__attribute__((constructor))
static void loader_init() {
    LOGI("loader_init enter");
    install_crash_probe();
    if (access("/data/data/com.innersloth.spacemafia/files/pause", F_OK) == 0) {
        LOGI("pause file found, sleeping 40s for debugger");
        sleep(40);
    }

    char libdir[512] = {0};
    Dl_info info;
    if (dladdr((void *)&loader_init, &info) && info.dli_fname) {
        const char *slash = strrchr(info.dli_fname, '/');
        if (slash) {
            size_t n = (size_t)(slash - info.dli_fname);
            if (n >= sizeof(libdir)) n = sizeof(libdir) - 1;
            memcpy(libdir, info.dli_fname, n);
        }
    }
    LOGI("libdir=%s", libdir);
    {
        const char *mark = strstr(libdir, "/lib/");
        if (mark) snprintf(g_apk, sizeof(g_apk), "%.*s/base.apk", (int)(mark - libdir), libdir);
        LOGI("apk=%s", g_apk);
    }
    snprintf(g_libdir, sizeof(g_libdir), "%s", libdir);
    install_hook();
}

static void apply_root(const char *libdir) {
    char buf[1024];
    set_env("DOORSTOP_ENABLED", "1");
    snprintf(buf, sizeof(buf), "%s/core/BepInEx.Unity.IL2CPP.dll", g_root);
    set_env("DOORSTOP_TARGET_ASSEMBLY", buf);
    snprintf(buf, sizeof(buf), "%s/dotnet11", g_root);
    set_env("DOORSTOP_CLR_CORLIB_DIR", buf);

    // CoreCLR 只在自己所在目录找 System.Private.CoreLib.dll，
    // 所以把 libcoreclr.so 复制到可写的 clr 目录，并把 corelib 放在同目录。
    const char *clrdir = g_clrdir;
    mkdirs(clrdir);

    if (libdir[0]) {
        static const char *kLibs[] = {
            "libcoreclr.so", "libclrjit.so", "libSystem.Native.so",
            "libSystem.Globalization.Native.so", "libSystem.IO.Compression.Native.so",
            "libmscordaccore.so",
        };
        for (size_t i = 0; i < sizeof(kLibs) / sizeof(kLibs[0]); i++) {
            char src[1200], dst[1200];
            snprintf(src, sizeof(src), "%s/%s", libdir, kLibs[i]);
            snprintf(dst, sizeof(dst), "%s/%s", clrdir, kLibs[i]);
            copy_if_missing(src, dst);
        }
    }
    snprintf(buf, sizeof(buf), "%s/libcoreclr.so", clrdir);
    set_env("DOORSTOP_CLR_RUNTIME_CORECLR_PATH", buf);

    // 组装 TPA：CoreCLR 靠它找全部框架程序集，必须同时覆盖 dotnet11 与 core
    {
        const char *dirs[2];
        char d1[1024], d2[1024];
        snprintf(d1, sizeof(d1), "%s/dotnet11", g_root);
        snprintf(d2, sizeof(d2), "%s/core", g_root);
        dirs[0] = d1;
        dirs[1] = d2;

        size_t cap = 1 << 20;
        char *tpa = (char *)calloc(cap, 1);
        int count = 0;
        for (int di = 0; di < 2; di++) {
            DIR *d = opendir(dirs[di]);
            if (!d) { LOGE("opendir %s failed", dirs[di]); continue; }
            struct dirent *ent;
            while ((ent = readdir(d)) != nullptr) {
                size_t len = strlen(ent->d_name);
                if (len < 5 || strcmp(ent->d_name + len - 4, ".dll") != 0) continue;
                size_t used = strlen(tpa);
                if (used + len + strlen(dirs[di]) + 4 >= cap) break;
                snprintf(tpa + used, cap - used, "%s%s/%s", used ? ":" : "", dirs[di], ent->d_name);
                count++;
            }
            closedir(d);
        }
        setenv("DOORSTOP_TPA", tpa, 1);
        LOGI("TPA built: %d assemblies, %zu bytes", count, strlen(tpa));
        free(tpa);
    }

    set_env("BEPINEX_ROOT", g_root);
    set_env("BEPINEX_ANDROID", "1");
    set_env("BEPINEX_UNITY_VERSION", "2022.3.62f3");
    // .NET 上 MonoMod 默认的 DynamicMethod 生成器依赖 Mono 的私有字段名，CoreCLR 下必崩；
    // 强制走 Cecil 生成器（真正编译成动态程序集）
    set_env("MONOMOD_DMD_TYPE", "cecil");
    // 允许用文件覆盖/追加任意环境变量，每行 KEY=VALUE
    {
        FILE *ef = fopen("/data/data/com.innersloth.spacemafia/files/bepinex_env", "r");
        if (ef) {
            char line[1024];
            while (fgets(line, sizeof(line), ef)) {
                char *nl = strchr(line, '\n');
                if (nl) *nl = 0;
                char *eq = strchr(line, '=');
                if (!eq || line[0] == '#') continue;
                *eq = 0;
                setenv(line, eq + 1, 1);
                LOGI("env(override) %s=%s", line, eq + 1);
            }
            fclose(ef);
        }
    }
    // Android 上 CoreCLR 的 W^X 双映射（memfd:doublemapper）会让 JIT 出来的代码一执行就 SIGILL，
    // 关掉后走普通 RWX 页。
    set_env("DOTNET_EnableWriteXorExecute", "0");
    snprintf(buf, sizeof(buf), "%s/core", g_root);
    set_env("BEPINEX_CORE_DIR", buf);
    snprintf(buf, sizeof(buf), "%s/dotnet11", g_root);
    set_env("BEPINEX_MONO_BCL", buf);
    snprintf(buf, sizeof(buf), "%s/libil2cpp.so", libdir[0] ? libdir : g_root);
    set_env("BEPINEX_GAME_ASSEMBLY_PATH", buf);
}

static void install_hook() {
    // 先把原始 libmain 装上（JNI_OnLoad 稍后转发）
    void *orig = dlopen("libmain_orig.so", RTLD_NOW | RTLD_GLOBAL);
    LOGI("libmain_orig=%p %s", orig, orig ? "ok" : dlerror());

    // 注意：libdoorstop.so 的构造函数会一次性读取 DOORSTOP_* 环境变量，
    // 因此必须等 apply_root() 把环境变量设好之后再 dlopen，这里不能提前加载。

    void *dobby = dlopen("libdobby.so", RTLD_NOW);
    if (!dobby) { LOGE("dobby: %s", dlerror()); return; }
    typedef int (*dobby_hook_t)(void *, void *, void **);
    dobby_hook_t hook = (dobby_hook_t)dlsym(dobby, "DobbyHook");
    if (!hook) { LOGE("no DobbyHook: %s", dlerror()); return; }

    void *il2cpp = dlopen("libil2cpp.so", RTLD_NOW);
    if (!il2cpp) { LOGE("il2cpp: %s", dlerror()); return; }
    void *init = dlsym(il2cpp, "il2cpp_init");
    if (!init) { LOGE("no il2cpp_init: %s", dlerror()); return; }
    int hr = hook(init, (void *)my_il2cpp_init, (void **)&g_orig_init);
    LOGI("DobbyHook(il2cpp_init) -> %d orig=%p", hr, (void *)g_orig_init);
}

JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *reserved) {
    g_vm = vm;
    void *orig = dlopen("libmain_orig.so", RTLD_NOW | RTLD_GLOBAL);
    if (!orig) { LOGE("JNI_OnLoad: orig missing %s", dlerror()); return JNI_VERSION_1_6; }
    typedef jint (*onload_t)(JavaVM *, void *);
    onload_t f = (onload_t)dlsym(orig, "JNI_OnLoad");
    if (!f) { LOGE("JNI_OnLoad: symbol missing"); return JNI_VERSION_1_6; }
    jint v = f(vm, reserved);
    LOGI("JNI_OnLoad forwarded -> 0x%x", v);
    return v;
}




















