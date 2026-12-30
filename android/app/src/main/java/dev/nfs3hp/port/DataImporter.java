package dev.nfs3hp.port;

import android.content.ContentResolver;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.os.storage.StorageManager;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.system.ErrnoException;
import android.system.OsConstants;
import android.text.format.Formatter;

import java.io.BufferedInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.UUID;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Copies the game's data into the app's private external storage
 * (getExternalFilesDir(null), which is what SDL_GetAndroidExternalStoragePath()
 * returns and what nfs3hp_main.cpp points nfs::File's data directory at).
 *
 * The game needs the disc's fedata/ and gamedata/ and nothing else (around
 * 430 MB): picked once -- a folder, a ZIP or a disc image -- and copied.  The
 * install's paths and language, which the original read from install.win, the
 * port gives itself (installPathsSet), and it looks for no game disc.
 */
final class DataImporter
{
    private DataImporter() {}

    /** The folders copied from the picked data, in the order checked/copied: all the game takes. */
    private static final String[] USER_DATA_DIRS = { "fedata", "gamedata" };
    /* The last ghost and replay the game keeps beside its folders: they are the
     * set's own -- its cars, its tracks -- so they move with it. */
    private static final String[] USER_DATA_FILES = { "ghost.gst", "replay.rp3" };

    /** One representative file per required subfolder: enough to tell "imported"
     * from "not imported" without walking the whole 430 MB tree on every launch.
     * For fedata, the main menu, which the game opens at every start -- not
     * config/config.dat, which is no file of the disc's: the game makes it the
     * first time it runs, so folders copied straight off the disc lack it. */
    private static final String[] USER_DATA_MARKERS = {
        "fedata/menus/main.mnu",
        "gamedata/tracks/trk000/sky.fsh",
    };

    /** Retail render resources bundled to complete otherwise partial imports. */
    private static final String RENDER_ASSET_DIR = "gamefiles/render/pc";
    private static final String USER_DATA_COMPLETE = ".user-data-complete";
    /* That mark while the set is being deleted. */
    private static final String USER_DATA_DELETED = ".user-data-deleted";
    /** What older versions put next to the data and the game no longer takes:
     *  the original's executable and DLLs (the disc check found the first),
     *  the path table, its completion mark, and the Glide drivers' folder. */
    private static final String[] LEFTOVERS = {
        "nfs3.exe", "eacsnd.dll", "voodoo2a.dll", "softtria.dll", "install.win",
        ".bundled-assets-complete", "drivers",
    };

    static boolean isUserDataPresent(File root)
    {
        if (!new File(root, USER_DATA_COMPLETE).isFile())
            return false;
        for (String marker : USER_DATA_MARKERS)
        {
            if (!holdsFile(root, marker))
                return false;
        }
        return true;
    }

    /* Whether the file is there, its name in any case: a disc names everything
     * in capitals, the copy keeps the names it found, and the game finds its
     * files whatever their case (file.cpp). */
    private static boolean holdsFile(File root, String path)
    {
        File at = root;
        for (String name : path.split("/"))
        {
            File next = new File(at, name);
            if (!next.exists())
            {
                next = null;
                String[] names = at.list();
                if (names != null)
                    for (String candidate : names)
                        if (candidate.equalsIgnoreCase(name))
                        {
                            next = new File(at, candidate);
                            break;
                        }
                if (next == null)
                    return false;
            }
            at = next;
        }
        return at.isFile();
    }

    /** Deletes what older versions left in a data set's folder (LEFTOVERS): a
     *  set is moved by its fedata/ and gamedata/ alone, and a folder emptied of
     *  them is removed. */
    static void removeLeftovers(File root) throws IOException
    {
        for (String name : LEFTOVERS)
            deleteRecursively(childIgnoringCase(root, name));
    }

    interface ProgressListener
    {
        /** How far along the import is: `done` of `total`, in bytes -- of the
         *  files copied, or of the archive read -- and the file it is on.  A
         *  total of 0 or less is not known: with no file yet, the source is
         *  still being measured; with one, it does not say its size.  Called
         *  from a background thread; implementations that touch views must
         *  post back to the UI thread themselves. */
        void onProgress(long done, long total, String currentPath);

        /** `done` of `total` as a percentage, or -1 while the total is unknown. */
        static int percent(long done, long total)
        {
            return total > 0 ? (int) Math.max(0, Math.min(100, done * 100 / total)) : -1;
        }
    }

    /** Kept free beside the data itself: for its folders, for what the last block
     *  of each file wastes, and for the new copy of a file being replaced, which
     *  lies beside the old one until it is whole. */
    private static final long SPACE_RESERVE = 32L << 20;
    /** What the game's folders take on the retail disc, about: for a source that
     *  does not say how much it holds. */
    private static final long USUAL_SIZE = 480L * 1000 * 1000;

