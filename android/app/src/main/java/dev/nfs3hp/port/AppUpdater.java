package dev.nfs3hp.port;

import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.os.Build;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import java.math.BigDecimal;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;

/**
 * The launcher's own updates, from the project's releases on GitHub.
 *
 * <p>The latest release is asked of GitHub's API at most once a day (its answer
 * kept with its ETag, so asking again costs nothing against the limit GitHub
 * sets on unsigned-in callers).  A release is newer when its tag, "v0.81", is a
 * larger number than this build's versionName: the project's versions are
 * decimals, 0.799 coming before 0.80.  Its one .apk is downloaded into the
 * cache and checked -- this package, signed by this app's key, a larger
 * version code, the size GitHub gave -- before Android's installer is handed
 * it (PackageInstaller; the player confirms, and Android asks once for leave
 * to install).  The same key keeps every data set and save where it is.
 *
 * <p>So the releases have to go on as they are: a tag "vX.YY", not a
 * pre-release, one .apk among the files, the version code growing.
 */
public final class AppUpdater
{
    private AppUpdater() {}

    /** The repository the releases come from. */
    static final String REPOSITORY = "ZloiKILLER/nfs3recompiled-android";
    private static final String LATEST = "https://api.github.com/repos/" + REPOSITORY + "/releases/latest";
    /** How long an answer counts before GitHub is asked again. */
    private static final long CHECK_INTERVAL_MS = 24L * 60 * 60 * 1000;
    private static final int TIMEOUT_MS = 15000;
    private static final String UPDATES_DIR = "updates";

    /** A release newer than this build. */
    public static final class Release
    {
        public final String version;
        public final String notes;
        final String apkName;
        final String apkUrl;
        final long apkSize;

        Release(String version, String notes, String apkName, String apkUrl, long apkSize)
        {
            this.version = version;
            this.notes = notes;
            this.apkName = apkName;
            this.apkUrl = apkUrl;
            this.apkSize = apkSize;
        }
    }

    /** A download or install that will not go on, said in a line. */
    static final class UpdateException extends IOException
    {
        UpdateException(String message)
        {
            super(message);
        }
    }

    interface Progress
    {
        /** Bytes so far of `total`; called from the downloading thread. */
        void onProgress(long done, long total);
    }

    /** This build's version, as the launcher shows it: 0.80. */
    static String installedVersion(Context context)
    {
        try
        {
            String name = context.getPackageManager().getPackageInfo(context.getPackageName(), 0).versionName;
            return name != null ? name : "";
        }
        catch (PackageManager.NameNotFoundException e)
        {
            return "";
        }
    }

    /** Whether the check at the launcher's start is due: switched on, and the
     *  last answer older than a day. */
    static boolean checkDue(Context context)
    {
        SharedPreferences preferences = GamePreferences.get(context);
        if (!preferences.getBoolean(GamePreferences.UPDATE_CHECK_AT_START, true))
            return false;
        long last = preferences.getLong(GamePreferences.UPDATE_CHECKED_AT, 0);
        long now = System.currentTimeMillis();
        return now < last || now - last >= CHECK_INTERVAL_MS;
    }

    /** The newer release the last answer named, without asking GitHub: what the
     *  launcher shows at once while the day is not up.  Null for none. */
    static Release known(Context context)
    {
        String body = GamePreferences.get(context).getString(GamePreferences.UPDATE_RELEASE, "");
        try
        {
            return body.isEmpty() ? null : newer(context, body);
        }
        catch (JSONException e)
        {
            return null;
        }
    }

    /** Asks GitHub for the latest release: the newer one, or null when this
     *  build is the latest.  Runs on the calling thread. */
    static Release check(Context context) throws IOException
    {
        SharedPreferences preferences = GamePreferences.get(context);
        HttpURLConnection connection = open(LATEST);
        connection.setRequestProperty("Accept", "application/vnd.github+json");
        String tag = preferences.getString(GamePreferences.UPDATE_ETAG, "");
        String kept = preferences.getString(GamePreferences.UPDATE_RELEASE, "");
        if (!tag.isEmpty() && !kept.isEmpty())
            connection.setRequestProperty("If-None-Match", tag);
        try
        {
            int code = connection.getResponseCode();
            String body;
            if (code == HttpURLConnection.HTTP_NOT_MODIFIED)
                body = kept;
            else if (code == HttpURLConnection.HTTP_OK)
            {
                try (InputStream in = connection.getInputStream())
                {
                    body = new String(readAll(in), StandardCharsets.UTF_8);
                }
                String etag = connection.getHeaderField("ETag");
                preferences.edit()
                    .putString(GamePreferences.UPDATE_RELEASE, body)
                    .putString(GamePreferences.UPDATE_ETAG, etag != null ? etag : "")
                    .apply();
            }
            else
                throw new IOException("GitHub answered " + code);
            preferences.edit().putLong(GamePreferences.UPDATE_CHECKED_AT, System.currentTimeMillis()).apply();
            return newer(context, body);
        }
        catch (JSONException e)
        {
            throw new IOException("GitHub's answer could not be read", e);
        }
        finally
        {
            connection.disconnect();
        }
    }

