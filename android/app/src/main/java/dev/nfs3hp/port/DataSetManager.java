package dev.nfs3hp.port;

import android.content.Context;
import android.content.SharedPreferences;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.locks.ReentrantLock;

public final class DataSetManager
{
    interface ImportOperation
    {
        void run(File temporaryRoot) throws IOException;
    }

    public static final class DataSet
    {
        final String id;
        final String name;
        final boolean active;
        private final String activeSuffix;

        DataSet(String id, String name, boolean active, String activeSuffix)
        {
            this.id = id;
            this.name = name;
            this.active = active;
            this.activeSuffix = activeSuffix;
        }

        @Override
        public String toString()
        {
            return active ? name + activeSuffix : name;
        }
    }

    private static final String STORAGE_DIR = ".data-sets";
    /* Beside the stored sets, whose folders are their ids: .<id>.import, an
     * import still being copied, or a set being deleted; .<id>.part, the
     * active set while the switch to another is on; .<id>.kept, data found in
     * the way of a switch, never deleted.  Older versions copied their imports
     * into .part as well. */
    private static final String IMPORT_SUFFIX = ".import";
    private static final String PARKED_SUFFIX = ".part";
    private static final String KEPT_SUFFIX = ".kept";

    /* Held by whatever moves, copies or deletes sets, for as long as it takes: an
     * operation outlives the activity that began it, and the next activity
     * makes a manager of its own.  Minutes for an import, so the main thread
     * only ever tries it. */
    private static final ReentrantLock LOCK = new ReentrantLock();

    private final File root;
    private final File storage;
    private final SharedPreferences preferences;
    /* Held for its resources only.  The launcher owns this object for its own
     * lifetime, so the reference outlives nothing. */
    private final Context context;

    DataSetManager(Context context, File root) throws IOException
    {
        this.context = LocaleHelper.wrap(context);
        this.root = root;
        storage = new File(root, STORAGE_DIR);
        if (!storage.isDirectory() && !storage.mkdirs())
            throw new IOException("Could not create data-set storage");
        preferences = GamePreferences.get(context);
        // Held by another thread: the sets are being worked on, not left half moved.
        if (LOCK.tryLock())
        {
            try
            {
                if (!GameProcess.running(context))
                    recover();
                registerExistingActiveData();
            }
            finally
            {
                LOCK.unlock();
            }
        }
    }

    List<DataSet> list()
    {
        JSONObject names = readNames();
        String activeId = activeId();
        ArrayList<DataSet> result = new ArrayList<>();
        Iterator<String> ids = names.keys();
        while (ids.hasNext())
        {
            String id = ids.next();
            boolean active = id.equals(activeId);
            File location = active ? root : new File(storage, id);
            if (DataImporter.isUserDataPresent(location))
                result.add(new DataSet(id, names.optString(id, id), active,
                    context.getString(R.string.data_set_active_suffix)));
        }
        /* By name only: switching sets changes which one is marked, never
         * where each stands, so the list does not jump under the finger. */
        result.sort((a, b) -> a.name.compareToIgnoreCase(b.name));
        return result;
    }

    DataSet active()
    {
        for (DataSet dataSet : list())
        {
            if (dataSet.active)
                return dataSet;
        }
        return null;
    }

    String importDataSet(String requestedName, ImportOperation operation) throws IOException
    {
        LOCK.lock();
        try
        {
            removeInterruptedImports();
            return importLocked(requestedName, operation);
        }
        finally
        {
            LOCK.unlock();
        }
    }

    /** The first start's import, straight into the root.  Nothing to do if a set
     *  has come to be there by the time the lock is free.  A failed one's files
     *  are deleted, unless there were some before it. */
    static void importIntoRoot(File root, ImportOperation operation) throws IOException
    {
        LOCK.lock();
        try
        {
            if (DataImporter.isUserDataPresent(root))
                return;
            // What a cut-short delete left is no part of the new set.
            DataImporter.finishDelete(root);
            boolean empty = !DataImporter.holdsUserData(root);
            try
            {
                operation.run(root);
            }
            catch (IOException | RuntimeException e)
            {
                try
                {
                    if (empty)
                        DataImporter.deleteCopied(root);
                }
                catch (IOException left)
                {
                    e.addSuppressed(left);
                }
                throw e;
            }
        }
        finally
        {
            LOCK.unlock();
        }
    }

