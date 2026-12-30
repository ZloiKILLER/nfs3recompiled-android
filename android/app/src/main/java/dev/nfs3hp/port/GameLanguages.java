package dev.nfs3hp.port;

import android.content.SharedPreferences;

import java.io.File;
import java.util.ArrayList;
import java.util.List;

/** The languages of the game's own texts and voices, by what the imported data
 *  has of the six there are.  A disc carries the texts of all six and the voices
 *  of its own edition alone.
 *
 *  The game chooses by the same rules as it starts (languageChosen,
 *  native_frontend_appfiles.cpp), from the names NFS3Activity hands it in
 *  NFS_GAME_LANGUAGE and NFS_GAME_SPEECH; what the data lacks it passes over, so
 *  a choice outlives a change of the data set. */
final class GameLanguages
{
    private GameLanguages() {}

    /** One of the six: its name in the game, which its speech's folder has too,
     *  its own name for itself, its texts' file and its voices' countdown, a
     *  file every race with those voices asks for. */
    enum Language
    {
        ENGLISH("english", "English", "text.eng", "cnteng.bnk"),
        GERMAN("german", "Deutsch", "text.ger", "cntger.bnk"),
        FRENCH("french", "Français", "text.fre", "cntfrn.bnk"),
        SPANISH("spanish", "Español", "text.spa", "cntspn.bnk"),
        ITALIAN("italian", "Italiano", "text.ita", "cntitl.bnk"),
        // No disc has voices in Swedish: the game speaks English to it, and asks by English's files.
        SWEDISH("swedish", "Svenska", "text.swe", "cnteng.bnk");

        final String id;
        final String title;
        private final String texts;
        private final String countdown;

        Language(String id, String title, String texts, String countdown)
        {
            this.id = id;
            this.title = title;
            this.texts = texts;
            this.countdown = countdown;
        }
    }

    /** What the data at `root` has the texts of. */
    static List<Language> texts(File root)
    {
        File folder = DataImporter.childIgnoringCase(DataImporter.childIgnoringCase(root, "fedata"), "text");
        ArrayList<Language> found = new ArrayList<>();
        for (Language language : Language.values())
            if (DataImporter.childIgnoringCase(folder, language.texts).isFile())
                found.add(language);
        return found;
    }

    /** What the data at `root` has the voices of. */
    static List<Language> voices(File root)
    {
        File folder = root;
        for (String step : new String[] { "gamedata", "audio", "speech" })
            folder = DataImporter.childIgnoringCase(folder, step);
        ArrayList<Language> found = new ArrayList<>();
        for (Language language : Language.values())
            if (DataImporter.childIgnoringCase(DataImporter.childIgnoringCase(folder, language.id), language.countdown).isFile())
                found.add(language);
        return found;
    }

    /** The texts' language as the game will have it: the player's choice where the
     *  data has it, else that of the data's own voices. */
    static Language chosenTexts(SharedPreferences preferences, List<Language> texts, List<Language> voices)
    {
        Language asked = asked(preferences, GamePreferences.GAME_LANGUAGE, texts);
        return asked != null ? asked : voices.isEmpty() ? Language.ENGLISH : voices.get(0);
    }

    /** The voices' language likewise: the player's choice, else the texts', else
     *  the data's own.  Null: the data has no voices. */
    static Language chosenVoices(SharedPreferences preferences, List<Language> texts, List<Language> voices)
    {
        if (voices.isEmpty())
            return null;
        Language asked = asked(preferences, GamePreferences.GAME_SPEECH, voices);
        if (asked != null)
            return asked;
        Language written = chosenTexts(preferences, texts, voices);
        return voices.contains(written) ? written
            : written == Language.SWEDISH && voices.contains(Language.ENGLISH) ? Language.ENGLISH : voices.get(0);
    }

    private static Language asked(SharedPreferences preferences, String key, List<Language> there)
    {
        String id = preferences.getString(key, "");
        for (Language language : there)
            if (language.id.equals(id))
                return language;
        return null;
    }
}
