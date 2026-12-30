package dev.nfs3hp.port

import android.app.Activity
import android.app.ActivityManager
import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import android.content.pm.ActivityInfo
import android.content.pm.PackageManager
import android.content.res.Configuration
import android.hardware.input.InputManager
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.provider.OpenableColumns
import android.provider.Settings
import android.text.format.Formatter
import android.util.Log
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.FileProvider
import androidx.documentfile.provider.DocumentFile
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.text.DateFormat
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * The launcher: Play, and every setting the game cannot ask for itself.  The
 * screens are Compose (LauncherScreens.kt) in the game's own colours
 * (LauncherTheme.kt); what they do -- imports, saves, the game's settings file
 * -- stays with the classes that always did it.  One screen is still a View:
 * the touch layout editor, which is the live overlay itself.
 */
class LauncherActivity : ComponentActivity() {

    enum class Screen {
        Main, Language, GameLanguage, LauncherLanguage, Data, GameData, DataSets, Saves, LauncherSettings,
        Controls, Touch, TouchKeys, Editor, Gamepads, GamepadButtons, ControlsHelp,
        ForceFeedback, Faq, Display, Advanced, Logs,
    }

    /** A question put to the player: a title, the question, and what the
     *  confirming button says and does.  Null `onConfirm`: only OK. */
    class Dialog(
        val title: String,
        val message: String,
        val confirm: String,
        val onConfirm: (() -> Unit)?,
        val onClose: (() -> Unit)? = null,
    )

    var screen by mutableStateOf(Screen.Main)
        private set

    /** Opened by the game's Touchscreen or Gamepads button (NFS3Activity.openSettings):
     *  this screen and those under it alone, over the game; leaving it goes back
     *  to it.  Null: the launcher itself. */
    var overGame: Screen? = null
        private set

    // The running game's pads then: which slot each one has.
    private var gamePads: GamepadSlots.InGame? = null

    /** The pad in each slot: over the game, as it has them or will on going back. */
    internal fun pads(): Array<GamepadSlots.Pad?> {
        val preferences = GamePreferences.get(this)
        val inGame = gamePads ?: return GamepadSlots.resolve(preferences)
        return GamepadSlots.InGame(inGame).update(GamepadSlots.assigned(preferences), GamepadSlots.attached(),
            intent.getBooleanExtra(EXTRA_GAME_SPLIT_SCREEN, false))
    }

    /** Counts the times the launcher came to the front: a screen showing what
     *  the game may have changed meanwhile reads it again then. */
    var resumes by mutableIntStateOf(0)
        private set

    /** Which pad's buttons the GamepadButtons screen shows. */
    var buttonsSlot by mutableIntStateOf(0)
        private set
    /** The Gamepads slot waiting for a button press, or -1.  While it waits,
     *  the next press on any gamepad answers it (dispatchKeyEvent). */
    var capturingSlot by mutableIntStateOf(-1)
    /** Counts pads coming and going, so the Gamepads screen reads them anew. */
    var padsChanged by mutableIntStateOf(0)
        private set
    /** An import, export or restore is running: the screens hold still. */
    var busy by mutableStateOf(false)
        private set
    /** How far it is, 0 to 100, or -1 while that is not known. */
    var importPercent by mutableIntStateOf(-1)
        private set
    var status by mutableStateOf("")
        private set
    var dataSets by mutableStateOf<List<DataSetManager.DataSet>>(emptyList())
        private set
    var activeSet by mutableStateOf<DataSetManager.DataSet?>(null)
        private set
    /** The set being switched to or deleted while its folders move: the Data
     *  sets screen shows that row working and holds the others still. */
    var dataSetWorking by mutableStateOf<String?>(null)
        private set
    /** The set whose name is being edited, while the rename dialog is up. */
    var renaming by mutableStateOf<DataSetManager.DataSet?>(null)
    var dialog by mutableStateOf<Dialog?>(null)
    /** A release newer than this build that the player has not skipped
     *  (AppUpdater): the main screen offers it. */
    var update by mutableStateOf<AppUpdater.Release?>(null)
        private set
    /** Its download: -1 when none runs, else how far, 0 to 100. */
    var updatePercent by mutableIntStateOf(-1)
        private set
    /* Its APK, downloaded and checked, while the install waits for Android's
     * leave to install.  Kept with that wait over a new start of the launcher:
     * Android 11 ends the app as it gives the leave. */
    private var updateFile: File? = null

    /* The press that answered a waiting slot is swallowed on its way back up
     * as well: otherwise its key-up would click whatever had focus. */
    private var swallowKeyUp = KeyEvent.KEYCODE_UNKNOWN
    private var worker: Thread? = null
    /* The one download or install that runs: no second one starts beside it. */
    private var updateWorker: Thread? = null
    private var updateCheck: Thread? = null
    /* Sent to Android's settings for leave to install: the install goes on
     * when the player comes back with it. */
    private var awaitingInstallLeave = false
    private var dataSetManager: DataSetManager? = null
    /** The overlay drawn on the Touch screen or in the editor, while one is. */
    var touchPreview: TouchControlsOverlay? = null