    private String importLocked(String requestedName, ImportOperation operation) throws IOException
    {
        String name = cleanDisplayName(requestedName, context.getString(R.string.data_set_name_default));
        String id = uniqueId(name);
        File temporary = new File(storage, "." + id + IMPORT_SUFFIX);
        File destination = new File(storage, id);
        DataImporter.deleteRecursively(temporary);
        if (!temporary.mkdirs())
            throw new IOException("Could not create temporary import folder");

        try
        {
            operation.run(temporary);
            if (!DataImporter.isUserDataPresent(temporary))
                throw new IOException(context.getString(R.string.error_import_incomplete));
            Files.move(temporary.toPath(), destination.toPath(), StandardCopyOption.ATOMIC_MOVE);
        }
        finally
        {
            DataImporter.deleteRecursively(temporary);
        }

        JSONObject names = readNames();
        try
        {
            names.put(id, name);
        }
        catch (JSONException e)
        {
            throw new IOException("Could not save data-set name", e);
        }
        writeNames(names);
        if (activeId().isEmpty())
        {
            // As in activate: what a delete that failed left in the root goes first.
            finishSwitch();
            activateLocked(id);
        }
        return id;
    }

    void activate(String id) throws IOException
    {
        LOCK.lock();
        try
        {
            // One that failed in this session first: till it is finished the root may hold another set than the id says.
            finishSwitch();
            activateLocked(id);
        }
        finally
        {
            LOCK.unlock();
        }
    }

    private void activateLocked(String id) throws IOException
    {
        String oldId = activeId();
        if (id.equals(oldId))
            return;

        File selected = new File(storage, id);
        if (!DataImporter.isUserDataPresent(selected))
            throw new IOException(context.getString(R.string.error_data_set_incomplete));
        DataImporter.copyMissingRender(context, selected);
        // Older stored sets hold files the game no longer takes; the set's folder must empty.
        DataImporter.removeLeftovers(selected);

        File parked = null;
        if (!oldId.isEmpty() && DataImporter.isUserDataPresent(root))
        {
            File parkedDestination = new File(storage, oldId);
            if (DataImporter.isUserDataPresent(parkedDestination))
                throw new IOException("Stored data set already exists: " + parkedDestination);
            setAside(parkedDestination, oldId);
            parked = new File(storage, "." + oldId + PARKED_SUFFIX);
            // Not empty, it holds what recover() found no place for: a player's saves, maybe.
            setAside(parked, oldId);
            if (!parked.mkdirs())
                throw new IOException("Could not prepare the active data set for switching");
        }

        try
        {
            if (parked != null)
                DataImporter.moveUserData(root, parked);
            DataImporter.moveUserData(selected, root);
            if (parked != null)
            {
                Files.move(parked.toPath(), new File(storage, oldId).toPath(),
                    StandardCopyOption.ATOMIC_MOVE);
            }
            // On disk before anything else is done: the folders have moved already.
            preferences.edit().putString(GamePreferences.ACTIVE_DATA_SET_ID, id).commit();
            if (selected.exists() && !selected.delete())
                selected.deleteOnExit();
        }
        catch (IOException e)
        {
            try
            {
                finishSwitch();
            }
            catch (IOException again)
            {
                e.addSuppressed(again);
            }
            throw e;
        }
    }

    /** Makes good what an interrupted import, switch or delete left behind.  A
     *  failure here is no reason to keep the player out: the next start tries
     *  again. */
    private void recover()
    {
        try
        {
            finishSwitch();
            nameUnlistedSets();
            // Ended between one active set and the next: with sets in store, one of them is active.
            List<DataSet> stored = list();
            if (!DataImporter.isUserDataPresent(root) && !stored.isEmpty())
                activateLocked(stored.get(0).id);
        }
        catch (IOException e)
        {
            AppLog.e("DataSetManager", "Could not put the data sets back in order", e);
        }
    }