    private interface Copying
    {
        /** Copies the data; size[0] is to say how much that is, once it is known. */
        void run(long[] size) throws IOException;
    }

    /** What every import does, whatever it is from: one that runs out of space
     *  says how much it needs, one that went through is written to the log. */
    private static void runImport(Context context, File destRoot, Copying copying) throws IOException
    {
        long started = System.nanoTime();
        long[] size = { 0 };
        try
        {
            copying.run(size);
        }
        catch (IOException e)
        {
            if (!isOutOfSpace(e))
                throw e;
            // What was copied so far is deleted, or replaced by the next import: it counts as free.
            long held = dataHeld(destRoot)[1];
            throw noSpace(context, Math.max(size[0] > 0 ? size[0] : USUAL_SIZE, held) + SPACE_RESERVE,
                destRoot.getUsableSpace() + held, e);
        }
        if (AppLog.enabled())
            logImport(context, destRoot, (System.nanoTime() - started) / 1000000);
    }

    private static boolean isOutOfSpace(Throwable e)
    {
        for (; e != null; e = e.getCause())
            if (e instanceof ErrnoException && ((ErrnoException) e).errno == OsConstants.ENOSPC)
                return true;
        return false;
    }

    private static IOException noSpace(Context context, long need, long free, Throwable cause)
    {
        Context strings = LocaleHelper.wrap(context);
        return new IOException(strings.getString(R.string.error_no_space,
            Formatter.formatShortFileSize(strings, need), Formatter.formatShortFileSize(strings, free)), cause);
    }

    /** Refuses an import of `size` bytes there is no room for, before anything is
     *  copied.  Android can make room by clearing the apps' caches, and is asked to
     *  when what is free now is too little.  If it does not answer, the import goes
     *  on. */
    private static void checkSpace(Context context, File destRoot, long size) throws IOException
    {
        // The files there already are replaced: their room is the import's.
        long need = size + SPACE_RESERVE - dataHeld(destRoot)[1];
        long free = destRoot.getUsableSpace();
        if (free >= need)
            return;
        try
        {
            StorageManager storage = context.getSystemService(StorageManager.class);
            UUID volume = storage.getUuidForPath(destRoot);
            long allocatable = storage.getAllocatableBytes(volume);
            if (allocatable >= need)
            {
                storage.allocateBytes(volume, need);
                return;
            }
            free = Math.max(free, allocatable);
        }
        catch (IOException | RuntimeException e)
        {
            AppLog.w("DataImporter", "Could not ask Android for " + need + " bytes, " + free + " are free", e);
            return;
        }
        throw noSpace(context, need, free, null);
    }

    /** How many files the game's folders in `root` hold, and how many bytes. */
    private static long[] dataHeld(File root)
    {
        long[] held = { 0, 0 };
        for (String name : USER_DATA_DIRS)
            count(childIgnoringCase(root, name), held);
        return held;
    }

    private static void count(File file, long[] held)
    {
        if (file.isFile())
        {
            ++held[0];
            held[1] += file.length();
            return;
        }
        File[] children = file.listFiles();
        if (children != null)
            for (File child : children)
                count(child, held);
    }

    /** How long an import took, and which of the retail disc's files it did not
     *  bring: the player is not told, for another edition may lack some. */
    private static void logImport(Context context, File root, long milliseconds)
    {
        long[] held = dataHeld(root);
        AppLog.i("DataImporter", "Imported in " + milliseconds + " ms: " + held[0] + " files, " + held[1] + " bytes");
        try
        {
            List<String> missing = missingFiles(context, root);
            if (!missing.isEmpty())
                AppLog.w("DataImporter", "The import lacks " + missing.size() + " of the retail disc's files: "
                    + String.join(", ", missing));
        }
        catch (IOException e)
        {
            AppLog.w("DataImporter", "Could not check the import for missing files", e);
        }
    }

    /** Copies fedata/ and gamedata/ out of the SAF tree the user picked.  Runs
     * entirely on the calling thread -- callers are expected to invoke this from
     * a background thread. */
    static void importFromTree(Context context, Uri treeUri, File destRoot, ProgressListener listener)
        throws IOException
    {
        runImport(context, destRoot, size -> copyFromTree(context, treeUri, destRoot, listener, size));
    }

