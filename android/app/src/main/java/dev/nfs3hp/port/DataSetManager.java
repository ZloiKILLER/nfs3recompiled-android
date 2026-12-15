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
        registerExistingActiveData();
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
        String name = cleanDisplayName(requestedName, context.getString(R.string.data_set_name_default));
        String id = uniqueId(name);
        File temporary = new File(storage, "." + id + ".part");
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
            activate(id);
        return id;
    }

    void activate(String id) throws IOException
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
            if (parkedDestination.exists())
                throw new IOException("Stored data set already exists: " + parkedDestination);
            parked = new File(storage, "." + oldId + ".part");
            DataImporter.deleteRecursively(parked);
            if (!parked.mkdirs())
                throw new IOException("Could not prepare the active data set for switching");
            DataImporter.moveUserData(root, parked);
        }

        try
        {
            DataImporter.moveUserData(selected, root);
            if (parked != null)
            {
                Files.move(parked.toPath(), new File(storage, oldId).toPath(),
                    StandardCopyOption.ATOMIC_MOVE);
            }
            preferences.edit().putString(GamePreferences.ACTIVE_DATA_SET_ID, id).apply();
            if (selected.exists() && !selected.delete())
                selected.deleteOnExit();
        }
        catch (IOException e)
        {
            if (!DataImporter.isUserDataPresent(root) && parked != null)
                DataImporter.moveUserData(parked, root);
            throw e;
        }
    }

    void delete(String id) throws IOException
    {
        if (id.equals(activeId()))
        {
            DataImporter.deleteUserData(root);
            preferences.edit().remove(GamePreferences.ACTIVE_DATA_SET_ID).apply();
        }
        else
        {
            DataImporter.deleteRecursively(new File(storage, id));
        }

        JSONObject names = readNames();
        names.remove(id);
        writeNames(names);

        List<DataSet> remaining = list();
        if (activeId().isEmpty() && !remaining.isEmpty())
            activate(remaining.get(0).id);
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
        preferences.edit().putString(GamePreferences.DATA_SET_NAMES, names.toString()).apply();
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