    /* A switch moves the folders of two sets one by one, and the process may end
     * between any two of the moves -- an update installed, the phone short of
     * memory.  How far it had come is told by each set's mark, which a move
     * takes last (DataImporter.hasCompletionMarker), and from there the switch
     * is finished, or undone if the new set had not begun to move.  Nothing is
     * deleted or replaced, and an end in the middle of this is made good by the
     * next start the same way.  A delete that was cut short is finished
     * first, or the deleted set looks like one on the move; the files of one
     * that was not in the root are left to removeInterruptedImports. */
    private void finishSwitch() throws IOException
    {
        if (DataImporter.isDeleteCutShort(root))
            forget(activeId());
        DataImporter.finishDelete(root);
        ArrayList<String> deleted = new ArrayList<>();
        for (Iterator<String> ids = readNames().keys(); ids.hasNext(); )
        {
            String id = ids.next();
            // An import's id has no name yet, so this folder is a deleted set's.
            if (!id.equals(activeId()) && !new File(storage, id).exists()
                && new File(storage, "." + id + IMPORT_SUFFIX).isDirectory())
                deleted.add(id);
        }
        for (String id : deleted)
            forget(id);
        String old = activeId();
        String now = old;
        File parked = new File(storage, "." + old + PARKED_SUFFIX);
        boolean wholeParked = DataImporter.hasCompletionMarker(parked);
        // None of the active set in the root: what it holds is the new one's, so far as it got.
        if (!DataImporter.isUserDataPresent(root) && (wholeParked || !parked.isDirectory()))
        {
            String moving = setOnTheMove(old);
            if (!moving.isEmpty())
            {
                DataImporter.moveUserData(new File(storage, moving), root);
                now = moving;
            }
        }
        if (parked.isDirectory())
        {
            if (wholeParked && DataImporter.isUserDataPresent(root))
                Files.move(parked.toPath(), new File(storage, old).toPath(), StandardCopyOption.ATOMIC_MOVE);
            else
            {
                if (wholeParked && DataImporter.holdsUserData(root))
                {
                    // Pieces of no set that can be told: they make room, and are kept.
                    File kept = keptFolder(old);
                    if (!kept.mkdirs())
                        throw new IOException("Could not create: " + kept);
                    DataImporter.moveMissing(root, kept);
                }
                DataImporter.takeBack(parked, root);
                parked.delete();  // only if nothing stayed in it
            }
        }
        // The folders all moved and the new set's id not kept: it is the one set that has none.
        if (now.equals(old) && DataImporter.isUserDataPresent(root)
            && (old.isEmpty() ? !preferences.contains(GamePreferences.FIRST_DATA_SET_NAME)
                              : DataImporter.isUserDataPresent(new File(storage, old))))
            now = setWithoutFolder(old);
        if (!now.equals(old))
        {
            // Empty, when no set can be told: registerExistingActiveData gives it a new one.
            preferences.edit().putString(GamePreferences.ACTIVE_DATA_SET_ID, now).commit();
            if (!now.isEmpty())
                new File(storage, now).delete();
        }
    }

    /** The set whose move into the root was cut short, or "" if none or more
     *  than one looks so. */
    private String setOnTheMove(String old)
    {
        String found = "";
        for (Iterator<String> ids = readNames().keys(); ids.hasNext(); )
        {
            String id = ids.next();
            if (id.equals(old) || !DataImporter.isMoveCutShort(new File(storage, id), root))
                continue;
            if (!found.isEmpty())
                return "";
            found = id;
        }
        return found;
    }

    /** The set, other than `old`, with no data in its folder, or "" if none or
     *  more than one is so. */
    private String setWithoutFolder(String old)
    {
        String found = "";
        for (Iterator<String> ids = readNames().keys(); ids.hasNext(); )
        {
            String id = ids.next();
            if (id.equals(old) || DataImporter.isUserDataPresent(new File(storage, id)))
                continue;
            if (!found.isEmpty())
                return "";
            found = id;
        }
        return found;
    }

