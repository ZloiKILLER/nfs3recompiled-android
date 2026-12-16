package dev.nfs3hp.port;

import android.content.Context;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/** The app's log: android.util.Log in debug mode (the Advanced screen,
 *  DebugOptions), silent otherwise -- nothing written to the log at all.
 *  Each process says which it is as its first screen starts (configure);
 *  until then it stays silent.
 *
 *  In debug mode the lines also go to a file of the logs folder the Logs
 *  screen sends (LogBundle): launcher.log for the launcher's process,
 *  game-java.log for the game's.  Some phones (Xiaomi's HyperOS among them)
 *  keep an app's lines out of the system log, so without the file a report
 *  from one has none of them.  An exception nothing caught is written there
 *  too before the process dies as it would. */
public final class AppLog
{
    private static volatile boolean on;
    private static File file;
    private static final long LIMIT = 4L << 20;  // then the file is begun anew, the last one kept as *-previous
    private static Thread.UncaughtExceptionHandler previousHandler;
    private static boolean handlerSet;

    private AppLog()
    {
    }

    /** The launcher's process: launcher.log. */
    static void configure(Context context)
    {
        on = DebugOptions.enabled(context);
        useFile(context, "launcher.log", false);
    }

    static void setEnabled(boolean enabled)
    {
        on = enabled;
    }

    public static boolean enabled()
    {
        return on;
    }

    /** This process's lines to logs/`name` as well; `fresh` begins the file
     *  anew, the last one's kept as name-previous. */
    static synchronized void useFile(Context context, String name, boolean fresh)
    {
        File root = LogBundle.root(context);
        if (root == null)
            return;
        File folder = new File(root, LogBundle.DIRECTORY);
        File chosen = new File(folder, name);
        if (fresh && on && chosen.isFile())
            chosen.renameTo(previousOf(chosen));
        file = chosen;
        if (!handlerSet)
        {
            handlerSet = true;
            previousHandler = Thread.getDefaultUncaughtExceptionHandler();
            Thread.setDefaultUncaughtExceptionHandler((thread, error) -> {
                if (on)
                    toFile("F", "crash", "exception nothing caught, in thread \"" + thread.getName() + "\"", error);
                if (previousHandler != null)
                    previousHandler.uncaughtException(thread, error);
            });
        }
    }

    private static File previousOf(File chosen)
    {
        String name = chosen.getName();
        int dot = name.lastIndexOf('.');
        String previous = dot < 0 ? name + "-previous" : name.substring(0, dot) + "-previous" + name.substring(dot);
        return new File(chosen.getParentFile(), previous);
    }

    private static synchronized void toFile(String level, String tag, String message, Throwable error)
    {
        File target = file;
        if (target == null)
            return;
        try
        {
            File folder = target.getParentFile();
            if (folder != null && !folder.isDirectory())
                folder.mkdirs();
            if (target.length() > LIMIT)
                target.renameTo(previousOf(target));
            StringBuilder line = new StringBuilder();
            line.append(new SimpleDateFormat("MM-dd HH:mm:ss.SSS", Locale.ROOT).format(new Date()))
                .append(' ').append(android.os.Process.myPid())
                .append(' ').append(android.os.Process.myTid())
                .append(' ').append(level).append(' ').append(tag).append(": ").append(message).append('\n');
            if (error != null)
                line.append(Log.getStackTraceString(error)).append('\n');
            try (FileOutputStream out = new FileOutputStream(target, true))
            {
                out.write(line.toString().getBytes(StandardCharsets.UTF_8));
            }
        }
        catch (IOException | RuntimeException ignored)
        {
        }
    }

    static void v(String tag, String message)
    {
        if (on)
        {
            Log.v(tag, message);
            toFile("V", tag, message, null);
        }
    }

    static void d(String tag, String message)
    {
        if (on)
        {
            Log.d(tag, message);
            toFile("D", tag, message, null);
        }
    }

    static void i(String tag, String message)
    {
        if (on)
        {
            Log.i(tag, message);
            toFile("I", tag, message, null);
        }
    }

    static void w(String tag, String message)
    {
        if (on)
        {
            Log.w(tag, message);
            toFile("W", tag, message, null);
        }
    }

    static void w(String tag, String message, Throwable error)
    {
        if (on)
        {
            Log.w(tag, message, error);
            toFile("W", tag, message, error);
        }
    }

    static void e(String tag, String message)
    {
        if (on)
        {
            Log.e(tag, message);
            toFile("E", tag, message, null);
        }
    }

    static void e(String tag, String message, Throwable error)
    {
        if (on)
        {
            Log.e(tag, message, error);
            toFile("E", tag, message, error);
        }
    }
}