    /** The release in GitHub's answer if it is newer than this build and has
     *  an APK; null otherwise. */
    private static Release newer(Context context, String body) throws JSONException
    {
        JSONObject release = new JSONObject(body);
        if (release.optBoolean("draft") || release.optBoolean("prerelease"))
            return null;
        String version = release.optString("tag_name", "").replaceFirst("^[vV]", "");
        BigDecimal theirs = number(version);
        BigDecimal ours = number(installedVersion(context));
        if (theirs == null || ours == null || theirs.compareTo(ours) <= 0)
            return null;
        JSONArray assets = release.optJSONArray("assets");
        if (assets == null)
            return null;
        for (int i = 0; i < assets.length(); ++i)
        {
            JSONObject asset = assets.getJSONObject(i);
            String name = asset.optString("name", "");
            if (name.toLowerCase(Locale.ROOT).endsWith(".apk"))
                return new Release(version, release.optString("body", "").trim(), name,
                    asset.getString("browser_download_url"), asset.optLong("size", -1));
        }
        return null;
    }

    /** "0.80" as a number, or null when it is not one. */
    private static BigDecimal number(String version)
    {
        try
        {
            return new BigDecimal(version.trim());
        }
        catch (NumberFormatException e)
        {
            return null;
        }
    }

    /** The release's notes with GitHub's markdown taken off: what the launcher
     *  shows as plain text. */
    static String plainNotes(String notes)
    {
        StringBuilder out = new StringBuilder();
        for (String line : notes.replace("\r", "").split("\n"))
        {
            String plain = line.replaceFirst("^\\s*#+\\s*", "")
                .replace("**", "")
                .replace("__", "")
                .replace("`", "")
                .replaceFirst("^(\\s*)[-*]\\s+", "$1• ");
            out.append(plain).append('\n');
        }
        return out.toString().trim();
    }

    /** Downloads the release's APK into the cache, whole or not at all; the
     *  file.  Interrupting the thread cancels it. */
    static File download(Context context, Release release, Progress progress) throws IOException
    {
        File folder = new File(context.getCacheDir(), UPDATES_DIR);
        DataImporter.deleteRecursively(folder);
        if (!folder.mkdirs())
            throw new IOException("Could not create " + folder);
        String safeName = release.apkName.replaceAll("[^A-Za-z0-9._-]", "_");
        File part = new File(folder, safeName + ".part");
        File apk = new File(folder, safeName);
        HttpURLConnection connection = open(release.apkUrl);
        try
        {
            int code = connection.getResponseCode();
            if (code != HttpURLConnection.HTTP_OK)
                throw new IOException("GitHub answered " + code);
            long total = release.apkSize > 0 ? release.apkSize : connection.getContentLengthLong();
            long done = 0;
            try (InputStream in = connection.getInputStream(); OutputStream out = new FileOutputStream(part))
            {
                byte[] buffer = new byte[64 * 1024];
                long reported = 0;
                int n;
                while ((n = in.read(buffer)) >= 0)
                {
                    if (Thread.currentThread().isInterrupted())
                        throw new InterruptedIOException("Download cancelled");
                    out.write(buffer, 0, n);
                    done += n;
                    if (progress != null && done - reported >= 256 * 1024)
                    {
                        progress.onProgress(done, total);
                        reported = done;
                    }
                }
            }
            if (release.apkSize > 0 && done != release.apkSize)
                throw new IOException("The download stopped short: " + done + " of " + release.apkSize + " bytes");
            if (!part.renameTo(apk))
                throw new IOException("Could not keep the download");
            if (progress != null)
                progress.onProgress(done, total);
            return apk;
        }
        finally
        {
            connection.disconnect();
            if (part.exists() && !part.delete())
                part.deleteOnExit();
        }
    }

    /** What download left behind, gone: at the launcher's start. */
    static void clearDownloads(Context context)
    {
        try
        {
            DataImporter.deleteRecursively(new File(context.getCacheDir(), UPDATES_DIR));
        }
        catch (IOException e)
        {
            AppLog.w("AppUpdater", "Could not clear old downloads", e);
        }
    }