    /** Whole sets without a name -- the import ended before it was kept -- are
     *  listed under their folder's. */
    private void nameUnlistedSets() throws IOException
    {
        File[] folders = storage.listFiles();
        if (folders == null)
            return;
        JSONObject names = readNames();
        for (File folder : folders)
        {
            String id = folder.getName();
            if (id.startsWith(".") || names.has(id) || !DataImporter.isUserDataPresent(folder))
                continue;
            try
            {
                names.put(id, id);
            }
            catch (JSONException e)
            {
                throw new IOException("Could not save data-set name", e);
            }
            writeNames(names);
        }
    }

    /** Out of the way of a switch, under a name nothing uses: deleted only if empty. */
    private void setAside(File folder, String id) throws IOException
    {
        if (folder.exists() && !folder.delete())
            Files.move(folder.toPath(), keptFolder(id).toPath(), StandardCopyOption.ATOMIC_MOVE);
    }

    private File keptFolder(String id)
    {
        File kept = new File(storage, "." + id + KEPT_SUFFIX);
        for (int suffix = 2; kept.exists(); ++suffix)
            kept = new File(storage, "." + id + "-" + suffix + KEPT_SUFFIX);
        return kept;
    }

    /** Deletes what interrupted imports left, up to the whole game's size each.
     *  A .part is one only of an older version's, and only if no set is known
     *  by its id and the mark of a whole set is not in it: a parked set's
     *  always is known, and holds the player's saves.  Slow, so never on the
     *  main thread; after recover(), which the constructor runs. */
    void removeInterruptedImports()
    {
        if (!LOCK.tryLock())
            return;
        try
        {
            File[] folders = storage.listFiles();
            if (folders == null)
                return;
            JSONObject names = readNames();
            for (File folder : folders)
            {
                String name = folder.getName();
                if (!name.startsWith("."))
                    continue;
                boolean ours = name.endsWith(IMPORT_SUFFIX);
                if (!ours && name.length() > PARKED_SUFFIX.length() && name.endsWith(PARKED_SUFFIX))
                {
                    String id = name.substring(1, name.length() - PARKED_SUFFIX.length());
                    ours = !names.has(id) && !id.equals(activeId()) && !DataImporter.hasCompletionMarker(folder);
                }
                if (ours)
                    DataImporter.deleteRecursively(folder);
            }
        }
        catch (IOException e)
        {
            AppLog.w("DataSetManager", "Could not delete an interrupted import", e);
        }
        finally
        {
            LOCK.unlock();
        }
    }

    void delete(String id) throws IOException
    {
        LOCK.lock();
        try
        {
            finishSwitch();  // as in activate(), or the wrong set is deleted
            deleteLocked(id);
        }
        finally
        {
            LOCK.unlock();
        }
    }

    private void deleteLocked(String id) throws IOException
    {
        // Another set takes its place first, if there is room: cut short, a delete then leaves that one whole in the root.
        if (id.equals(activeId()))
        {
            for (DataSet set : list())
            {
                if (set.id.equals(id))
                    continue;
                try
                {
                    activateLocked(set.id);
                }
                catch (IOException e)
                {
                    // No room for the switch: the delete makes it, if this set is still whole in the root and the
                    // other in its folder.
                    if (!id.equals(activeId()) || !DataImporter.isUserDataPresent(root)
                        || new File(storage, "." + id + PARKED_SUFFIX).exists()
                        || DataImporter.isUserDataPresent(new File(storage, id))
                        || !DataImporter.isUserDataPresent(new File(storage, set.id)))
                        throw e;
                }
                break;
            }
        }
        // Marked as deleted first, forgotten next, the files last: cut short, finishSwitch goes on from there.
        if (id.equals(activeId()))
        {
            DataImporter.markDeleted(root);
            forget(id);
            DataImporter.finishDelete(root);
        }
        else
        {
            File folder = new File(storage, id), deleted = new File(storage, "." + id + IMPORT_SUFFIX);
            DataImporter.deleteRecursively(deleted);
            if (folder.exists())
                Files.move(folder.toPath(), deleted.toPath(), StandardCopyOption.ATOMIC_MOVE);
            forget(id);
            DataImporter.deleteRecursively(deleted);
        }

        List<DataSet> remaining = list();
        if (activeId().isEmpty() && !remaining.isEmpty())
            activateLocked(remaining.get(0).id);
    }

