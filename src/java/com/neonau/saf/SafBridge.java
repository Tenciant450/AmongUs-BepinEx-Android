package com.neonau.saf;

import android.app.Activity;
import android.app.Fragment;
import android.content.Intent;
import android.os.Bundle;

import java.io.FileOutputStream;

/**
 * 通过 android.app.Fragment 接收 SAF 的 onActivityResult。
 * 结果写入 outPath 文件：成功为 content:// 或 file:// URI，取消为空字符串，异常为 ERR:...
 */
public class SafBridge extends Fragment {
    static final int REQ_OPEN = 0x5A01;
    static final int REQ_SAVE = 0x5A02;

    public static void start(Activity activity, String mode, String name, String outPath) {
        try {
            write(outPath, "START:" + mode + " act=" + (activity == null ? "null" : activity.getClass().getName()));
            SafBridge f = new SafBridge();
            Bundle b = new Bundle();
            b.putString("mode", mode);
            b.putString("name", name);
            b.putString("out", outPath);
            f.setArguments(b);
            activity.getFragmentManager().beginTransaction()
                    .add(f, "neon_saf_" + System.currentTimeMillis())
                    .commitAllowingStateLoss();
        } catch (Throwable t) {
            write(outPath, "ERR:" + t);
        }
    }

    @Override
    public void onCreate(Bundle state) {
        super.onCreate(state);
        Bundle a = getArguments();
        String mode = a.getString("mode");
        write(a.getString("out"), "ONCREATE:" + mode);
        Intent i;
        if ("save".equals(mode)) {
            i = new Intent(Intent.ACTION_CREATE_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("application/json");
            i.putExtra(Intent.EXTRA_TITLE, a.getString("name"));
            write(a.getString("out"), "LAUNCH_SAVE");
            startActivityForResult(i, REQ_SAVE);
        } else {
            i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            write(a.getString("out"), "LAUNCH_OPEN");
            startActivityForResult(i, REQ_OPEN);
        }
    }

    @Override
    public void onActivityResult(int req, int res, Intent data) {
        String out = getArguments().getString("out");
        String v = "RESULT:req=" + req + " res=" + res + " data=" + data;
        try {
            if (res == Activity.RESULT_OK && data != null && data.getData() != null)
                v = data.getData().toString();
        } catch (Throwable t) {
            v = "ERR:" + t;
        }
        write(out, v);
        try {
            getFragmentManager().beginTransaction().remove(this).commitAllowingStateLoss();
        } catch (Throwable ignored) {
        }
    }

    static void write(String p, String s) {
        try {
            FileOutputStream f = new FileOutputStream(p);
            f.write(s.getBytes("UTF-8"));
            f.close();
        } catch (Throwable ignored) {
        }
    }
}