    private static void copyFromTree(Context context, Uri treeUri, File destRoot, ProgressListener listener,
                                     long[] size)
        throws IOException
    {
        Context strings = LocaleHelper.wrap(context);
        ContentResolver resolver = context.getContentResolver();
        List<Picked> picked;
        try
        {
            picked = children(resolver, treeUri, DocumentsContract.getTreeDocumentId(treeUri), "");
        }
        catch (IOException | IllegalArgumentException e)
        {
            throw new IOException(strings.getString(R.string.importer_open_folder_failed), e);
        }

        removeCompletionMarker(destRoot, USER_DATA_COMPLETE);
        /* Everything found and measured before anything is copied, so the
         * copy can say how far along it is. */
        if (listener != null)
            listener.onProgress(0, -1, "");
        List<Picked> sources = new ArrayList<>();
        for (String name : USER_DATA_DIRS)
        {
            Picked folder = findIgnoringCase(picked, name);
            if (folder == null || !folder.isFolder)
                throw new IOException(strings.getString(R.string.importer_missing_subfolder, name));
            folder.destination = new File(destRoot, name);
            sources.add(folder);
            listTree(resolver, treeUri, folder, name, sources);
        }
        for (Picked source : sources)
            size[0] += source.size;
        checkSpace(context, destRoot, size[0]);
        copyTree(resolver, treeUri, sources, size[0], listener);
        copyMissingRender(context, destRoot);
        writeImportDefaults(destRoot);
        writeCompletionMarker(destRoot, USER_DATA_COMPLETE);
    }

    /** The retail disc's files an import should have brought, one lower-case
     *  path a line (tools/make_data_manifest.py). */
    private static final String MANIFEST = "game-data-manifest.txt";

    /** Files of the game the imported data lacks, compared without case, as the
     *  game compares names.  An import copies a folder faithfully, missing
     *  files and all, and the game only finds one gone when it needs it --
     *  half way into loading a race, where it stops with "OPEN FAILED".  The
     *  list leaves out language files, speech, saves and settings, so another
     *  edition of the game is not taken for an incomplete copy.  Runs on the
     *  calling thread: a walk of about a thousand files. */
    static List<String> missingFiles(Context context, File root) throws IOException
    {
        // Also repair sets imported by an older APK. The helper preserves files
        // supplied by the player and follows their directory letter case.
        copyMissingRender(context, root);
        Set<String> present = new HashSet<>();
        File[] tops = root.listFiles();
        if (tops == null && root.exists())
            throw new IOException("Could not list directory: " + root);
        if (tops != null)
            for (File top : tops)
            {
                String name = top.getName().toLowerCase(Locale.ROOT);
                if (top.isDirectory() && (name.equals("fedata") || name.equals("gamedata")))
                    collect(top, name, present);
            }
        List<String> missing = new ArrayList<>();
        try (BufferedReader in = new BufferedReader(new InputStreamReader(
                context.getAssets().open(MANIFEST), StandardCharsets.UTF_8)))
        {
            String line;
            while ((line = in.readLine()) != null)
            {
                line = line.trim();
                if (!line.isEmpty() && !line.startsWith("#") && !present.contains(line))
                    missing.add(line);
            }
        }
        return missing;
    }

    static File childIgnoringCase(File parent, String name)
    {
        File exact = new File(parent, name);
        if (exact.exists())
            return exact;
        String[] children = parent.list();
        if (children != null)
            for (String child : children)
                if (child.equalsIgnoreCase(name))
                    return new File(parent, child);
        return exact;
    }

    /** Fill missing PC render files from the original disc. Imported versions
     * always take precedence, including when their names use upper case. */
    static void copyMissingRender(Context context, File root) throws IOException
    {
        File gameData = childIgnoringCase(root, "gamedata");
        if (!gameData.isDirectory())
            return;
        File render = childIgnoringCase(gameData, "render");
        File pc = childIgnoringCase(render, "pc");
        if (!pc.isDirectory() && !pc.mkdirs())
            throw new IOException("Could not create render directory: " + pc);
        String[] names = context.getAssets().list(RENDER_ASSET_DIR);
        if (names == null || names.length == 0)
            throw new IOException("Bundled render files are missing from the APK");
        for (String name : names)
        {
            File dst = childIgnoringCase(pc, name);
            if (dst.exists())
            {
                if (!dst.isFile())
                    throw new IOException("Render destination is not a file: " + dst);
                continue;
            }
            File part = new File(pc, name + ".part");
            try (InputStream in = context.getAssets().open(RENDER_ASSET_DIR + "/" + name))
            {
                copyFileAtomically(in, part, dst, null);
            }
        }
    }

    private static void collect(File folder, String path, Set<String> into) throws IOException
    {
        File[] children = folder.listFiles();
        if (children == null)
            throw new IOException("Could not list directory: " + folder);
        for (File child : children)
        {
            String name = path + "/" + child.getName().toLowerCase(Locale.ROOT);
            if (child.isDirectory())
                collect(child, name, into);
            else
                into.add(name);
        }
    }

    /** What an import left missing, as the launcher tells the player: how many,
     *  and the first few by name. */
    static String describeMissing(Context context, List<String> missing)
    {
        final int shown = 8;
        StringBuilder list = new StringBuilder();
        for (int i = 0; i < missing.size() && i < shown; ++i)
            list.append(i == 0 ? "" : "\n").append(missing.get(i));
        if (missing.size() > shown)
            list.append("\n").append(context.getString(R.string.data_missing_more, missing.size() - shown));
        return context.getString(R.string.data_missing_message, missing.size(), list.toString());
    }

