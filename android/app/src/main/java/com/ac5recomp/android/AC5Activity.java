package com.ac5recomp.android;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ApplicationInfo;
import android.graphics.Insets;
import android.os.Build;
import android.os.Bundle;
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

    private BroadcastReceiver mAgentReceiver;

    private static native void nativeSetSafeInsets(int left, int top, int right, int bottom);
    private static native String nativeAgentCommand(String cmd);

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
