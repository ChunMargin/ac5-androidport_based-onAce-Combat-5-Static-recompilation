package com.ac5recomp.android;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.pm.ApplicationInfo;
import android.database.Cursor;
import android.graphics.Insets;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.system.Os;
import android.util.Log;
import android.view.DisplayCutout;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

public class AC5Activity extends SDLActivity {
    private static final String TAG = "AC5Agent";
    private static final String ACTION_AGENT_CMD = "com.ac5recomp.android.AGENT_CMD";
    private static final int REQ_PICK_ISO = 4201;
    private static final String PREFS_NAME = "ac5_prefs";
    private static final String KEY_ISO_URI = "iso_uri";
    private static final String KEY_ISO_NAME = "iso_name";

    private static volatile AC5Activity sInstance;
    private BroadcastReceiver mAgentReceiver;

    private static native void nativeSetSafeInsets(int left, int top, int right, int bottom);
    private static native String nativeAgentCommand(String cmd);
    private static native void nativeOnIsoPicked(int fd, String displayName);

    private static void safeSetSafeInsets(int left, int top, int right, int bottom) {
        try {
            nativeSetSafeInsets(left, top, right, bottom);
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    private static String safeAgentCommand(String cmd) {
        try {
            String rsp = nativeAgentCommand(cmd);
            return rsp != null ? rsp : "{\"ok\":false,\"error\":\"null_response\"}";
        } catch (UnsatisfiedLinkError e) {
            return "{\"ok\":false,\"error\":\"native_not_loaded\"}";
        }
    }

    @Override
    protected String[] getLibraries() {
        return new String[] {
            "SDL3",
            "main"
        };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        sInstance = this;
        Intent launchIntent = getIntent();
        if (launchIntent != null && "1".equals(launchIntent.getStringExtra("RECOMPLAUNCHER"))) {
            try {
                Os.setenv("RECOMPLAUNCHER", "1", true);
            } catch (Exception ignored) {
            }
        }
        if (isDebuggableApp()) {
            String[] benchKeys = new String[] {
                "PS2_REPLAY_BENCH",
                "PS2_REPLAY_WARMUP",
                "PS2_REPLAY_LOOPS",
                "PS2_REPLAY_FIELDS",
                "PS2_REPLAY_NOPRESENT",
                "PS2_REPLAY_PHASES",
                "PS2_REPLAY_PROFILE_PASSES",
                "PS2_REPLAY_OUT",
                "PS2_UPSCALE",
                "PS2_PRESENT_MODE",
                "PS2_ASYNC_GFX"
            };
            for (String key : benchKeys) {
                try {
                    String val = launchIntent != null ? launchIntent.getStringExtra(key) : null;
                    if (val != null && !val.isEmpty()) {
                        Os.setenv(key, val, true);
                    } else {
                        Os.unsetenv(key);
                    }
                } catch (Exception ignored) {
                }
            }
        }
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode =
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }
        installInsetsListener();
        registerAgentReceiver();
        applyImmersiveMode();
        dispatchIntentCommand(getIntent(), 350);
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        dispatchIntentCommand(intent, 50);
    }

    @Override
    protected void onDestroy() {
        if (sInstance == this) {
            sInstance = null;
        }
        if (mAgentReceiver != null) {
            try {
                unregisterReceiver(mAgentReceiver);
            } catch (IllegalArgumentException ignored) {
            }
            mAgentReceiver = null;
        }
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyImmersiveMode();
            View decor = getWindow().getDecorView();
            if (decor != null) {
                decor.requestApplyInsets();
            }
        }
    }

    private int dpToPx(int dp) {
        float density = getResources().getDisplayMetrics().density;
        return Math.round(dp * (density > 0.0f ? density : 1.0f));
    }