    /* The controls and View Distance a new game starts with, into the settings
     * file just copied (ControlProfile.writeImportDefaults).  An import is not
     * worth failing over them: the game runs on the file as it came.  Data
     * copied straight off the disc brings no settings file; it gets the same
     * at the game's first start, when the game makes one
     * (NFS3Activity.onFirstSettings). */
    private static void writeImportDefaults(File root)
    {
        try
        {
            ControlProfile.writeImportDefaults(root);
        }
        catch (IOException e)
        {
            AppLog.w("DataImporter", "Could not write the imported game's starting settings", e);
        }
    }

    /** Imports fedata/ and gamedata/ from a ZIP. The archive
     * may contain those folders directly or beneath one wrapping directory. */
    static void importFromZip(Context context, Uri zipUri, File destRoot, ProgressListener listener)
        throws IOException
    {
        // No check of the space first: the archive may hold much more than the game.
        runImport(context, destRoot, size -> copyFromZip(context, zipUri, destRoot, listener));
    }

    private static void copyFromZip(Context context, Uri zipUri, File destRoot, ProgressListener listener)
        throws IOException
    {
        Context strings = LocaleHelper.wrap(context);
        ContentResolver resolver = context.getContentResolver();
        /* How far along is how much of the archive has been read: an archive
         * read from start to end states no total of what it unpacks to. */
        final long total = documentSize(resolver, zipUri);

        removeCompletionMarker(destRoot, USER_DATA_COMPLETE);
        try (InputStream opened = resolver.openInputStream(zipUri))
        {
            if (opened == null)
                throw new IOException(strings.getString(R.string.importer_open_zip_failed));
            // The ZIP reader asks for 512 bytes at a time, each a call to the system or to the app the file comes from.
            final CountingInputStream raw = new CountingInputStream(new BufferedInputStream(opened, 64 * 1024));
            try (ZipInputStream zip = new ZipInputStream(raw, StandardCharsets.ISO_8859_1))
            {
                ZipEntry entry;
                while ((entry = nextEntry(zip)) != null)
                {
                    throwIfInterrupted();
                    String relativePath = zipUserDataPath(entry.getName());
                    if (relativePath == null)
                    {
                        zip.closeEntry();
                        continue;
                    }

                    File destination = checkedChild(destRoot, relativePath);
                    if (entry.isDirectory())
                    {
                        if (!destination.isDirectory() && !destination.mkdirs())
                            throw new IOException("Could not create directory: " + destination);
                    }
                    else
                    {
                        File parent = destination.getParentFile();
                        if (parent == null || (!parent.isDirectory() && !parent.mkdirs()))
                            throw new IOException("Could not create directory for: " + destination);
                        File part = new File(parent, destination.getName() + ".part");
                        copyFileAtomically(zip, part, destination, (n) -> {
                            if (listener != null)
                                listener.onProgress(raw.count, total, destination.getPath());
                        });
                        if (listener != null)
                            listener.onProgress(raw.count, total, destination.getPath());
                    }
                    zip.closeEntry();
                }
            }
        }

        copyMissingRender(context, destRoot);
        writeImportDefaults(destRoot);
        writeCompletionMarker(destRoot, USER_DATA_COMPLETE);
        if (!isUserDataPresent(destRoot))
        {
            removeCompletionMarker(destRoot, USER_DATA_COMPLETE);
            throw new IOException(strings.getString(R.string.importer_zip_missing_files));
        }
    }

    /** The archive's next entry, or null after the last.  A ZIP made on Windows
     *  has its names in the maker's own code page and does not say so; read as
     *  UTF-8 they stop the reader, so archives are opened as ISO-8859-1, which
     *  has a letter for every byte.  The game's own names are plain ASCII, and
     *  a name marked as UTF-8 is still read as that. */
    static ZipEntry nextEntry(ZipInputStream zip) throws IOException
    {
        try
        {
            return zip.getNextEntry();
        }
        catch (IllegalArgumentException e)
        {
            throw new IOException("Bad file name in the archive", e);
        }
    }

    /** Imports fedata/ and gamedata/ straight out of a CD
     *  image -- an .iso, or the .bin (.img) of a BIN/CUE pair -- read in place
     *  (DiscImage), the folders found at the disc's root as on the retail disc.
     *  Picking the CUE sheet itself says to pick its BIN: the sheet only names
     *  it, and a picked file gives access to that file alone. */
    static void importFromDiscImage(Context context, Uri imageUri, File destRoot, ProgressListener listener)
        throws IOException
    {
        runImport(context, destRoot, size -> copyFromDiscImage(context, imageUri, destRoot, listener, size));
    }