    /** Refuses an APK that is not this app's update: another package, another
     *  key, an older or the same version. */
    static void verify(Context context, File apk) throws IOException
    {
        PackageManager manager = context.getPackageManager();
        int flags = Build.VERSION.SDK_INT >= 28 ? PackageManager.GET_SIGNING_CERTIFICATES : PackageManager.GET_SIGNATURES;
        PackageInfo theirs = manager.getPackageArchiveInfo(apk.getPath(), flags);
        String wrong = context.getString(R.string.update_wrong_file);
        if (theirs == null)
            throw new UpdateException(wrong);
        PackageInfo ours;
        try
        {
            ours = manager.getPackageInfo(context.getPackageName(), flags);
        }
        catch (PackageManager.NameNotFoundException e)
        {
            throw new UpdateException(wrong);
        }
        if (!context.getPackageName().equals(theirs.packageName))
            throw new UpdateException(wrong + " (" + theirs.packageName + ")");
        if (versionCode(theirs) <= versionCode(ours))
            throw new UpdateException(wrong + " (version " + versionCode(theirs) + ")");
        Set<String> theirKeys = signers(theirs);
        if (theirKeys.isEmpty() || !theirKeys.equals(signers(ours)))
            throw new UpdateException(wrong + " (signature)");
    }

    @SuppressWarnings("deprecation")
    private static long versionCode(PackageInfo info)
    {
        return Build.VERSION.SDK_INT >= 28 ? info.getLongVersionCode() : info.versionCode;
    }

    /** The SHA-256 of each certificate that signed the package. */
    @SuppressWarnings("deprecation")
    private static Set<String> signers(PackageInfo info) throws IOException
    {
        Signature[] signatures;
        if (Build.VERSION.SDK_INT >= 28)
            signatures = info.signingInfo != null ? info.signingInfo.getApkContentsSigners() : null;
        else
            signatures = info.signatures;
        Set<String> out = new HashSet<>();
        if (signatures == null)
            return out;
        try
        {
            MessageDigest digest = MessageDigest.getInstance("SHA-256");
            for (Signature signature : signatures)
            {
                StringBuilder hex = new StringBuilder();
                for (byte b : digest.digest(signature.toByteArray()))
                    hex.append(String.format(Locale.ROOT, "%02x", b));
                out.add(hex.toString());
            }
        }
        catch (NoSuchAlgorithmException e)
        {
            throw new IOException(e);
        }
        return out;
    }

    /** Whether Android lets the launcher install: asked once, in the system's
     *  settings for this app. */
    static boolean mayInstall(Context context)
    {
        return context.getPackageManager().canRequestPackageInstalls();
    }

    /** Hands the APK to Android's installer.  The answer -- the confirmation
     *  to show, or why it failed -- comes to UpdateInstallReceiver. */
    static void install(Context context, File apk) throws IOException
    {
        PackageInstaller installer = context.getPackageManager().getPackageInstaller();
        PackageInstaller.SessionParams params =
            new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        params.setAppPackageName(context.getPackageName());
        params.setSize(apk.length());
        int id = installer.createSession(params);
        try (PackageInstaller.Session session = installer.openSession(id))
        {
            try (InputStream in = new FileInputStream(apk);
                 OutputStream out = session.openWrite("update.apk", 0, apk.length()))
            {
                byte[] buffer = new byte[64 * 1024];
                int n;
                while ((n = in.read(buffer)) >= 0)
                    out.write(buffer, 0, n);
                session.fsync(out);
            }
            int flags = PendingIntent.FLAG_UPDATE_CURRENT;
            if (Build.VERSION.SDK_INT >= 31)
                flags |= PendingIntent.FLAG_MUTABLE;  // the installer adds its status to it
            Intent answer = new Intent(context, UpdateInstallReceiver.class);
            PendingIntent pending = PendingIntent.getBroadcast(context, id, answer, flags);
            session.commit(pending.getIntentSender());
        }
        catch (IOException | RuntimeException e)
        {
            installer.abandonSession(id);
            throw e;
        }
    }

    private static HttpURLConnection open(String address) throws IOException
    {
        HttpURLConnection connection = (HttpURLConnection) new URL(address).openConnection();
        connection.setConnectTimeout(TIMEOUT_MS);
        connection.setReadTimeout(TIMEOUT_MS);
        connection.setInstanceFollowRedirects(true);
        connection.setRequestProperty("User-Agent", "nfs3hp-launcher");
        return connection;
    }

    private static byte[] readAll(InputStream in) throws IOException
    {
        java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
        byte[] buffer = new byte[16 * 1024];
        int n;
        while ((n = in.read(buffer)) >= 0)
            out.write(buffer, 0, n);
        return out.toByteArray();
    }
}
