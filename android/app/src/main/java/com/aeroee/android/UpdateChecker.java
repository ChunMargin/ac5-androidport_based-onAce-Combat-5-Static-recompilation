/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

package com.aeroee.android;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Lightweight GitHub Releases update notifier.
 * Only checks release metadata over HTTPS and opens the verified GitHub release
 * page in the system browser. Never downloads or installs APKs.
 */
final class UpdateChecker {
    static final String TAG = "AeroEEUpdate";

    static final int STATUS_IDLE       = 0;
    static final int STATUS_CHECKING   = 1;
    static final int STATUS_UP_TO_DATE = 2;
    static final int STATUS_AVAILABLE  = 3;
    static final int STATUS_ERROR      = 4;

    private static final String REPO_SLUG =
        "ChunMargin/aeroee-android";
    private static final String RELEASES_API_URL =
        "https://api.github.com/repos/" + REPO_SLUG + "/releases?per_page=5";
    private static final String RELEASES_PAGE_URL =
        "https://github.com/" + REPO_SLUG + "/releases";
    private static final String ALLOWED_URL_PREFIX =
        "https://github.com/" + REPO_SLUG + "/releases/";

    private static final String PREFS_NAME         = "aeroee_prefs";
    private static final String KEY_LAST_CHECK_MS  = "update_last_check_ms";
    private static final String KEY_CACHED_TAG     = "update_cached_tag";
    private static final String KEY_CACHED_URL     = "update_cached_url";

    private static final long COOLDOWN_MS    = 24L * 60L * 60L * 1000L;
    private static final int  HTTP_TIMEOUT_MS = 4000;
    private static final int  MAX_BODY_BYTES  = 65536;

    private static final AtomicBoolean sInFlight = new AtomicBoolean(false);

    interface Callback {
        void onResult(int status, String currentVersion, String latestTag, String releaseUrl);
    }

    private UpdateChecker() {
    }

    static boolean isAllowedReleaseUrl(String url) {
        return url != null && url.startsWith(ALLOWED_URL_PREFIX);
    }

    private static int[] parseCoreVersion(String core) {
        if (core == null || core.isEmpty()) {
            return null;
        }
        String[] parts = core.split("\\.");
        if (parts.length == 0 || parts[0].isEmpty()) {
            return null;
        }
        int[] nums = new int[] { 0, 0, 0 };
        int count = Math.min(parts.length, 3);
        for (int i = 0; i < count; i++) {
            if (parts[i].isEmpty()) {
                return null;
            }
            for (int j = 0; j < parts[i].length(); j++) {
                char c = parts[i].charAt(j);
                if (c < '0' || c > '9') {
                    return null;
                }
            }
            try {
                nums[i] = Integer.parseInt(parts[i]);
            } catch (NumberFormatException e) {
                return null;
            }
        }
        return nums;
    }

    private static String normalizeVersion(String raw) {
        if (raw == null) {
            return "";
        }
        String s = raw.trim();
        if (s.startsWith("v") || s.startsWith("V")) {
            s = s.substring(1).trim();
        }
        int plus = s.indexOf('+');
        if (plus >= 0) {
            s = s.substring(0, plus);
        }
        return s;
    }