    private static void copyFromDiscImage(Context context, Uri imageUri, File destRoot, ProgressListener listener,
                                          long[] size)
        throws IOException
    {
        Context strings = LocaleHelper.wrap(context);
        ContentResolver resolver = context.getContentResolver();
        removeCompletionMarker(destRoot, USER_DATA_COMPLETE);
        if (listener != null)
            listener.onProgress(0, -1, "");
        try (ParcelFileDescriptor descriptor = resolver.openFileDescriptor(imageUri, "r"))
        {
            if (descriptor == null)
                throw new IOException(strings.getString(R.string.importer_open_image_failed));
            try (FileInputStream file = new FileInputStream(descriptor.getFileDescriptor()))
            {
                java.nio.channels.FileChannel channel = file.getChannel();
                DiscImage disc = DiscImage.open(channel);
                if (disc == null)
                {
                    throw new IOException(strings.getString(DiscImage.looksLikeCueSheet(channel)
                        ? R.string.importer_image_cue : R.string.importer_image_not_disc));
                }
                DiscImage.Entry[] sources = new DiscImage.Entry[USER_DATA_DIRS.length];
                long total = 0;
                for (int i = 0; i < USER_DATA_DIRS.length; ++i)
                {
                    throwIfInterrupted();
                    DiscImage.Entry src = disc.find(disc.root(), USER_DATA_DIRS[i]);
                    if (src == null || !src.directory)
                        throw new IOException(strings.getString(R.string.importer_image_missing_files));
                    sources[i] = src;
                    total += discTreeSize(disc, src);
                }
                size[0] = total;
                checkSpace(context, destRoot, total);
                long[] bytesCopied = { 0 };
                for (int i = 0; i < USER_DATA_DIRS.length; ++i)
                    copyDiscTree(disc, sources[i], new File(destRoot, USER_DATA_DIRS[i]), listener, bytesCopied, total);
            }
        }
        catch (DiscImage.TruncatedException e)
        {
            throw new IOException(strings.getString(R.string.importer_image_truncated), e);
        }
        copyMissingRender(context, destRoot);
        writeImportDefaults(destRoot);
        writeCompletionMarker(destRoot, USER_DATA_COMPLETE);
        if (!isUserDataPresent(destRoot))
        {
            removeCompletionMarker(destRoot, USER_DATA_COMPLETE);
            throw new IOException(strings.getString(R.string.importer_image_missing_files));
        }
    }

    private static long discTreeSize(DiscImage disc, DiscImage.Entry folder) throws IOException
    {
        long size = 0;
        for (DiscImage.Entry child : disc.list(folder))
            size += child.directory ? discTreeSize(disc, child) : child.size;
        return size;
    }

    /** A folder of the disc copied, its names in lower case. */
    private static void copyDiscTree(DiscImage disc, DiscImage.Entry folder, File dstDir, ProgressListener listener,
                                     long[] bytesCopied, long total)
        throws IOException
    {
        if (!dstDir.isDirectory() && !dstDir.mkdirs())
            throw new IOException("Could not create directory: " + dstDir);
        for (DiscImage.Entry child : disc.list(folder))
        {
            throwIfInterrupted();
            String name = child.name.toLowerCase(Locale.ROOT);
            File dstChild = checkedChild(dstDir, name);
            if (child.directory)
            {
                copyDiscTree(disc, child, dstChild, listener, bytesCopied, total);
                continue;
            }
            File part = new File(dstDir, name + ".part");
            final long baseBytes = bytesCopied[0];
            try (InputStream in = disc.open(child))
            {
                bytesCopied[0] = baseBytes + copyFileAtomically(in, part, dstChild, (n) -> {
                    if (listener != null)
                        listener.onProgress(baseBytes + n, total, dstChild.getPath());
                });
            }
            if (listener != null)
                listener.onProgress(bytesCopied[0], total, dstChild.getPath());
        }
    }