    private val gamepadListener = object : InputManager.InputDeviceListener {
        override fun onInputDeviceAdded(deviceId: Int) { padsChanged++ }
        override fun onInputDeviceRemoved(deviceId: Int) { padsChanged++ }
        override fun onInputDeviceChanged(deviceId: Int) { padsChanged++ }
    }

    /* Language of the launcher, chosen on its own screen.  LocaleHelper
     * returns the context unchanged while the setting is "system". */
    override fun attachBaseContext(base: Context) {
        super.attachBaseContext(LocaleHelper.wrap(base))
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        AppLog.configure(this)
        /* On a desktop -- Samsung DeX -- the launcher is a window the player
         * sizes, so the orientation lock is let go: the task's window is made
         * to its shape, and the game that follows into it inherits it
         * (NFS3Activity.desktopWindow).  On a phone it lies as the Display
         * screen says, the same as the game. */
        requestedOrientation = launcherOrientation()
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)
        hideStatusBar(this)
        autoReplayPending = savedInstanceState == null && intent.getBooleanExtra("auto_replay", false)
        overGame = when (intent.getStringExtra(EXTRA_OVER_GAME)) {
            OVER_GAME_TOUCH -> Screen.Touch
            OVER_GAME_GAMEPADS -> Screen.Gamepads
            else -> null
        }
        if (overGame != null) {
            @Suppress("DEPRECATION")  // the typed one is Android 13's
            gamePads = intent.getSerializableExtra(EXTRA_GAME_PADS) as? GamepadSlots.InGame
        }
        val preferences = GamePreferences.get(this)
        // Removed in 0.75: fixed/editable positions supersede this global offset.
        preferences.edit().remove("touch_raise_controls").apply()
        // 0.75: the pads' buttons mean one thing in a race and another in the
        // menus, and their racing set moved with it.
        GamepadButtons.migrateDefaults(preferences)
        TouchControlsOverlay.anchorLegacyPositions(this)
        (getSystemService(INPUT_SERVICE) as InputManager).registerInputDeviceListener(gamepadListener, null)
        try {
            dataSetManager = DataSetManager(this, dataRoot())
        } catch (e: IOException) {
            AppLog.e(TAG, "Could not initialize data sets", e)
            Toast.makeText(this, getString(R.string.data_error, e.message), Toast.LENGTH_LONG).show()
        }
        debugMode = DebugOptions.enabled(this)
        refreshDataSets()
        val kept = savedInstanceState?.let { restore(it) }
        overGame?.let { first ->
            // The screen under it that was up, if the activity is made anew.
            val under = if (first == Screen.Touch) setOf(Screen.TouchKeys)
                else setOf(Screen.GamepadButtons, Screen.ControlsHelp)
            go(if (kept != null && kept in under) kept else first)
            showScreens()
            return
        }
        if (kept != null) go(kept)
        showScreens()
        if (savedInstanceState == null) {
            AppUpdater.clearDownloads(this)
            dataSetManager?.let { Thread({ it.removeInterruptedImports() }, "nfs3-import-leftovers").start() }
        }
        showUpdate(AppUpdater.known(this))
        if (AppUpdater.checkDue(this))
            checkForUpdate(false)
    }

    /* Moved to a desktop or back from it: no new activity is made for that. */
    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        requestedOrientation = launcherOrientation()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        // The editor is a View of its own, opened from the Touch screen.
        outState.putString(STATE_SCREEN, (if (screen == Screen.Editor) Screen.Touch else screen).name)
        outState.putString(STATE_DATA_SETS_FROM, dataSetsFrom.name)
        outState.putInt(STATE_BUTTONS_SLOT, buttonsSlot)
        if (awaitingInstallLeave)
            outState.putString(STATE_UPDATE_FILE, updateFile?.path)
    }

    /* What onSaveInstanceState kept; the screen that was up. */
    private fun restore(state: Bundle): Screen? {
        fun kept(key: String) = Screen.entries.firstOrNull { it.name == state.getString(key) }
        dataSetsFrom = kept(STATE_DATA_SETS_FROM) ?: Screen.GameData
        buttonsSlot = state.getInt(STATE_BUTTONS_SLOT).coerceIn(0, GamepadSlots.COUNT - 1)
        updateFile = state.getString(STATE_UPDATE_FILE)?.let { File(it) }?.takeIf { it.isFile }
        awaitingInstallLeave = updateFile != null
        return kept(STATE_SCREEN)
    }

    /** Asks GitHub for a newer release, in the background.  `manual`, from the
     *  Advanced screen's Updates: says what it found, and offers even a version
     *  skipped before. */
    fun checkForUpdate(manual: Boolean) {
        if (updateCheck != null) return
        if (manual) status = getString(R.string.update_checking)
        val thread = Thread({
            var release: AppUpdater.Release? = null
            var failure: Exception? = null
            try {
                release = AppUpdater.check(this)
            } catch (e: Exception) {
                failure = e
            }
            runOnUiThread {
                updateCheck = null
                if (isDestroyed) return@runOnUiThread
                if (failure != null) {
                    AppLog.w(TAG, "Update check failed", failure)
                    if (manual) status = getString(R.string.update_check_failed, reason(failure))
                    return@runOnUiThread
                }
                if (manual) {
                    if (release != null)
                        GamePreferences.get(this).edit().remove(GamePreferences.UPDATE_SKIPPED).apply()
                    // A release found is offered under the button (UpdateOffer), which names it.
                    status = if (release == null) getString(R.string.update_none) else ""
                }
                showUpdate(release)
            }
        }, "nfs3-update-check")
        updateCheck = thread
        thread.start()
    }

    private fun showUpdate(release: AppUpdater.Release?) {
        val skipped = GamePreferences.get(this).getString(GamePreferences.UPDATE_SKIPPED, "")
        update = if (release != null && release.version != skipped) release else null
    }

    /** The release is not offered again; a later one is. */
    fun skipUpdate() {
        val release = update ?: return
        GamePreferences.get(this).edit().putString(GamePreferences.UPDATE_SKIPPED, release.version).apply()
        update = null
    }

    /** The release's notes, and Download under them. */
    fun showUpdateNotes() {
        val release = update ?: return
        val notes = AppUpdater.plainNotes(release.notes).ifEmpty { getString(R.string.update_no_notes) }
        dialog = Dialog(getString(R.string.update_title, release.version), notes,
            getString(R.string.update_download), { downloadUpdate() })
    }

    fun downloadUpdate() {
        val release = update ?: return
        if (updateWorker != null) return
        if (GameProcess.running(this)) {
            Toast.makeText(this, R.string.update_game_running, Toast.LENGTH_LONG).show()
            return
        }
        // The download deletes the one before it.
        updateFile = null
        awaitingInstallLeave = false
        startUpdate("nfs3-update-download", 0) { running ->
            AppUpdater.download(this, release) { done, total ->
                val percent = if (total > 0) (done * 100 / total).toInt() else 0
                runOnUiThread { if (updateWorker === running) updatePercent = percent }
            }
        }
    }

    /* Checks the APK that `source` gives and hands it to Android's installer,
     * once Android allows the launcher to install.  All of it off the main
     * thread: the installer takes a copy of the whole file. */
    private fun startUpdate(name: String, percent: Int, source: (Thread) -> File) {
        updatePercent = percent
        val thread = Thread({
            val running = Thread.currentThread()
            try {
                val apk = source(running)
                AppUpdater.verify(this, apk)
                val allowed = AppUpdater.mayInstall(this)
                if (running.isInterrupted) return@Thread
                if (allowed) AppUpdater.install(this, apk)
                runOnUiThread {
                    if (updateWorker !== running || isDestroyed) return@runOnUiThread
                    updateWorker = null
                    updatePercent = -1
                    if (!allowed) askInstallLeave(apk)
                }
            } catch (e: Exception) {
                if (running.isInterrupted) return@Thread
                AppLog.w(TAG, "Update failed", e)
                runOnUiThread {
                    if (updateWorker !== running || isDestroyed) return@runOnUiThread
                    updateWorker = null
                    updatePercent = -1
                    Toast.makeText(this, getString(R.string.update_failed, reason(e)), Toast.LENGTH_LONG).show()
                }
            }
        }, name)
        updateWorker = thread
        thread.start()
    }

    fun cancelUpdateDownload() {
        val running = updateWorker
        updateWorker = null
        running?.interrupt()
        updatePercent = -1
    }

    /* The first update asks the player for Android's leave to install; onResume
     * goes on once it is given. */
    private fun askInstallLeave(apk: File) {
        updateFile = apk
        dialog = Dialog(getString(R.string.update_permission_title), getString(R.string.update_permission_message),
            getString(R.string.update_permission_open), {
                awaitingInstallLeave = true
                try {
                    startActivity(Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:$packageName")))
                } catch (e: ActivityNotFoundException) {
                    awaitingInstallLeave = false
                    Toast.makeText(this, getString(R.string.update_failed, e.message), Toast.LENGTH_LONG).show()
                }
            })
    }

    fun launcherOrientation(): Int = orientationFor(this)

    /** Debug mode as the Advanced screen has it; the version under the menu
     *  says so. */
    var debugMode by mutableStateOf(false)

    private fun showScreens() {
        setContent { GameTheme { LauncherScreens(this) } }
    }

    fun dataRoot(): File =
        getExternalFilesDir(null) ?: throw IOException(getString(R.string.error_external_storage))

    fun refreshDataSets() {
        val manager = dataSetManager
        dataSets = manager?.list() ?: emptyList()
        activeSet = manager?.active()
    }

    /** Which build this is, under the menu: v0.78. */
    fun versionLabel(): String {
        val name = try {
            packageManager.getPackageInfo(packageName, 0).versionName ?: ""
        } catch (ignored: PackageManager.NameNotFoundException) {
            ""
        }
        return "v$name"
    }

    fun go(next: Screen) {
        capturingSlot = -1
        if (next == Screen.GameData || next == Screen.DataSets || next == Screen.Main)
            refreshDataSets()
        if (next != Screen.GameData && next != Screen.Saves && next != Screen.LauncherSettings && next != Screen.DataSets &&
            next != Screen.Logs)
            status = ""
        if (next == Screen.Touch)
            // The old wheel and tilt modes are gone: the buttons are what there is.
            GamePreferences.get(this).edit()
                .putString(GamePreferences.TOUCH_MODE, GamePreferences.TOUCH_MODE_BUTTONS).apply()
        screen = next
    }

    /** Back from the touch settings or the Gamepads screen: to Controls, or
     *  opened by the game, back to it. */
    fun leaveToControls() {
        if (overGame == null) {
            go(Screen.Controls)
            return
        }
        // Written out before the game reads them: apply() alone does it a little later.
        GamePreferences.get(this).edit().commit()
        finish()
    }

    /** Where the Data sets screen's back leads: the screen that opened it. */
    var dataSetsFrom by mutableStateOf(Screen.GameData)
        private set

    fun openDataSets(from: Screen) {
        dataSetsFrom = from
        go(Screen.DataSets)
    }

    fun openGamepadButtons(slot: Int) {
        buttonsSlot = slot
        go(Screen.GamepadButtons)
    }

    /* The editor is the overlay itself, laid out in a View: the screens step
     * aside for it and come back when it is done. */
    fun openEditor() {
        releasePreview()
        screen = Screen.Editor
        setContentView(R.layout.activity_touch_editor)
        val root = (findViewById<ViewGroup>(android.R.id.content)).getChildAt(0)
        root.setBackgroundColor(getColor(R.color.ui_background))
        val l = root.paddingLeft; val t = root.paddingTop; val r = root.paddingRight; val b = root.paddingBottom
        root.setOnApplyWindowInsetsListener { view, insets ->
            val safe = AndroidWindowCompat.safeInsets(insets)
            view.setPadding(l + safe.left, t + safe.top, r + safe.right, b + safe.bottom)
            insets
        }
        root.requestApplyInsets()
        touchPreview = TouchLayoutEditor.attach(this) { closeEditor() }
    }

    private fun closeEditor() {
        releasePreview()
        screen = Screen.Touch
        showScreens()
    }

    fun releasePreview() {
        touchPreview?.releaseAll()
        touchPreview = null
    }

    /* The game plays from the active set's folders, and writes its settings,
     * records and saves into them as it leaves: they are not moved from under
     * it. */
    private fun gameHoldsData(): Boolean {
        if (!GameProcess.running(this)) return false
        Toast.makeText(this, R.string.data_game_running, Toast.LENGTH_LONG).show()
        return true
    }

    fun switchDataSet(set: DataSetManager.DataSet) {
        if (busy || dataSetWorking != null || gameHoldsData()) return
        dataSetOperation(set, { manager -> manager.activate(set.id) }) {
            Toast.makeText(this, getString(R.string.active_data_set, set.name), Toast.LENGTH_SHORT).show()
        }
    }

    /** Only the name the launcher shows: the set's folder, and so the game,
     *  do not change, and a running game is no bar. */
    fun renameDataSet(set: DataSetManager.DataSet, name: String) {
        try {
            dataSetManager?.rename(set.id, name)
            refreshDataSets()
        } catch (e: IOException) {
            showDataError(e)
        }
    }

    fun confirmDelete(set: DataSetManager.DataSet) {
        if (busy || dataSetWorking != null) return
        if (set.active && gameHoldsData()) return
        dialog = Dialog(
            getString(R.string.delete_data_title),
            getString(R.string.delete_data_message, set.name),
            getString(R.string.delete),
            { dataSetOperation(set, { manager -> manager.delete(set.id) }) {} },
        )
    }

    /* Moving a set's folders is renames, but a first switch also copies the
     * render files in and a delete walks hundreds of megabytes: off the main
     * thread, the row marked as working until it is done. */
    private fun dataSetOperation(set: DataSetManager.DataSet, work: (DataSetManager) -> Unit, done: () -> Unit) {
        val manager = dataSetManager ?: return
        dataSetWorking = set.id
        Thread({
            var failure: Exception? = null
            try {
                work(manager)
            } catch (e: Exception) {
                failure = e
            }
            runOnUiThread {
                dataSetWorking = null
                if (isDestroyed) return@runOnUiThread
                refreshDataSets()
                if (failure != null) showDataError(failure) else done()
            }
        }, "nfs3-data-set").start()
    }

    private fun showDataError(e: Exception) {
        AppLog.e(TAG, "Data-set operation failed", e)
        Toast.makeText(this, getString(R.string.data_error, reason(e)), Toast.LENGTH_LONG).show()
    }

    // ---- The system's file pickers, and what comes back from them ----

    private fun pick(intent: Intent, request: Int) {
        if (!startPicker(this, intent, request))
            dialog = Dialog(getString(R.string.app_name), getString(R.string.error_no_file_picker),
                getString(android.R.string.ok), null)
    }

    fun launchFolderPicker() {
        if (busy) return
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE)
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION)
        pick(intent, REQUEST_PICK_FOLDER)
    }

    fun launchZipPicker() {
        if (busy) return
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
            .setType("application/zip").addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        pick(intent, REQUEST_PICK_ZIP)
    }

    /** A CD image: an .iso, or the .bin of a BIN/CUE pair (DataImporter.importFromDiscImage). */
    fun launchImagePicker() {
        if (busy) return
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
            // Any file: providers give .bin and .iso no one type; the importer
            // reads what it is from the file itself.
            .setType("*/*").addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        pick(intent, REQUEST_PICK_IMAGE)
    }

    fun launchSaveImport() {
        if (busy) return
        /* The game keeps its records, car tuning and settings in memory and
         * writes them back, which would quietly undo the import. */
        if (GameProcess.running(this)) {
            Toast.makeText(this, R.string.saves_game_running, Toast.LENGTH_LONG).show()
            return
        }
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
            .setType("application/zip").addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        pick(intent, REQUEST_IMPORT_SAVES)
    }

    /** When the active set's newest backup of saves was made, or 0 if there is
     *  none to put back. */
    fun savesBackupTime(): Long = try {
        SaveGameManager.backupTime(this, dataRoot())
    } catch (e: IOException) {
        0
    }

    fun confirmRestoreSaves(backupTime: Long) {
        if (busy || dataSetWorking != null || gameHoldsData()) return
        val made = DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT, resources.configuration.locales[0])
            .format(Date(backupTime))
        dialog = Dialog(
            getString(R.string.saves_restore),
            getString(R.string.saves_restore_message, made),
            getString(R.string.saves_restore),
            {
                startOperation {
                    SaveGameManager.restoreBackup(applicationContext, dataRoot())
                    getString(R.string.saves_restored)
                }
            },
        )
    }

    fun launchSaveExport() {
        if (busy) return
        val intent = Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
            .setType("application/zip").putExtra(Intent.EXTRA_TITLE, "nfs3-saves-" + stamp() + ".zip")
            .addFlags(Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
        pick(intent, REQUEST_EXPORT_SAVES)
    }

    fun launchLauncherImport() {
        if (busy) return
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
            .setType("*/*").addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        pick(intent, REQUEST_IMPORT_LAUNCHER)
    }

    fun launchLauncherExport() {
        if (busy) return
        val intent = Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
            .setType("application/json").putExtra(Intent.EXTRA_TITLE, "nfs3-launcher-" + stamp() + ".json")
            .addFlags(Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
        pick(intent, REQUEST_EXPORT_LAUNCHER)
    }

    fun launchLogExport() {
        if (busy) return
        val intent = Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
            .setType("application/zip").putExtra(Intent.EXTRA_TITLE, "nfs3-logs-" + stamp() + ".zip")
            .addFlags(Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
        pick(intent, REQUEST_EXPORT_LOGS)
    }

    /** The logs as a zip in the cache, handed to another app: the share menu,
     *  or, to the developer, a letter to the address in developer_email. */
    fun sendLogs(toDeveloper: Boolean) {
        startOperation {
            val folder = File(cacheDir, "logs")
            folder.listFiles()?.forEach { it.delete() }
            folder.mkdirs()
            val name = "nfs3-logs-" + stamp() + ".zip"
            val zip = File(folder, name)
            val count = FileOutputStream(zip).use { LogBundle.write(applicationContext, it) }
            val uri = FileProvider.getUriForFile(this, "$packageName.logs", zip)
            val send = Intent(Intent.ACTION_SEND).setType(if (toDeveloper) "message/rfc822" else "application/zip")
                .putExtra(Intent.EXTRA_STREAM, uri)
                .putExtra(Intent.EXTRA_SUBJECT, getString(R.string.logs_mail_subject, stamp()))
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            if (toDeveloper)
                send.putExtra(Intent.EXTRA_EMAIL, arrayOf(getString(R.string.developer_email)))
                    .putExtra(Intent.EXTRA_TEXT, getString(R.string.logs_mail_text))
            runOnUiThread {
                try {
                    startActivity(Intent.createChooser(send, getString(R.string.logs_share_title)))
                } catch (e: ActivityNotFoundException) {
                    Toast.makeText(this, getString(R.string.data_error, e.message), Toast.LENGTH_LONG).show()
                }
            }
            getString(R.string.logs_packed, count)
        }
    }

    fun confirmClearLogs() {
        if (GameProcess.running(this)) {
            Toast.makeText(this, R.string.logs_clear_game_running, Toast.LENGTH_LONG).show()
            return
        }
        dialog = Dialog(
            getString(R.string.logs_clear),
            getString(R.string.logs_clear_message),
            getString(R.string.logs_clear),
            {
                val cleared = LogBundle.clear(applicationContext)
                logsChanged++
                Toast.makeText(this, getString(R.string.logs_cleared, cleared), Toast.LENGTH_SHORT).show()
            },
        )
    }

    /** Counts what changed in the log files, so the Logs screen reads them anew. */
    var logsChanged by mutableIntStateOf(0)

    private fun stamp(): String = SimpleDateFormat("yyyyMMdd-HHmm", Locale.ROOT).format(Date())

    /* Read from the stored preference: the operation reports back after the
     * picker, whatever the screen shows by then. */
    private fun includeSettings(): Boolean =
        GamePreferences.get(this).getBoolean(GamePreferences.SAVES_INCLUDE_SETTINGS, false)

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        val uri = data?.data
        if (resultCode != Activity.RESULT_OK || uri == null)
            return
        when (requestCode) {
            REQUEST_PICK_FOLDER -> {
                try {
                    contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
                } catch (e: SecurityException) {
                    AppLog.w(TAG, "Could not persist folder permission", e)
                }
                startImport(sourceName(this, uri, REQUEST_PICK_FOLDER)) { temporary ->
                    DataImporter.importFromTree(applicationContext, uri, temporary, progressListener())
                }
            }
            REQUEST_PICK_ZIP -> startImport(sourceName(this, uri, REQUEST_PICK_ZIP)) { temporary ->
                DataImporter.importFromZip(applicationContext, uri, temporary, progressListener())
            }
            REQUEST_PICK_IMAGE -> startImport(sourceName(this, uri, REQUEST_PICK_IMAGE)) { temporary ->
                DataImporter.importFromDiscImage(applicationContext, uri, temporary, progressListener())
            }
            REQUEST_IMPORT_SAVES -> {
                val withSettings = includeSettings()
                startOperation {
                    val backup = SaveGameManager.importZip(applicationContext, uri, dataRoot(), withSettings)
                    if (backup.isEmpty()) getString(R.string.saves_import_complete_no_backup)
                    else getString(R.string.saves_import_complete, backup)
                }
            }
            REQUEST_EXPORT_SAVES -> {
                val withSettings = includeSettings()
                startOperation {
                    getString(R.string.saves_export_complete,
                        SaveGameManager.exportZip(applicationContext, uri, dataRoot(), withSettings))
                }
            }
            REQUEST_EXPORT_LOGS -> startOperation {
                val count = contentResolver.openOutputStream(uri)?.use { LogBundle.write(applicationContext, it) }
                    ?: throw IOException(getString(R.string.saves_open_failed))
                getString(R.string.logs_exported, count)
            }
            REQUEST_EXPORT_LAUNCHER -> startOperation {
                getString(R.string.launcher_export_complete, LauncherSettings.export(applicationContext, uri))
            }
            REQUEST_IMPORT_LAUNCHER -> startOperation {
                /* No recreate() afterwards: every screen reads these settings
                 * when it is shown, and the language is deliberately not
                 * carried, so nothing already on screen can go stale. */
                val backup = LauncherSettings.importFrom(applicationContext, uri, dataRoot())
                // A file from before may carry control positions the old way.
                TouchControlsOverlay.anchorLegacyPositions(this)
                if (backup.isEmpty()) getString(R.string.launcher_import_complete_no_backup)
                else getString(R.string.launcher_import_complete, backup)
            }
        }
    }

    private fun begin() {
        busy = true
        importPercent = -1
        status = getString(R.string.checking_game_data)
    }

    /** How far along an import is: the bar fills to the percentage and the
     *  text names the file; while the folder is still being measured the bar
     *  runs on its own and the text says so. */
    private fun progressListener(): DataImporter.ProgressListener {
        val running = Thread.currentThread()
        return DataImporter.ProgressListener { done, total, currentPath ->
            runOnUiThread {
                if (worker !== running || isDestroyed) return@runOnUiThread
                val percent = DataImporter.ProgressListener.percent(done, total)
                importPercent = percent
                status = importStatus(this, percent, done, currentPath)
            }
        }
    }

    private fun startOperation(operation: () -> String) {
        if (busy) return
        begin()
        val thread = Thread({
            val running = Thread.currentThread()
            try {
                val message = operation()
                runOnUiThread {
                    if (worker !== running || isDestroyed) return@runOnUiThread
                    worker = null
                    busy = false
                    status = ""
                    Toast.makeText(this, message, Toast.LENGTH_LONG).show()
                }
            } catch (failure: Exception) {
                AppLog.e(TAG, "Save operation failed", failure)
                runOnUiThread {
                    if (worker !== running || isDestroyed) return@runOnUiThread
                    worker = null
                    busy = false
                    status = getString(R.string.data_error, reason(failure))
                    Toast.makeText(this, status, Toast.LENGTH_LONG).show()
                }
            }
        }, "nfs3-save-operation")
        worker = thread
        thread.start()
    }

    private fun startImport(displayName: String, operation: (File) -> Unit) {
        val manager = dataSetManager ?: return
        if (busy) return
        begin()
        val thread = Thread({
            val running = Thread.currentThread()
            try {
                manager.importDataSet(displayName) { temporary ->
                    operation(temporary)
                }
                runOnUiThread {
                    if (worker !== running || isDestroyed) return@runOnUiThread
                    worker = null
                    busy = false
                    status = ""
                    refreshDataSets()
                    Toast.makeText(this, R.string.import_complete, Toast.LENGTH_SHORT).show()
                }
            } catch (e: Exception) {
                if (running.isInterrupted) return@Thread
                AppLog.e(TAG, "Data import failed", e)
                runOnUiThread {
                    if (worker !== running || isDestroyed) return@runOnUiThread
                    worker = null
                    busy = false
                    status = getString(R.string.import_failed, reason(e))
                    Toast.makeText(this, status, Toast.LENGTH_LONG).show()
                }
            }
        }, "nfs3-data-import")
        worker = thread
        thread.start()
    }

    /* tools/replay_run.py's launch: Play pressed for it, once the data set is known. */
    private var autoReplayPending = false
    /* The game asked for, until the launcher is in front again.  While its process starts the launcher still takes
     * the finger, and a second tap on Play put a second game on top of the first, into one process that can run
     * SDL once. */
    private var gameAsked = false
    /* Play right after a race: the launcher is up again before the last game's process has ended, and a game started
     * into that one ended with it.  So Play waits for it, three seconds at most by the clock, however often it is
     * pressed.  Forgotten once the player is on another screen, at a question or in another app: no game opens
     * over those. */
    private var playUntil = 0L
    private val playLater = Handler(Looper.getMainLooper())
    private val playAgain = Runnable { if (screen == Screen.Main && dialog == null) startGame() else playUntil = 0 }

    override fun onPause() {
        playLater.removeCallbacks(playAgain)
        playUntil = 0
        super.onPause()
    }

    override fun onResume() {
        super.onResume()
        gameAsked = false
        val waiting = updateFile
        if (awaitingInstallLeave && waiting != null && updateWorker == null && AppUpdater.mayInstall(this)) {
            awaitingInstallLeave = false
            startUpdate("nfs3-update-install", 100) { waiting }
        }
        // What the game wrote while it was in front is read back here.
        GamePreferences.get(this)
        resumes++
        if (autoReplayPending) {
            autoReplayPending = false
            startGame()
        }
    }

    fun startGame() {
        // Over a race already on: back to it, never a second one.
        if (overGame != null) {
            finish()
            return
        }
        if (gameAsked || dataSetManager?.active() == null || dataSetWorking != null)
            return
        // An APK installed by hand is not held to the manifest's OpenGL ES 3.0.  0: the device does not say.
        val gles = getSystemService(ActivityManager::class.java).deviceConfigurationInfo.reqGlEsVersion
        if (gles in 1 until 0x30000) {
            dialog = Dialog(getString(R.string.app_name), getString(R.string.error_no_gles3),
                getString(android.R.string.ok), null)
            return
        }
        val now = SystemClock.uptimeMillis()
        if (playUntil == 0L) playUntil = now + 3000
        if (now < playUntil && GameProcess.running(this)) {
            playLater.removeCallbacks(playAgain)
            playLater.postDelayed(playAgain, 100)
            return
        }
        playUntil = 0
        /* Game data imported before the cop's map came as a minimap gets it
         * now, once -- while the game is not running to save over it. */
        if (!GameProcess.running(this)) {
            try {
                ControlProfile.copMinimapOnce(dataRoot())
            } catch (e: IOException) {
                AppLog.w(TAG, "No data root for the cop's minimap", e)
            }
        }
        val intent = Intent(this, NFS3Activity::class.java)
        getIntent()?.extras?.let { intent.putExtras(it) }
        gameAsked = true
        startActivity(intent)
    }

    /* While a Gamepads slot waits for its pad, the next button pressed on any
     * gamepad answers it.  Only gamepad presses count, and only then; the rest
     * of the time the launcher stays navigable with a pad as usual. */
    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (event.action == KeyEvent.ACTION_UP && event.keyCode == swallowKeyUp) {
            swallowKeyUp = KeyEvent.KEYCODE_UNKNOWN
            return true
        }
        if (capturingSlot >= 0 && event.action == KeyEvent.ACTION_DOWN) {
            val device = event.device
            if (GamepadSlots.isGamepad(device)) {
                GamepadSlots.assign(GamePreferences.get(this), capturingSlot, device.descriptor, device.name)
                capturingSlot = -1
                swallowKeyUp = event.keyCode
                padsChanged++
                return true
            }
        }
        return super.dispatchKeyEvent(event)
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        if (busy) return
        if (dialog != null) {
            dialog = null
            return
        }
        // Waiting for a pad is cancelled, not the screen it waits on.
        if (capturingSlot >= 0) {
            capturingSlot = -1
            return
        }
        when (screen) {
            Screen.Main -> {
                @Suppress("DEPRECATION")
                super.onBackPressed()
            }
            Screen.Editor -> closeEditor()
            Screen.TouchKeys -> go(Screen.Touch)
            Screen.Touch, Screen.Gamepads -> leaveToControls()
            Screen.ForceFeedback -> go(Screen.Controls)
            // Split screen help and a pad's buttons both open from the Gamepads screen.
            Screen.GamepadButtons, Screen.ControlsHelp -> go(Screen.Gamepads)
            Screen.GameLanguage, Screen.LauncherLanguage -> go(Screen.Language)
            // The Data screens are a level deeper than the rest.
            Screen.GameData, Screen.Saves, Screen.LauncherSettings, Screen.Logs -> go(Screen.Data)
            Screen.DataSets -> go(dataSetsFrom)
            else -> go(Screen.Main)
        }
    }

    override fun onDestroy() {
        (getSystemService(INPUT_SERVICE) as InputManager).unregisterInputDeviceListener(gamepadListener)
        val running = worker
        worker = null
        running?.interrupt()
        cancelUpdateDownload()
        updateCheck = null
        releasePreview()
        super.onDestroy()
    }

    companion object {
        private const val TAG = "NFS3Launcher"
        /** Which screen the game opens over itself (overGame). */
        const val EXTRA_OVER_GAME = "over_game"
        const val OVER_GAME_TOUCH = "touch"
        const val OVER_GAME_GAMEPADS = "gamepads"
        /** With it, how the game has the pads: GamepadSlots.InGame, and whether a split-screen race is on. */
        const val EXTRA_GAME_PADS = "game_pads"
        const val EXTRA_GAME_SPLIT_SCREEN = "game_split_screen"
        const val REQUEST_PICK_FOLDER = 10
        const val REQUEST_PICK_ZIP = 11
        private const val REQUEST_IMPORT_SAVES = 12
        private const val REQUEST_EXPORT_SAVES = 13
        private const val REQUEST_IMPORT_LAUNCHER = 14
        private const val REQUEST_EXPORT_LAUNCHER = 15
        const val REQUEST_PICK_IMAGE = 16
        private const val STATE_SCREEN = "screen"
        private const val STATE_DATA_SETS_FROM = "data_sets_from"
        private const val STATE_BUTTONS_SLOT = "buttons_slot"
        private const val STATE_UPDATE_FILE = "update_file"

        /** Opens one of the system's file pickers; false if nothing on the
         *  device answers, as on some TV boxes.  In place of a missing file
         *  picker any app that hands over a file will do: its leave to read
         *  ends with the app, and an import copies the file at once. */
        @Suppress("DEPRECATION")
        fun startPicker(activity: Activity, intent: Intent, request: Int): Boolean {
            try {
                activity.startActivityForResult(intent, request)
                return true
            } catch (e: ActivityNotFoundException) {
                AppLog.w(TAG, "No picker for " + intent.action, e)
            }
            if (intent.action != Intent.ACTION_OPEN_DOCUMENT) return false
            val content = Intent(Intent.ACTION_GET_CONTENT).addCategory(Intent.CATEGORY_OPENABLE)
                .setType("*/*").addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            try {
                activity.startActivityForResult(content, request)
                return true
            } catch (e: ActivityNotFoundException) {
                AppLog.w(TAG, "No app to give a file", e)
            }
            return false
        }

        /** What a picked folder, ZIP or image is called, to name its data set
         *  by: the folder's or the file's name, or a word for its kind. */
        fun sourceName(context: Context, uri: Uri, kind: Int): String {
            if (kind == REQUEST_PICK_FOLDER)
                return DocumentFile.fromTreeUri(context, uri)?.name ?: context.getString(R.string.data_set_name_folder)
            val fallback = context.getString(if (kind == REQUEST_PICK_IMAGE) R.string.data_set_name_image else R.string.data_set_name_zip)
            try {
                context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
                    if (cursor.moveToFirst())
                        return cursor.getString(0) ?: fallback
                }
            } catch (e: Exception) {
                AppLog.w(TAG, "Could not read document display name", e)
            }
            return fallback
        }
        private const val REQUEST_EXPORT_LOGS = 17

        /** What went wrong, as the player is told it.  The workers catch every
         *  Exception: file providers, the ZIP reader and Android's installer
         *  throw others than IOException, and one let through closes the app. */
        fun reason(e: Exception): String = e.message ?: e.javaClass.simpleName

        /** Full screen, as the theme asks, said to the window as well: with the
         *  status bar gone from the start, nothing arrives later to move the
         *  screen that was already drawn. */
        fun hideStatusBar(activity: Activity) {
            val controller = androidx.core.view.WindowCompat.getInsetsController(activity.window, activity.window.decorView)
            controller.hide(androidx.core.view.WindowInsetsCompat.Type.statusBars())
        }

        /** As the Display screen says, for the launcher as for the game: either
         *  way up turning with the phone while the system lets apps turn, or
         *  one way fixed (GamePreferences.screenOrientation).  A desktop
         *  window (DeX) takes whatever shape the player gives it. */
        fun orientationFor(context: Context): Int =
            if (DesktopMode.active(context)) ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
            else GamePreferences.screenOrientation(GamePreferences.get(context))

        /** One step of an import, the same on the first run's screen and on
         *  Game data: the file it is on and how far -- in bytes while the whole
         *  is not known -- or that the folder is still being measured. */
        fun importStatus(context: Context, percent: Int, done: Long, path: String): String {
            if (path.isEmpty())
                return context.getString(R.string.checking_game_data)
            val name = path.substring(path.lastIndexOf(File.separatorChar) + 1)
            if (percent < 0)
                return name + "\n" + Formatter.formatShortFileSize(context, done)
            return context.getString(R.string.importing_percent, name, percent)
        }

    }
}
