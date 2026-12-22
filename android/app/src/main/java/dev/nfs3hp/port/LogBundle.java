package dev.nfs3hp.port;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.os.Build;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/** What the Logs screen exports and clears: the files the game's diagnostics
 *  write in its folder (logs/, and cars.bin and ai.bin from the traces that
 *  came before it), the app's own lines of the system log, what Android has on
 *  record of how the app's processes last ended, and a few lines about the
 *  phone and this build -- one zip for whoever reads it.  The system log has
 *  lines only while debug mode is on (AppLog, NFS_LOG); the ends and the
 *  game's crash.txt are there without it. */
final class LogBundle
{
    static final String DIRECTORY = "logs";
    private static final String[] LOOSE = { "cars.bin", "ai.bin" };
    private static final int LOGCAT_LIMIT = 8 << 20;
    private static final int EXITS = 10;

    private LogBundle()
    {
    }

    static File root(Context context)
    {
        return context.getExternalFilesDir(null);
    }

    /** The log files there are now. */
    static List<File> files(Context context)
    {
        List<File> found = new ArrayList<>();
        File root = root(context);
        if (root == null)
            return found;
        File[] inside = new File(root, DIRECTORY).listFiles();
        if (inside != null)
            for (File file : inside)
                if (file.isFile())
                    found.add(file);
        for (String name : LOOSE)
        {
            File file = new File(root, name);
            if (file.isFile())
                found.add(file);
        }
        return found;
    }

    static long bytes(List<File> files)
    {
        long total = 0;
        for (File file : files)
            total += file.length();
        return total;
    }

    /** The zip, written to out; how many log files are in it. */
    static int write(Context context, OutputStream out) throws IOException
    {
        List<File> files = files(context);
        try (ZipOutputStream zip = new ZipOutputStream(out))
        {
            put(zip, "device.txt", device(context).getBytes(StandardCharsets.UTF_8));
            byte[] log = logcat();
            if (log.length > 0)
                put(zip, "logcat.txt", log);
            if (Build.VERSION.SDK_INT >= 30)
                putExits(context, zip);
            byte[] buffer = new byte[64 << 10];
            for (File file : files)
            {
                zip.putNextEntry(new ZipEntry(DIRECTORY + "/" + file.getName()));
                try (InputStream in = new FileInputStream(file))
                {
                    int n;
                    while ((n = in.read(buffer)) > 0)
                        zip.write(buffer, 0, n);
                }
                zip.closeEntry();
            }
        }
        return files.size();
    }

    /** Deletes the log files and asks the system to forget the app's lines
     *  (it may say no); how many files went. */
    static int clear(Context context)
    {
        int deleted = 0;
        for (File file : files(context))
            if (file.delete())
                deleted++;
        try
        {
            new ProcessBuilder("logcat", "-c").redirectErrorStream(true).start().waitFor();
        }
        catch (IOException | InterruptedException ignored)
        {
        }
        return deleted;
    }

    private static void put(ZipOutputStream zip, String name, byte[] data) throws IOException
    {
        zip.putNextEntry(new ZipEntry(name));
        zip.write(data);
        zip.closeEntry();
    }

    /** The app's lines of the system log, as Android lets an app read its own. */
    private static byte[] logcat()
    {
        try
        {
            Process process = new ProcessBuilder("logcat", "-d", "-v", "threadtime").redirectErrorStream(true).start();
            byte[] text;
            try (InputStream in = process.getInputStream())
            {
                text = read(in);
            }
            process.destroy();
            return text;
        }
        catch (IOException e)
        {
            return new byte[0];
        }
    }

    private static byte[] read(InputStream in) throws IOException
    {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buffer = new byte[64 << 10];
        int n;
        while ((n = in.read(buffer)) > 0 && out.size() < LOGCAT_LIMIT)
            out.write(buffer, 0, n);
        return out.toByteArray();
    }