    /** Moves the complete user-data payload between roots. Each entry stays on
     * the same filesystem and is renamed atomically, matching file imports. */
    static void moveUserData(File sourceRoot, File destRoot) throws IOException
    {
        if (!destRoot.isDirectory() && !destRoot.mkdirs())
            throw new IOException("Could not create directory: " + destRoot);

        List<String> moved = new ArrayList<>();
        try
        {
            for (String name : USER_DATA_DIRS)
            {
                File source = childIgnoringCase(sourceRoot, name);
                if (!source.exists())
                    continue;
                File destination = new File(destRoot, name);
                if (destination.exists())
                    throw new IOException("Data-set destination already exists: " + destination);
                Files.move(source.toPath(), destination.toPath(), StandardCopyOption.ATOMIC_MOVE);
                moved.add(name);
            }
            for (String name : USER_DATA_FILES)
            {
                File source = childIgnoringCase(sourceRoot, name);
                if (!source.isFile())
                    continue;
                /* One already there was left by no set (the root's before any
                 * set was active): the set's own takes its place. */
                File destination = childIgnoringCase(destRoot, name);
                if (destination.exists() && !destination.delete())
                    throw new IOException("Could not replace: " + destination);
                destination = new File(destRoot, name);
                Files.move(source.toPath(), destination.toPath(), StandardCopyOption.ATOMIC_MOVE);
                moved.add(name);
            }
            File sourceMarker = new File(sourceRoot, USER_DATA_COMPLETE);
            File destinationMarker = new File(destRoot, USER_DATA_COMPLETE);
            Files.move(sourceMarker.toPath(), destinationMarker.toPath(), StandardCopyOption.ATOMIC_MOVE);
            moved.add(USER_DATA_COMPLETE);
        }
        catch (IOException e)
        {
            for (int i = moved.size() - 1; i >= 0; --i)
            {
                String name = moved.get(i);
                File movedFile = new File(destRoot, name);
                if (!movedFile.exists())
                    continue;
                try
                {
                    Files.move(movedFile.toPath(), new File(sourceRoot, name).toPath(),
                        StandardCopyOption.ATOMIC_MOVE);
                }
                catch (IOException ignored)
                {
                    // Preserve the original failure. A later data check will
                    // refuse to launch if rollback could not restore a marker.
                }
            }
            throw e;
        }
    }

    /** Whether the folder has the mark of a complete set, which a move takes
     *  last: a set still being moved out of a folder leaves the mark there. */
    static boolean hasCompletionMarker(File root)
    {
        return new File(root, USER_DATA_COMPLETE).isFile();
    }

    /** Whether moveUserData from `source` to `dest` was cut short: the mark
     *  still in the source, the first folder already gone from it, and each
     *  folder in one of the two. */
    static boolean isMoveCutShort(File source, File dest)
    {
        if (!hasCompletionMarker(source) || !childIgnoringCase(dest, USER_DATA_DIRS[0]).exists())
            return false;
        for (String name : USER_DATA_DIRS)
        {
            if (childIgnoringCase(source, name).exists() == childIgnoringCase(dest, name).exists())
                return false;
        }
        return true;
    }

    /** Whether anything of a set lies in the folder, its mark aside. */
    static boolean holdsUserData(File root)
    {
        for (String[] names : new String[][] { USER_DATA_DIRS, USER_DATA_FILES })
            for (String name : names)
                if (childIgnoringCase(root, name).exists())
                    return true;
        return false;
    }

    /** Moves what `source` has of a set and `dest` lacks; nothing in `dest` is
     *  replaced, and what it has already stays in `source`. */
    static void moveMissing(File source, File dest) throws IOException
    {
        for (String[] names : new String[][] { USER_DATA_DIRS, USER_DATA_FILES })
            for (String name : names)
            {
                File from = childIgnoringCase(source, name);
                if (from.exists() && !childIgnoringCase(dest, name).exists())
                    Files.move(from.toPath(), new File(dest, name).toPath(), StandardCopyOption.ATOMIC_MOVE);
            }
    }

    /** Takes back a set moveUserData put, whole or in part, into `parked`.  The
     *  mark goes first here: without it in `parked`, a second interruption is
     *  seen to be one of this move, and goes on from where it was. */
    static void takeBack(File parked, File root) throws IOException
    {
        if (hasCompletionMarker(parked))
            Files.move(new File(parked, USER_DATA_COMPLETE).toPath(), new File(root, USER_DATA_COMPLETE).toPath(),
                StandardCopyOption.ATOMIC_MOVE);
        moveMissing(parked, root);
    }

    /** The first step of deleting a set: its mark renamed.  From here on the data
     *  counts as none, and finishDelete deletes it. */
    static void markDeleted(File root) throws IOException
    {
        if (hasCompletionMarker(root))
            Files.move(new File(root, USER_DATA_COMPLETE).toPath(), new File(root, USER_DATA_DELETED).toPath(),
                StandardCopyOption.ATOMIC_MOVE);
    }

    /** Whether the data in `root` is what is left of a set being deleted: no set
     *  was imported over it since. */
    static boolean isDeleteCutShort(File root)
    {
        return new File(root, USER_DATA_DELETED).isFile() && !hasCompletionMarker(root);
    }

    /** Deletes the data of a set marked as deleted, the mark last. */
    static void finishDelete(File root) throws IOException
    {
        if (isDeleteCutShort(root))
        {
            for (String name : USER_DATA_DIRS)
                deleteRecursively(childIgnoringCase(root, name));
            for (String name : USER_DATA_FILES)
                deleteRecursively(childIgnoringCase(root, name));
        }
        deleteRecursively(new File(root, USER_DATA_DELETED));
    }