    /** A deleted set is known no more: its id may be given again, to a set whose
     *  name and saves are others. */
    private void forget(String id)
    {
        if (id.isEmpty())
            return;
        SaveGameManager.forgetBackups(root, id);
        JSONObject names = readNames();
        names.remove(id);
        SharedPreferences.Editor editor = preferences.edit()
            .putString(GamePreferences.DATA_SET_NAMES, names.toString());
        if (id.equals(activeId()))
            editor.remove(GamePreferences.ACTIVE_DATA_SET_ID);
        editor.commit();
    }

    private void registerExistingActiveData() throws IOException
    {
        if (!DataImporter.isUserDataPresent(root) || !activeId().isEmpty())
            return;
        JSONObject names = readNames();
        /* Named after what the first start imported, as later imports are;
         * without that name the seed stays English: the id becomes a
         * directory name and must not depend on the launcher language. */
        String source = preferences.getString(GamePreferences.FIRST_DATA_SET_NAME, "");
        String name = cleanDisplayName(source, context.getString(R.string.data_set_name_default));
        String id = uniqueId(source.trim().isEmpty() ? "Imported data" : name);
        try
        {
            names.put(id, name);
        }
        catch (JSONException e)
        {
            throw new IOException("Could not register existing game data", e);
        }
        preferences.edit()
            .putString(GamePreferences.DATA_SET_NAMES, names.toString())
            .putString(GamePreferences.ACTIVE_DATA_SET_ID, id)
            .remove(GamePreferences.FIRST_DATA_SET_NAME)
            .apply();
    }

    /** A new name for a set; its folder keeps the id it was imported with. */
    void rename(String id, String requestedName) throws IOException
    {
        String name = requestedName == null ? "" : requestedName.trim();
        if (name.isEmpty())
            throw new IOException(context.getString(R.string.data_rename_empty));
        if (name.length() > MAX_NAME)
            name = name.substring(0, MAX_NAME).trim();
        JSONObject names = readNames();
        if (!names.has(id))
            throw new IOException(context.getString(R.string.error_data_set_incomplete));
        try
        {
            names.put(id, name);
        }
        catch (JSONException e)
        {
            throw new IOException("Could not save data-set name", e);
        }
        writeNames(names);
    }

    /** The longest name a set is given: what still fits a row. */
    static final int MAX_NAME = 60;

    private String activeId()
    {
        return preferences.getString(GamePreferences.ACTIVE_DATA_SET_ID, "");
    }

    private JSONObject readNames()
    {
        try
        {
            return new JSONObject(preferences.getString(GamePreferences.DATA_SET_NAMES, "{}"));
        }
        catch (JSONException e)
        {
            return new JSONObject();
        }
    }

    private void writeNames(JSONObject names)
    {
        // On disk at once: a set without its name is one the player no longer sees.
        preferences.edit().putString(GamePreferences.DATA_SET_NAMES, names.toString()).commit();
    }

    private String uniqueId(String name)
    {
        String base = name.toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9]+", "-")
            .replaceAll("^-|-$", "");
        if (base.isEmpty())
            base = "data";
        String id = base;
        int suffix = 2;
        JSONObject names = readNames();
        while (names.has(id) || new File(storage, id).exists())
            id = base + "-" + suffix++;
        return id;
    }

    private static String cleanDisplayName(String name, String fallback)
    {
        if (name == null)
            return fallback;
        String result = name.trim();
        String lower = result.toLowerCase(Locale.ROOT);
        for (String extension : new String[] { ".zip", ".iso", ".bin", ".img" })
            if (lower.endsWith(extension))
            {
                result = result.substring(0, result.length() - extension.length()).trim();
                break;
            }
        return result.isEmpty() ? fallback : result;
    }
}
