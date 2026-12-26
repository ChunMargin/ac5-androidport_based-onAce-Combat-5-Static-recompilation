/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

package com.aeroee.android;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.pm.ApplicationInfo;
import android.database.Cursor;
import android.graphics.Insets;
import android.hardware.display.DisplayManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.system.Os;
import android.util.Log;
import android.view.Display;
import android.view.DisplayCutout;
import android.view.Surface;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import java.io.File;
import java.io.IOException;

import org.libsdl.app.SDLActivity;

public class AeroActivity extends SDLActivity {
    private static final String TAG = "AeroEEAgent";
    private static final String ACTION_AGENT_CMD = "com.aeroee.android.AGENT_CMD";
    private static final int REQ_PICK_ISO = 4201;
    private static final int REQ_PICK_SAVE = 4202;
    private static final int REQ_EXPORT_SAVE = 4203;
    private static final String PREFS_NAME = "aeroee_prefs";
    private static final String KEY_ISO_URI = "iso_uri";
    private static final String KEY_ISO_NAME = "iso_name";

    private static volatile AeroActivity sInstance;
    private static volatile boolean sLaunchedByRecompLauncher = false;
    private BroadcastReceiver mAgentReceiver;
    private DisplayManager.DisplayListener mDisplayListener;

    private static native void nativeSetSafeInsets(int left, int top, int right, int bottom);
    private static native void nativeSetDisplayRotation(int rotation);
    private static native String nativeAgentCommand(String cmd);
    private static native void nativeOnIsoPicked(int fd, String displayName);
    private static native void nativeOnSavePicked(int fd, String displayName);
    private static native void nativeOnSaveExportPicked(int fd, String displayName);
    private static native void nativeSetUpdateInfo(int status, String currentVersion, String latestTag, String releaseUrl);