    /** Deletes the folders an import copies: what one that failed left, where
     *  there was no data before it. */
    static void deleteCopied(File root) throws IOException
    {
        for (String name : USER_DATA_DIRS)
            deleteRecursively(childIgnoringCase(root, name));
    }

    static void deleteRecursively(File file) throws IOException
    {
        if (!file.exists())
            return;
        if (file.isDirectory())
        {
            File[] children = file.listFiles();
            if (children == null)
                throw new IOException("Could not list directory: " + file);
            for (File child : children)
                deleteRecursively(child);
        }
        if (!file.delete())
            throw new IOException("Could not delete: " + file);
    }

    private static String zipUserDataPath(String entryName) throws IOException
    {
        String normalized = entryName.replace('\\', '/');
        if (normalized.startsWith("/") || normalized.indexOf('\0') >= 0)
            throw new IOException("Unsafe ZIP entry: " + entryName);

        String[] rawParts = normalized.split("/");
        ArrayList<String> parts = new ArrayList<>();
        for (String part : rawParts)
        {
            if (part.isEmpty() || ".".equals(part))
                continue;
            if ("..".equals(part))
                throw new IOException("Unsafe ZIP entry: " + entryName);
            parts.add(part);
        }

        int dataIndex = -1;
        String dataDir = null;
        for (int i = 0; i < parts.size(); ++i)
        {
            for (String candidate : USER_DATA_DIRS)
            {
                if (candidate.equalsIgnoreCase(parts.get(i)))
                {
                    dataIndex = i;
                    dataDir = candidate;
                    break;
                }
            }
            if (dataIndex >= 0)
                break;
        }
        if (dataIndex < 0)
            return null;

        StringBuilder relative = new StringBuilder(dataDir);
        for (int i = dataIndex + 1; i < parts.size(); ++i)
            relative.append(File.separatorChar).append(parts.get(i));
        return relative.toString();
    }

    private static File checkedChild(File root, String relativePath) throws IOException
    {
        File child = new File(root, relativePath);
        String rootPath = root.getCanonicalPath() + File.separator;
        String childPath = child.getCanonicalPath();
        if (!childPath.startsWith(rootPath))
            throw new IOException("Unsafe ZIP entry: " + relativePath);
        return child;
    }

    /** A file or folder of the picked tree, and where it is to go. */
    private static final class Picked
    {
        final String id;
        final String name;
        final boolean isFolder;
        final long size;
        File destination;

        Picked(String id, String name, boolean isFolder, long size)
        {
            this.id = id;
            this.name = name;
            this.isFolder = isFolder;
            this.size = size;
        }
    }