    /** exits.txt: how the app's processes last ended, as Android keeps it from 11
     *  on -- a crash, a freeze, or the phone taking the memory back, which leaves
     *  no trace of the game's own.  With it, where Android has one, the trace of
     *  a freeze (text) or of a native crash (a tombstone, protobuf). */
    @android.annotation.TargetApi(30)
    private static void putExits(Context context, ZipOutputStream zip) throws IOException
    {
        List<ApplicationExitInfo> exits;
        try
        {
            ActivityManager activities = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
            exits = activities.getHistoricalProcessExitReasons(context.getPackageName(), 0, EXITS);
        }
        catch (RuntimeException refused)
        {
            put(zip, "exits.txt", ("not told: " + refused + "\n").getBytes(StandardCharsets.UTF_8));
            return;
        }
        SimpleDateFormat time = new SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS", Locale.ROOT);
        StringBuilder text = new StringBuilder();
        for (int i = 0; i < exits.size(); ++i)
        {
            ApplicationExitInfo exit = exits.get(i);
            text.append(i + 1).append(". ").append(time.format(new Date(exit.getTimestamp())))
                .append(' ').append(exit.getProcessName()).append(" (").append(exit.getPid()).append("): ")
                .append(reason(exit.getReason())).append(", status ").append(exit.getStatus())
                .append(", importance ").append(exit.getImportance())
                .append(", memory ").append(exit.getPss()).append(" KB pss, ").append(exit.getRss()).append(" KB rss");
            if (exit.getDescription() != null)
                text.append("\n   ").append(exit.getDescription());
            boolean freeze = exit.getReason() == ApplicationExitInfo.REASON_ANR;
            if (freeze || Build.VERSION.SDK_INT >= 31 && exit.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE)
            {
                String name = "exit-" + (i + 1) + (freeze ? "-anr.txt" : "-tombstone.pb");
                try (InputStream in = exit.getTraceInputStream())
                {
                    byte[] trace = in == null ? new byte[0] : read(in);
                    if (trace.length > 0)
                    {
                        put(zip, name, trace);
                        text.append("\n   trace: ").append(name);
                    }
                }
                catch (IOException | RuntimeException e)
                {
                    text.append("\n   no trace: ").append(e);
                }
            }
            text.append('\n');
        }
        put(zip, "exits.txt", text.toString().getBytes(StandardCharsets.UTF_8));
    }

    private static String reason(int reason)
    {
        switch (reason)
        {
            case ApplicationExitInfo.REASON_EXIT_SELF: return "ended itself";
            case ApplicationExitInfo.REASON_SIGNALED: return "killed by a signal";
            case ApplicationExitInfo.REASON_LOW_MEMORY: return "killed for low memory";
            case ApplicationExitInfo.REASON_CRASH: return "Java crash";
            case ApplicationExitInfo.REASON_CRASH_NATIVE: return "native crash";
            case ApplicationExitInfo.REASON_ANR: return "froze (ANR)";
            case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE: return "failed to start";
            case ApplicationExitInfo.REASON_PERMISSION_CHANGE: return "a permission changed";
            case ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE: return "too much used";
            case ApplicationExitInfo.REASON_USER_REQUESTED: return "ended by the player";
            case ApplicationExitInfo.REASON_USER_STOPPED: return "the user stopped";
            case ApplicationExitInfo.REASON_DEPENDENCY_DIED: return "a dependency died";
            default: return "reason " + reason;
        }
    }

    private static String device(Context context)
    {
        StringBuilder text = new StringBuilder();
        try
        {
            PackageInfo info = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            text.append("app: ").append(info.packageName).append(' ').append(info.versionName)
                .append(" (").append(info.versionCode).append(")\n");
        }
        catch (Exception ignored)
        {
        }
        text.append("phone: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL)
            .append(" (").append(Build.DEVICE).append(")\n");
        text.append("android: ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT).append(")\n");
        text.append("abi: ").append(String.join(", ", Build.SUPPORTED_ABIS)).append('\n');
        text.append("debug mode: ").append(DebugOptions.enabled(context)).append('\n');
        SharedPreferences preferences = GamePreferences.get(context);
        Map<String, ?> all = new TreeMap<>(preferences.getAll());
        for (Map.Entry<String, ?> entry : all.entrySet())
            if (entry.getKey().startsWith("debug_"))
                text.append(entry.getKey()).append(" = ").append(entry.getValue()).append('\n');
        return text.toString();
    }
}