    @SuppressWarnings("deprecation")
    private void installInsetsListener() {
        View decor = getWindow().getDecorView();
        if (decor == null) return;
        decor.setOnApplyWindowInsetsListener((v, insets) -> {
            int l = 0, t = 0, r = 0, b = 0;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                Insets cutout = insets.getInsetsIgnoringVisibility(WindowInsets.Type.displayCutout());
                Insets gestures = insets.getInsets(WindowInsets.Type.mandatorySystemGestures());
                int maxBottomGesture = dpToPx(24);
                l = Math.max(cutout.left, gestures.left);
                t = Math.max(cutout.top, 0);
                r = Math.max(cutout.right, gestures.right);
                b = Math.max(cutout.bottom, Math.min(gestures.bottom, maxBottomGesture));
            } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                DisplayCutout cutout = insets.getDisplayCutout();
                if (cutout != null) {
                    l = cutout.getSafeInsetLeft();
                    t = cutout.getSafeInsetTop();
                    r = cutout.getSafeInsetRight();
                    b = cutout.getSafeInsetBottom();
                }
            }
            safeSetSafeInsets(l, t, r, b);
            return v.onApplyWindowInsets(insets);
        });
        decor.requestApplyInsets();
    }

    private boolean isDebuggableApp() {
        return (getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0;
    }

    private void registerAgentReceiver() {
        if (!isDebuggableApp() || mAgentReceiver != null) {
            return;
        }
        mAgentReceiver = new BroadcastReceiver() {
            @Override
            public void onReceive(Context context, Intent intent) {
                String cmd = intent.getStringExtra("cmd");
                if (cmd == null || cmd.isEmpty()) {
                    cmd = "status";
                }
                String json = safeAgentCommand(cmd);
                Log.i(TAG, "AGENT_RSP: " + json);
                setResultCode(0);
                setResultData(json);
            }
        };
        IntentFilter filter = new IntentFilter(ACTION_AGENT_CMD);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            registerReceiver(mAgentReceiver, filter, Context.RECEIVER_EXPORTED);
        } else {
            registerReceiver(mAgentReceiver, filter);
        }
    }

    private void dispatchIntentCommand(Intent intent, int delayMs) {
        if (!isDebuggableApp() || intent == null) {
            return;
        }
        String cmd = intent.getStringExtra("agent_cmd");
        if (cmd == null || cmd.isEmpty()) {
            return;
        }
        View decor = getWindow().getDecorView();
        if (decor != null) {
            decor.postDelayed(() -> {
                String json = safeAgentCommand(cmd);
                Log.i(TAG, "AGENT_RSP: " + json);
            }, delayMs);
        }
    }

    private String queryDisplayName(Uri uri) {
        if (uri == null) return "ac5.iso";
        try (Cursor c = getContentResolver().query(uri, null, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int idx = c.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (idx >= 0) {
                    String name = c.getString(idx);
                    if (name != null && !name.isEmpty()) return name;
                }
            }
        } catch (Exception ignored) {
        }
        String last = uri.getLastPathSegment();
        return (last != null && !last.isEmpty()) ? last : "ac5.iso";
    }

    @SuppressWarnings("deprecation")
    public static void openIsoPicker() {
        final AC5Activity act = sInstance;
        if (act == null) return;
        act.runOnUiThread(() -> {
            try {
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("*/*");
                intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION
                                | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
                act.startActivityForResult(intent, REQ_PICK_ISO);
            } catch (Exception e) {
                Log.e(TAG, "openIsoPicker failed", e);
            }
        });
    }

    @Override
    @SuppressWarnings("deprecation")
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQ_PICK_ISO || resultCode != RESULT_OK || data == null) {
            return;
        }
        Uri uri = data.getData();
        if (uri == null) return;
        try {
            getContentResolver().takePersistableUriPermission(
                uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (SecurityException ignored) {
        }
        String name = queryDisplayName(uri);
        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        prefs.edit()
             .putString(KEY_ISO_URI, uri.toString())
             .putString(KEY_ISO_NAME, name)
             .apply();
        try {
            ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor(uri, "r");
            if (pfd != null) {
                int fd = pfd.detachFd();
                nativeOnIsoPicked(fd, name);
            }
        } catch (Exception e) {
            Log.e(TAG, "Failed opening picked ISO URI: " + uri, e);
        }
    }

    public static int openSavedIsoFd() {
        final AC5Activity act = sInstance;
        if (act == null) return -1;
        SharedPreferences prefs = act.getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        String uriStr = prefs.getString(KEY_ISO_URI, null);
        if (uriStr == null || uriStr.isEmpty()) return -1;
        try {
            Uri uri = Uri.parse(uriStr);
            ParcelFileDescriptor pfd = act.getContentResolver().openFileDescriptor(uri, "r");
            if (pfd != null) {
                return pfd.detachFd();
            }
        } catch (Exception e) {
            Log.w(TAG, "Failed reopening saved ISO URI: " + uriStr, e);
        }
        return -1;
    }

    public static String getSavedIsoName() {
        final AC5Activity act = sInstance;
        if (act == null) return "ac5.iso";
        SharedPreferences prefs = act.getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        String nm = prefs.getString(KEY_ISO_NAME, "ac5.iso");
        return nm != null ? nm : "ac5.iso";
    }

    public static void clearSavedIso() {
        final AC5Activity act = sInstance;
        if (act == null) return;
        SharedPreferences prefs = act.getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        prefs.edit().remove(KEY_ISO_URI).remove(KEY_ISO_NAME).apply();
    }

    @SuppressWarnings("deprecation")
    private void applyImmersiveMode() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            WindowInsetsController ctrl = getWindow().getInsetsController();
            if (ctrl != null) {
                ctrl.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                ctrl.setSystemBarsBehavior(
                    WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                );
            }
        } else {
            View decor = getWindow().getDecorView();
            decor.setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_FULLSCREEN
            );
        }
    }
}