    /** What a folder of the picked tree holds, in one query: asked of each file
     *  on its own, the game's thousand-odd names and sizes take far longer.
     *  `path` names the folder in what goes wrong. */
    private static List<Picked> children(ContentResolver resolver, Uri treeUri, String documentId, String path)
        throws IOException
    {
        List<Picked> children = new ArrayList<>();
        try (Cursor c = resolver.query(DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, documentId),
                new String[] {
                    DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                    DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                    DocumentsContract.Document.COLUMN_MIME_TYPE,
                    DocumentsContract.Document.COLUMN_SIZE }, null, null, null))
        {
            if (c == null)
                throw new IOException("Could not list the picked folder: " + path);
            int id = c.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_DOCUMENT_ID);
            int name = c.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_DISPLAY_NAME);
            int type = c.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_MIME_TYPE);
            int size = c.getColumnIndex(DocumentsContract.Document.COLUMN_SIZE);
            while (c.moveToNext())
            {
                boolean isFolder = DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(type));
                children.add(new Picked(c.getString(id), c.getString(name), isFolder,
                    isFolder || size < 0 || c.isNull(size) ? 0 : Math.max(0, c.getLong(size))));
            }
            // The rows end early if the provider does.
            if (children.size() < c.getCount())
                throw new IOException("Could not list all of the picked folder: " + path);
        }
        catch (RuntimeException e)
        {
            throw new IOException("Could not list the picked folder: " + path, e);
        }
        return children;
    }

    private static Picked findIgnoringCase(List<Picked> files, String name)
    {
        Picked found = null;
        for (Picked file : files)
        {
            if (name.equals(file.name))
                return file;
            if (found == null && name.equalsIgnoreCase(file.name))
                found = file;
        }
        return found;
    }

    /** Everything in the folder, all the way down, each folder before what it
     *  holds.  What has no name to be copied under stops the import: left out,
     *  it would be missed only when the game needs it. */
    private static void listTree(ContentResolver resolver, Uri treeUri, Picked folder, String path,
                                 List<Picked> into)
        throws IOException
    {
        throwIfInterrupted();
        for (Picked child : children(resolver, treeUri, folder.id, path))
        {
            if (child.id == null || child.name == null || child.name.isEmpty() || child.name.equals(".")
                || child.name.equals("..") || child.name.indexOf('/') >= 0)
                throw new IOException("A file without a usable name in the picked folder: " + path);
            child.destination = new File(folder.destination, child.name);
            into.add(child);
            if (child.isFolder)
                listTree(resolver, treeUri, child, path + "/" + child.name, into);
        }
    }

    private static void copyTree(ContentResolver resolver, Uri treeUri, List<Picked> sources, long total,
                                 ProgressListener listener)
        throws IOException
    {
        long copied = 0;
        for (Picked source : sources)
        {
            throwIfInterrupted();
            File destination = source.destination;
            if (source.isFolder)
            {
                if (!destination.isDirectory() && !destination.mkdirs())
                    throw new IOException("Could not create directory: " + destination);
                continue;
            }
            File part = new File(destination.getPath() + ".part");
            final long baseBytes = copied;
            try (InputStream in = resolver.openInputStream(
                    DocumentsContract.buildDocumentUriUsingTree(treeUri, source.id)))
            {
                if (in == null)
                    throw new IOException("Could not open: " + source.name);
                copied += copyFileAtomically(in, part, destination, (n) -> {
                    if (listener != null)
                        listener.onProgress(baseBytes + n, total, destination.getPath());
                });
            }
            if (listener != null)
                listener.onProgress(copied, total, destination.getPath());
        }
    }

    /** The size of a picked file, or -1 if the provider does not know it. */
    private static long documentSize(ContentResolver resolver, Uri uri)
    {
        try (Cursor c = resolver.query(uri, new String[] { OpenableColumns.SIZE }, null, null, null))
        {
            if (c != null && c.moveToFirst() && !c.isNull(0))
                return c.getLong(0);
        }
        catch (RuntimeException ignored)
        {
            // Unknown is as good as unknown: the progress just has no end to show.
        }
        return -1;
    }

    /** Counts what is read through it: how much of an archive has gone by. */
    private static final class CountingInputStream extends java.io.FilterInputStream
    {
        volatile long count;
        CountingInputStream(InputStream in) { super(in); }
        @Override public int read() throws IOException
        {
            int b = super.read();
            if (b >= 0) ++count;
            return b;
        }
        @Override public int read(byte[] buffer, int offset, int length) throws IOException
        {
            int n = super.read(buffer, offset, length);
            if (n > 0) count += n;
            return n;
        }
        @Override public long skip(long n) throws IOException
        {
            long skipped = super.skip(n);
            if (skipped > 0) count += skipped;
            return skipped;
        }
    }

    private interface ByteSink
    {
        void onBytes(long n);
    }

    private static long copyFileAtomically(InputStream in, File part, File dst, ByteSink sink)
        throws IOException
    {
        try
        {
            long copied;
            try (FileOutputStream out = new FileOutputStream(part))
            {
                copied = copyStream(in, out, sink);
                out.getFD().sync();
            }
            Files.move(part.toPath(), dst.toPath(), StandardCopyOption.ATOMIC_MOVE,
                StandardCopyOption.REPLACE_EXISTING);
            return copied;
        }
        finally
        {
            if (part.exists() && !part.delete())
                part.deleteOnExit();
        }
    }

    private static void writeCompletionMarker(File root, String name) throws IOException
    {
        File marker = new File(root, name);
        File part = new File(root, name + ".part");
        try (FileOutputStream out = new FileOutputStream(part))
        {
            out.getFD().sync();
        }
        try
        {
            Files.move(part.toPath(), marker.toPath(), StandardCopyOption.ATOMIC_MOVE,
                StandardCopyOption.REPLACE_EXISTING);
        }
        finally
        {
            if (part.exists() && !part.delete())
                part.deleteOnExit();
        }
    }

    private static void removeCompletionMarker(File root, String name) throws IOException
    {
        File marker = new File(root, name);
        if (marker.exists() && !marker.delete())
            throw new IOException("Could not invalidate completion marker: " + marker);
    }

    private static void throwIfInterrupted() throws InterruptedIOException
    {
        if (Thread.currentThread().isInterrupted())
            throw new InterruptedIOException("Import cancelled");
    }

    /** Copies the full stream and returns the number of bytes copied. */
    private static long copyStream(InputStream in, OutputStream out, ByteSink sink) throws IOException
    {
        byte[] buffer = new byte[256 * 1024];
        long total = 0;
        // throttle progress callbacks so a large file does not flood the UI thread
        long lastReport = 0;
        int n;
        while (true)
        {
            throwIfInterrupted();
            n = in.read(buffer);
            if (n < 0)
                break;
            out.write(buffer, 0, n);
            total += n;
            if (sink != null && total - lastReport >= 1024 * 1024)
            {
                sink.onBytes(total);
                lastReport = total;
            }
        }
        return total;
    }
}