    private static void safeSetUpdateInfo(int status, String currentVersion, String latestTag, String releaseUrl) {
        try {
            nativeSetUpdateInfo(status, currentVersion, latestTag, releaseUrl);
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    public static String getAppVersionName() {
        return BuildConfig.VERSION_NAME != null ? BuildConfig.VERSION_NAME : "0.0.0";
    }

    public static boolean isLaunchedByRecompLauncher() {
        return sLaunchedByRecompLauncher;
    }

    private static void applyRecompLauncherExtra(Intent intent, boolean allowReset) {
        boolean fromRl = intent != null && "1".equals(intent.getStringExtra("RECOMPLAUNCHER"));
        if (fromRl) {
            sLaunchedByRecompLauncher = true;
            try {
                Os.setenv("RECOMPLAUNCHER", "1", true);
            } catch (Exception ignored) {
            }
        } else if (allowReset) {
            sLaunchedByRecompLauncher = false;
            try {
                Os.unsetenv("RECOMPLAUNCHER");
            } catch (Exception ignored) {
            }
        }
    }

    public static void checkForUpdates(boolean force) {
        if (sLaunchedByRecompLauncher) {
            Log.i(UpdateChecker.TAG, "Update check suppressed (RECOMPLAUNCHER=1)");
            return;
        }
        final AeroActivity act = sInstance;
        if (act == null) return;
        UpdateChecker.checkAsync(act.getApplicationContext(), force, AeroActivity::safeSetUpdateInfo);
    }

    public static void openUpdateUrl(String url) {
        if (sLaunchedByRecompLauncher) return;
        final AeroActivity act = sInstance;
        if (act == null) return;
        UpdateChecker.openReleasePage(act, url);
    }

    private static void safeSetSafeInsets(int left, int top, int right, int bottom) {
        try {
            nativeSetSafeInsets(left, top, right, bottom);
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    private static void safeSetDisplayRotation(int rotation) {
        try {
            nativeSetDisplayRotation(rotation);
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    @SuppressWarnings("deprecation")
    private void updateDisplayRotation() {
        Display d = null;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            d = getDisplay();
        }
        if (d == null) {
            WindowManager wm = getWindowManager();
            if (wm != null) d = wm.getDefaultDisplay();
        }
        safeSetDisplayRotation(d != null ? d.getRotation() : Surface.ROTATION_0);
    }

    private void registerDisplayListener() {
        if (mDisplayListener != null) return;
        DisplayManager dm = (DisplayManager) getSystemService(Context.DISPLAY_SERVICE);
        if (dm == null) return;
        mDisplayListener = new DisplayManager.DisplayListener() {
            @Override
            public void onDisplayAdded(int displayId) {
                updateDisplayRotation();
            }

            @Override
            public void onDisplayRemoved(int displayId) {
            }

            @Override
            public void onDisplayChanged(int displayId) {
                updateDisplayRotation();
            }
        };
        dm.registerDisplayListener(mDisplayListener, new Handler(Looper.getMainLooper()));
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
        applyRecompLauncherExtra(launchIntent, true);
        if (isAgentEnabled()) {
            String[] benchKeys = new String[] {
                "PS2_REPLAY_BENCH",
                "PS2_REPLAY_WARMUP",
                "PS2_REPLAY_LOOPS",
                "PS2_REPLAY_FIELDS",
                "PS2_REPLAY_NOPRESENT",
                "PS2_REPLAY_PHASES",
                "PS2_REPLAY_PROFILE_PASSES",
                "PS2_REPLAY_OUT",
                "PS2_REPLAY_SHOT",
                "PS2_UPSCALE",
                "PS2_PRESENT_MODE",
                "PS2_ASYNC_GFX"
            };
            for (String key : benchKeys) {
                try {
                    String val = launchIntent != null ? launchIntent.getStringExtra(key) : null;
                    if (val != null && !val.isEmpty()) {
                        if (("PS2_REPLAY_OUT".equals(key) || "PS2_REPLAY_SHOT".equals(key))
                                && !isPathInsideExternalFiles(val)) {
                            Log.w(TAG, "Ignoring out-of-scope path for " + key);
                            Os.unsetenv(key);
                        } else {
                            Os.setenv(key, val, true);
                        }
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
        registerDisplayListener();
        updateDisplayRotation();
        registerAgentReceiver();
        applyImmersiveMode();
        dispatchIntentCommand(getIntent(), 350);
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        applyRecompLauncherExtra(intent, false);
        dispatchIntentCommand(intent, 50);
    }

    @Override
    protected void onResume() {
        super.onResume();
        updateDisplayRotation();
    }

    @Override
    protected void onDestroy() {
        if (sInstance == this) {
            sInstance = null;
        }
        if (mDisplayListener != null) {
            DisplayManager dm = (DisplayManager) getSystemService(Context.DISPLAY_SERVICE);
            if (dm != null) {
                dm.unregisterDisplayListener(mDisplayListener);
            }
            mDisplayListener = null;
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
            updateDisplayRotation();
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

    private boolean isAgentEnabled() {
        return BuildConfig.AGENT_ENABLED || isDebuggableApp();
    }

    private boolean isPathInsideExternalFiles(String path) {
        File ext = getExternalFilesDir(null);
        if (ext == null || path == null || path.isEmpty()) {
            return false;
        }
        try {
            String baseCanon = ext.getCanonicalPath();
            String targetCanon = new File(path).getCanonicalPath();
            return targetCanon.equals(baseCanon) || targetCanon.startsWith(baseCanon + File.separator);
        } catch (IOException e) {
            return false;
        }
    }

    private void registerAgentReceiver() {
        if (!isAgentEnabled() || mAgentReceiver != null) {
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
        if (!isAgentEnabled() || intent == null) {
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
        final AeroActivity act = sInstance;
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

    @SuppressWarnings("deprecation")
    public static void openSavePicker() {
        final AeroActivity act = sInstance;
        if (act == null) return;
        act.runOnUiThread(() -> {
            try {
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("*/*");
                intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                act.startActivityForResult(intent, REQ_PICK_SAVE);
            } catch (Exception e) {
                Log.e(TAG, "openSavePicker failed", e);
            }
        });
    }

    @SuppressWarnings("deprecation")
    public static void openSaveExporter(String suggestedName) {
        final AeroActivity act = sInstance;
        if (act == null) return;
        final String title = (suggestedName != null && !suggestedName.isEmpty())
            ? suggestedName : "BASLUS-20851.psu";
        act.runOnUiThread(() -> {
            try {
                Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("application/octet-stream");
                intent.putExtra(Intent.EXTRA_TITLE, title);
                intent.addFlags(Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
                act.startActivityForResult(intent, REQ_EXPORT_SAVE);
            } catch (Exception e) {
                Log.e(TAG, "openSaveExporter failed", e);
            }
        });
    }

    @Override
    @SuppressWarnings("deprecation")
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null) {
            return;
        }
        Uri uri = data.getData();
        if (uri == null) return;

        if (requestCode == REQ_PICK_SAVE) {
            String name = queryDisplayName(uri);
            try {
                ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor(uri, "r");
                if (pfd != null) {
                    int fd = pfd.detachFd();
                    nativeOnSavePicked(fd, name);
                }
            } catch (Exception e) {
                Log.e(TAG, "Failed opening picked save URI: " + uri, e);
            }
            return;
        }

        if (requestCode == REQ_EXPORT_SAVE) {
            String name = queryDisplayName(uri);
            try {
                ParcelFileDescriptor pfd;
                try {
                    pfd = getContentResolver().openFileDescriptor(uri, "wt");
                } catch (Exception inner) {
                    pfd = getContentResolver().openFileDescriptor(uri, "w");
                }
                if (pfd != null) {
                    int fd = pfd.detachFd();
                    nativeOnSaveExportPicked(fd, name);
                }
            } catch (Exception e) {
                Log.e(TAG, "Failed opening export save URI: " + uri, e);
            }
            return;
        }

        if (requestCode != REQ_PICK_ISO) {
            return;
        }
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
        final AeroActivity act = sInstance;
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
        final AeroActivity act = sInstance;
        if (act == null) return "ac5.iso";
        SharedPreferences prefs = act.getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        String nm = prefs.getString(KEY_ISO_NAME, "ac5.iso");
        return nm != null ? nm : "ac5.iso";
    }

    public static void clearSavedIso() {
        final AeroActivity act = sInstance;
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