    private static boolean isNumericSegment(String s) {
        if (s == null || s.isEmpty()) {
            return false;
        }
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c < '0' || c > '9') {
                return false;
            }
        }
        return true;
    }

    static int compareVersions(String candidateRaw, String currentRaw) {
        String cand = normalizeVersion(candidateRaw);
        String curr = normalizeVersion(currentRaw);

        int candDash = cand.indexOf('-');
        int currDash = curr.indexOf('-');

        String candCore = candDash >= 0 ? cand.substring(0, candDash) : cand;
        String currCore = currDash >= 0 ? curr.substring(0, currDash) : curr;
        String candPre  = candDash >= 0 ? cand.substring(candDash + 1) : "";
        String currPre  = currDash >= 0 ? curr.substring(currDash + 1) : "";

        int[] a = parseCoreVersion(candCore);
        int[] b = parseCoreVersion(currCore);
        if (a == null || b == null) {
            return 0;
        }
        for (int i = 0; i < 3; i++) {
            if (a[i] != b[i]) {
                return Integer.compare(a[i], b[i]);
            }
        }

        if (candPre.isEmpty() && currPre.isEmpty()) {
            return 0;
        }
        if (candPre.isEmpty()) {
            return 1;
        }
        if (currPre.isEmpty()) {
            return -1;
        }

        String[] ap = candPre.split("[.-]");
        String[] bp = currPre.split("[.-]");
        int n = Math.min(ap.length, bp.length);
        for (int i = 0; i < n; i++) {
            String sa = ap[i];
            String sb = bp[i];
            if (sa.equalsIgnoreCase(sb)) {
                continue;
            }
            boolean na = isNumericSegment(sa);
            boolean nb = isNumericSegment(sb);
            if (na && nb) {
                try {
                    int ia = Integer.parseInt(sa);
                    int ib = Integer.parseInt(sb);
                    if (ia != ib) {
                        return Integer.compare(ia, ib);
                    }
                    continue;
                } catch (NumberFormatException ignored) {
                }
            }
            int cmp = sa.compareToIgnoreCase(sb);
            if (cmp != 0) {
                return cmp;
            }
        }
        return Integer.compare(ap.length, bp.length);
    }

    private static String readStreamLimited(InputStream in) throws Exception {
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        byte[] buf = new byte[4096];
        int total = 0;
        int n;
        while ((n = in.read(buf)) > 0) {
            int take = Math.min(n, MAX_BODY_BYTES - total);
            if (take > 0) {
                bos.write(buf, 0, take);
                total += take;
            }
            if (total >= MAX_BODY_BYTES) {
                break;
            }
        }
        return new String(bos.toByteArray(), StandardCharsets.UTF_8);
    }

    private static void emit(Callback cb, int status, String current, String tag, String url) {
        if (cb != null) {
            cb.onResult(status,
                current != null ? current : "",
                tag != null ? tag : "",
                url != null ? url : RELEASES_PAGE_URL);
        }
    }

    static void checkAsync(Context appContext, boolean force, Callback cb) {
        if (appContext == null) {
            return;
        }
        final String current = BuildConfig.VERSION_NAME != null ? BuildConfig.VERSION_NAME : "0.0.0";
        final SharedPreferences prefs = appContext.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
        final long now = System.currentTimeMillis();
        final long lastCheckMs = prefs.getLong(KEY_LAST_CHECK_MS, 0L);

        String cachedTag = prefs.getString(KEY_CACHED_TAG, "");
        String cachedUrl = prefs.getString(KEY_CACHED_URL, "");
        boolean hasValidCache = cachedTag != null && !cachedTag.isEmpty()
            && compareVersions(cachedTag, current) > 0
            && isAllowedReleaseUrl(cachedUrl);

        if (!hasValidCache && cachedTag != null && !cachedTag.isEmpty()) {
            prefs.edit().remove(KEY_CACHED_TAG).remove(KEY_CACHED_URL).apply();
            cachedTag = "";
            cachedUrl = "";
        }

        if (!force) {
            if (hasValidCache) {
                emit(cb, STATUS_AVAILABLE, current, cachedTag, cachedUrl);
            }
            if (lastCheckMs > 0L && (now - lastCheckMs) >= 0L && (now - lastCheckMs) < COOLDOWN_MS) {
                if (!hasValidCache) {
                    emit(cb, STATUS_UP_TO_DATE, current, "", RELEASES_PAGE_URL);
                }
                Log.i(TAG, "Skipping startup check (cooldown active, cached="
                    + (hasValidCache ? cachedTag : "none") + ")");
                return;
            }
        }

        if (!sInFlight.compareAndSet(false, true)) {
            return;
        }

        if (force) {
            emit(cb, STATUS_CHECKING, current,
                hasValidCache ? cachedTag : "",
                hasValidCache ? cachedUrl : RELEASES_PAGE_URL);
        }

        final boolean cachedAvailable = hasValidCache;
        final String finalCachedTag = cachedTag;
        final String finalCachedUrl = cachedUrl;

        Thread worker = new Thread(() -> {
            HttpURLConnection conn = null;
            try {
                URL url = new URL(RELEASES_API_URL);
                conn = (HttpURLConnection) url.openConnection();
                conn.setRequestMethod("GET");
                conn.setConnectTimeout(HTTP_TIMEOUT_MS);
                conn.setReadTimeout(HTTP_TIMEOUT_MS);
                conn.setInstanceFollowRedirects(true);
                conn.setUseCaches(false);
                conn.setRequestProperty("Accept", "application/vnd.github+json");
                conn.setRequestProperty("X-GitHub-Api-Version", "2022-11-28");
                conn.setRequestProperty("User-Agent", "AeroEE-Android/" + current);

                int code = conn.getResponseCode();
                if (code == HttpURLConnection.HTTP_NOT_FOUND) {
                    prefs.edit()
                        .putLong(KEY_LAST_CHECK_MS, System.currentTimeMillis())
                        .remove(KEY_CACHED_TAG)
                        .remove(KEY_CACHED_URL)
                        .apply();
                    Log.i(TAG, "No GitHub releases published yet (HTTP 404)");
                    emit(cb, STATUS_UP_TO_DATE, current, "", RELEASES_PAGE_URL);
                    return;
                }
                if (code != HttpURLConnection.HTTP_OK) {
                    Log.w(TAG, "GitHub releases check returned HTTP " + code);
                    if (cachedAvailable) {
                        emit(cb, STATUS_AVAILABLE, current, finalCachedTag, finalCachedUrl);
                    } else if (force) {
                        emit(cb, STATUS_ERROR, current, "", RELEASES_PAGE_URL);
                    }
                    return;
                }

                String body;
                try (InputStream in = conn.getInputStream()) {
                    body = readStreamLimited(in);
                }

                JSONArray releases = new JSONArray(body);
                String bestTag = null;
                String bestUrl = null;
                for (int i = 0; i < releases.length(); i++) {
                    JSONObject obj = releases.optJSONObject(i);
                    if (obj == null || obj.optBoolean("draft", false)) {
                        continue;
                    }
                    String tag = obj.optString("tag_name", "").trim();
                    String htmlUrl = obj.optString("html_url", "").trim();
                    if (tag.isEmpty() || !isAllowedReleaseUrl(htmlUrl)) {
                        continue;
                    }
                    if (bestTag == null || compareVersions(tag, bestTag) > 0) {
                        bestTag = tag;
                        bestUrl = htmlUrl;
                    }
                }

                long checkedAt = System.currentTimeMillis();
                if (bestTag != null && compareVersions(bestTag, current) > 0) {
                    prefs.edit()
                        .putLong(KEY_LAST_CHECK_MS, checkedAt)
                        .putString(KEY_CACHED_TAG, bestTag)
                        .putString(KEY_CACHED_URL, bestUrl)
                        .apply();
                    Log.i(TAG, "Update available: " + bestTag + " (current " + current + ")");
                    emit(cb, STATUS_AVAILABLE, current, bestTag, bestUrl);
                } else {
                    prefs.edit()
                        .putLong(KEY_LAST_CHECK_MS, checkedAt)
                        .remove(KEY_CACHED_TAG)
                        .remove(KEY_CACHED_URL)
                        .apply();
                    Log.i(TAG, "Up to date (current " + current + ")");
                    emit(cb, STATUS_UP_TO_DATE, current, "", RELEASES_PAGE_URL);
                }
            } catch (Exception e) {
                Log.w(TAG, "Update check failed: " + e.getMessage());
                if (force) {
                    emit(cb, STATUS_ERROR, current, "", RELEASES_PAGE_URL);
                }
            } finally {
                if (conn != null) {
                    conn.disconnect();
                }
                sInFlight.set(false);
            }
        }, "AeroEEUpdateCheck");
        worker.setDaemon(true);
        worker.start();
    }

    static void openReleasePage(Activity activity, String url) {
        if (activity == null) {
            return;
        }
        final String safeUrl = isAllowedReleaseUrl(url) ? url : RELEASES_PAGE_URL;
        activity.runOnUiThread(() -> {
            try {
                Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse(safeUrl));
                intent.addCategory(Intent.CATEGORY_BROWSABLE);
                activity.startActivity(intent);
            } catch (Exception e) {
                Log.w(TAG, "Failed opening release page: " + e.getMessage());
            }
        });
    }
}
