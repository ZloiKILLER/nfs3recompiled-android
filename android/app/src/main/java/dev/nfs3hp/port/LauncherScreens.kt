package dev.nfs3hp.port

import android.content.Context
import android.graphics.Typeface
import android.text.Spanned
import android.text.format.Formatter
import android.text.style.StyleSpan
import android.widget.FrameLayout
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInHorizontally
import androidx.compose.animation.slideOutHorizontally
import androidx.compose.animation.togetherWith
import androidx.compose.animation.animateColorAsState
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.focusable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicText
import androidx.compose.foundation.text.InlineTextContent
import androidx.compose.foundation.text.TextAutoSize
import androidx.compose.foundation.text.appendInlineContent
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.IconButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Edit
import androidx.compose.ui.text.input.TextFieldValue
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.focus.focusRequester
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.input.InputMode
import androidx.compose.ui.keepScreenOn
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalInputModeManager
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.Placeholder
import androidx.compose.ui.text.PlaceholderVerticalAlign
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.em
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView

/** Every screen of the launcher, by the one the activity says is up, moving
 *  as Material moves between the levels of an app: a screen further in comes
 *  from the right, going back returns from the left, each fading as it goes. */
@Composable
fun LauncherScreens(a: LauncherActivity) {
    val working by remember { derivedStateOf { a.busy || a.dataSetWorking != null || a.updatePercent >= 0 } }
    AnimatedContent(
        targetState = a.screen,
        modifier = if (working) Modifier.keepScreenOn() else Modifier,
        transitionSpec = {
            val forward = depth(targetState) >= depth(initialState)
            val shift = { width: Int -> width / 10 }
            (slideInHorizontally(tween(260)) { if (forward) shift(it) else -shift(it) } + fadeIn(tween(260))) togetherWith
                (slideOutHorizontally(tween(200)) { if (forward) -shift(it) else shift(it) } + fadeOut(tween(200)))
        },
        label = "screen",
    ) { screen -> Screen(a, screen) }
    a.dialog?.let { DialogFor(it) { a.dialog = null } }
    a.renaming?.let { RenameDialog(a, it) }
}

/* How far in a screen is: the first screen, the menus off it, the screens
 * those open, and the ones below those. */
private fun depth(screen: LauncherActivity.Screen): Int = when (screen) {
    LauncherActivity.Screen.Main -> 0
    LauncherActivity.Screen.Controls, LauncherActivity.Screen.Display, LauncherActivity.Screen.Data,
    LauncherActivity.Screen.Language, LauncherActivity.Screen.Faq -> 1
    LauncherActivity.Screen.TouchKeys, LauncherActivity.Screen.GamepadButtons,
    LauncherActivity.Screen.ControlsHelp, LauncherActivity.Screen.DataSets, LauncherActivity.Screen.Editor -> 3
    else -> 2
}

@Composable
private fun Screen(a: LauncherActivity, screen: LauncherActivity.Screen) {
    when (screen) {
        LauncherActivity.Screen.Main -> MainScreen(a)
        LauncherActivity.Screen.Language -> LanguageScreen(a)
        LauncherActivity.Screen.GameLanguage -> GameLanguageScreen(a)
        LauncherActivity.Screen.LauncherLanguage -> LauncherLanguageScreen(a)
        LauncherActivity.Screen.Data -> DataScreen(a)
        LauncherActivity.Screen.GameData -> GameDataScreen(a)
        LauncherActivity.Screen.DataSets -> DataSetsScreen(a)
        LauncherActivity.Screen.Saves -> SavesScreen(a)
        LauncherActivity.Screen.LauncherSettings -> LauncherSettingsScreen(a)
        LauncherActivity.Screen.Logs -> LogsScreen(a)
        LauncherActivity.Screen.Controls -> ControlsScreen(a)
        LauncherActivity.Screen.Touch -> TouchScreen(a)
        LauncherActivity.Screen.TouchKeys -> TouchKeysScreen(a)
        LauncherActivity.Screen.Editor -> Unit  // a View of its own (LauncherActivity.openEditor)
        LauncherActivity.Screen.Gamepads -> GamepadsScreen(a)
        LauncherActivity.Screen.GamepadButtons -> GamepadButtonsScreen(a)
        LauncherActivity.Screen.ControlsHelp -> ControlsHelpScreen(a)
        LauncherActivity.Screen.ForceFeedback -> ForceFeedbackScreen(a)
        LauncherActivity.Screen.Faq -> FaqScreen(a)
        LauncherActivity.Screen.Display -> DisplayScreen(a)
        LauncherActivity.Screen.Advanced -> AdvancedScreen(a)
    }
}

/** A question of the activity's; `dismiss` takes it off the screen. */
@Composable
fun DialogFor(d: LauncherActivity.Dialog, dismiss: () -> Unit) {
    val close: () -> Unit = {
        dismiss()
        d.onClose?.invoke()
    }
    AlertDialog(
        onDismissRequest = close,
        confirmButton = {
            TextButton(onClick = {
                dismiss()
                d.onConfirm?.invoke()
                d.onClose?.invoke()
            }, modifier = Modifier.focusRim(0.dp, corner = ROUND)) {
                Text(d.confirm, color = GameColors.Gold, fontWeight = FontWeight.Bold)
            }
        },
        dismissButton = if (d.onConfirm == null) null else {
            {
                TextButton(onClick = close, modifier = Modifier.focusRim(0.dp, corner = ROUND)) {
                    Text(stringResource(android.R.string.cancel), color = GameColors.MenuBlue)
                }
            }
        },
        title = { Text(d.title, color = GameColors.Gold, fontWeight = FontWeight.Black) },
        text = {
            val messageScroll = rememberScrollState()
            Column(Modifier.scrollBar(messageScroll).verticalScroll(messageScroll)) {
                // Line by line, for the keys that scroll a long message; a short one is no stop before its buttons.
                for (line in d.message.split('\n'))
                    Text(line, color = GameColors.Silver,
                        modifier = if (line.isBlank()) Modifier.clearAndSetSemantics {}
                            else Modifier.readable { messageScroll.maxValue in 1 until Int.MAX_VALUE })
            }
        },
        containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
    )
}

/* Text that scrolls: a gamepad or a keyboard walks over it a piece at a time,
 * each brought into view as it takes the focus.  Never with touch, which
 * scrolls by itself.  `long`: whether there is anything to scroll. */
@Composable
private fun Modifier.readable(long: () -> Boolean = { true }): Modifier {
    val input = LocalInputModeManager.current
    return focusRim().focusProperties { canFocus = input.inputMode != InputMode.Touch && long() }.focusable()
}

/* The width a column of menu buttons keeps on a wide screen. */
private val MENU_WIDTH = 440.dp

// ---- The first screen ----

/* The title card with Play on the left, the settings on the right, the
 * author under the card and the build's version under the buttons. */
@Composable
private fun MainScreen(a: LauncherActivity) {
    val active = a.activeSet
    BoxWithConstraints(
        Modifier
            .fillMaxSize()
            .windowInsetsPadding(LauncherInsets)
            .padding(24.dp)
    ) {
        val narrow = maxWidth < NARROW
        val card = @Composable { modifier: Modifier ->
            Column(
                modifier
                    .clip(RoundedCornerShape(24.dp))
                    .background(GameColors.PanelFill)
                    .border(1.dp, GameColors.PillEdge.copy(alpha = 0.5f), RoundedCornerShape(24.dp))
                    .padding(28.dp),
                verticalArrangement = Arrangement.Center,
            ) {
                GameTitle()
                /* Room enough that the name sits high and Play low, each
                 * with the card's space about it -- less while an update is
                 * offered under Play. */
                Spacer(Modifier.height(if (a.update != null) 20.dp else 40.dp))
                GoldButton(
                    stringResource(R.string.play),
                    onClick = { a.startGame() },
                    enabled = active != null,
                    modifier = Modifier.fillMaxWidth(),
                    height = if (a.update != null) 56.dp else 72.dp,
                )
                if (active == null) {
                    Spacer(Modifier.height(8.dp))
                    Hint(stringResource(R.string.no_active_data_set))
                }
                UpdateOffer(a)
            }
        }
        val menu = @Composable { each: Modifier ->
            MainMenuButton(stringResource(R.string.controls_hub), each) { a.go(LauncherActivity.Screen.Controls) }
            MainMenuButton(stringResource(R.string.display_settings), each) { a.go(LauncherActivity.Screen.Display) }
            MainMenuButton(stringResource(R.string.data_settings), each) { a.go(LauncherActivity.Screen.Data) }
            MainMenuButton(stringResource(R.string.language_label), each) { a.go(LauncherActivity.Screen.Language) }
            MainMenuButton(stringResource(R.string.faq_title), each) { a.go(LauncherActivity.Screen.Faq) }
            MainMenuButton(stringResource(R.string.advanced_title), each) { a.go(LauncherActivity.Screen.Advanced) }
        }
        val corner = @Composable { text: String, modifier: Modifier, align: androidx.compose.ui.text.style.TextAlign ->
            Text(
                text,
                modifier = modifier,
                color = GameColors.Muted,
                fontSize = 12.sp,
                letterSpacing = 1.sp,
                textAlign = align,
            )
        }
        val version = @Composable { modifier: Modifier ->
            corner(a.versionLabel(), modifier, androidx.compose.ui.text.style.TextAlign.End)
        }
        val author = @Composable { modifier: Modifier ->
            corner(AUTHOR, modifier, androidx.compose.ui.text.style.TextAlign.Start)
        }
        if (narrow) {
            val scroll = rememberScrollState()
            Column(Modifier.fillMaxSize().scrollBar(scroll).verticalScroll(scroll), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                card(Modifier.fillMaxWidth())
                menu(Modifier.fillMaxWidth())
                Row(Modifier.fillMaxWidth().padding(top = 8.dp)) {
                    author(Modifier.weight(1f))
                    version(Modifier)
                }
            }
        } else {
            /* One block, one height: the card fills it and the buttons share
             * it, so the first button's top is the card's top and the
             * last one's bottom the card's bottom, whatever the window --
             * never measured from what the buttons happen to hold, which is
             * what let the two drift apart once the window settled.
             *
             * Centred on its own, the same room above it as below: the build's
             * version sits in the corner of the room below and moves nothing,
             * where as a line under the block it used to push it up. */
            val block = (maxHeight - 48.dp).coerceIn(260.dp, 440.dp)
            /* Below the block down to the screen's edge: the block's share of
             * the room, and the 24 dp of padding round it all. */
            val below = (maxHeight - block) / 2 + 24.dp
            /* Letter spacing leaves half a space after the last letter; moved
             * over by that, the version ends where the buttons end. */
            val trailing = with(LocalDensity.current) { 0.5.sp.toDp() }
            Box(Modifier.fillMaxSize()) {
                Row(
                    Modifier.align(Alignment.Center).fillMaxWidth().height(block),
                    horizontalArrangement = Arrangement.spacedBy(24.dp),
                ) {
                    card(Modifier.weight(1.25f).fillMaxHeight())
                    Column(Modifier.weight(1f).fillMaxHeight(), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                        menu(Modifier.fillMaxWidth().weight(1f))
                    }
                }
                /* The version halfway down that room, its end under the
                 * buttons' right edge, and the author the same in the other
                 * corner, under the card's left edge. */
                Box(
                    Modifier.align(Alignment.BottomEnd).offset(x = trailing, y = 24.dp).height(below),
                    contentAlignment = Alignment.CenterEnd,
                ) {
                    version(Modifier)
                }
                Box(
                    Modifier.align(Alignment.BottomStart).offset(y = 24.dp).height(below),
                    contentAlignment = Alignment.CenterStart,
                ) {
                    author(Modifier)
                }
            }
        }
    }
}

/* A newer release under Play: what it is, its notes, Download and Skip; while
 * it downloads, how far and Cancel.  Nothing when there is none. */
@Composable
private fun UpdateOffer(a: LauncherActivity) {
    val release = a.update ?: return
    Spacer(Modifier.height(8.dp))
    Text(
        stringResource(R.string.update_available, release.version, AppUpdater.installedVersion(a)),
        color = GameColors.Gold,
        fontWeight = FontWeight.Bold,
        maxLines = 1,
        overflow = TextOverflow.Ellipsis,
    )
    Spacer(Modifier.height(6.dp))
    if (a.updatePercent >= 0) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            LinearProgressIndicator(
                progress = { a.updatePercent / 100f },
                modifier = Modifier.weight(1f),
                color = GameColors.Gold,
                trackColor = GameColors.Pill,
            )
            Hint("${a.updatePercent}%")
            SmallPill(stringResource(android.R.string.cancel), { a.cancelUpdateDownload() })
        }
    } else {
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            SmallPill(stringResource(R.string.update_whats_new), { a.showUpdateNotes() }, Modifier.weight(1f))
            SmallPill(stringResource(R.string.update_download), { a.downloadUpdate() }, Modifier.weight(1f))
            SmallPill(stringResource(R.string.update_skip), { a.skipUpdate() }, Modifier.weight(1f))
        }
    }
}

/* The launcher's updates on the Advanced screen: this build's version, the
 * check at the launcher's start, and a check now that says what it found; a
 * newer release found is offered here as under Play (What's new, Download,
 * Skip, the download's progress). */
@Composable
private fun UpdatesPanel(a: LauncherActivity, modifier: Modifier) {
    val preferences = remember { GamePreferences.get(a) }
    var atStart by remember { mutableStateOf(preferences.getBoolean(GamePreferences.UPDATE_CHECK_AT_START, true)) }
    Panel(modifier) {
        Label(stringResource(R.string.update_section))
        Hint(stringResource(R.string.update_version, AppUpdater.installedVersion(a)))
        SwitchRow(stringResource(R.string.update_check_at_start), atStart, { on ->
            atStart = on
            preferences.edit().putBoolean(GamePreferences.UPDATE_CHECK_AT_START, on).apply()
        }, note = stringResource(R.string.update_check_note))
        MenuButton(stringResource(R.string.update_check_now), { a.checkForUpdate(true) }, Modifier.fillMaxWidth())
        if (a.status.isNotEmpty())
            Hint(a.status, color = GameColors.Gold)
        UpdateOffer(a)
    }
}

/* A rimmed pill lower than QuietButton: the card under Play has room for one
 * short row. */
@Composable
private fun SmallPill(text: String, onClick: () -> Unit, modifier: Modifier = Modifier) {
    val source = remember { MutableInteractionSource() }
    OutlinedButton(
        onClick = onClick,
        modifier = modifier.heightIn(min = 36.dp),
        shape = RoundedCornerShape(50),
        border = focusBorder(source, BorderStroke(1.dp, GameColors.PillEdge)),
        contentPadding = PaddingValues(horizontal = 10.dp, vertical = 4.dp),
        interactionSource = source,
    ) {
        Text(text, color = GameColors.MenuBlue, autoSize = shrinkToFit(), maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}

/* Who made the port, in the corner opposite the version. */
private const val AUTHOR = "ZloiKILLER \u00a9 2026"

/* Below this width a window gets one column instead of two: a small DeX
 * window, a split screen. */
private val NARROW = 640.dp

@Composable
private fun MainMenuButton(text: String, modifier: Modifier = Modifier.fillMaxWidth(), onClick: () -> Unit) {
    MenuButton(text, onClick, modifier, height = 44.dp)
}

/* The name as the game's title card has it: heavy white capitals, centred,
 * in two lines of one text -- so both come out in the same face and the same
 * size, fitted to the card's width by the longer. */
@Composable
private fun GameTitle() {
    BasicText(
        "NEED FOR SPEED III\nHOT PURSUIT",
        modifier = Modifier.fillMaxWidth(),
        style = TextStyle(
            fontWeight = FontWeight.Black,
            letterSpacing = 0.5.sp,
            color = GameColors.Silver,
            textAlign = androidx.compose.ui.text.style.TextAlign.Center,
        ),
        maxLines = 2,
        autoSize = TextAutoSize.StepBased(minFontSize = 16.sp, maxFontSize = 46.sp),
    )
}

// ---- Language ----

/** The Language menu: the game's own languages, and the launcher's. */
@Composable
private fun LanguageScreen(a: LauncherActivity) {
    ScreenFrame(stringResource(R.string.language_label), onBack = { a.go(LauncherActivity.Screen.Main) }) {
        Column(Modifier.widthIn(max = MENU_WIDTH), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            MainMenuButton(stringResource(R.string.game_language_title)) { a.go(LauncherActivity.Screen.GameLanguage) }
            MainMenuButton(stringResource(R.string.launcher_language_title)) { a.go(LauncherActivity.Screen.LauncherLanguage) }
        }
    }
}

/** The languages of the game's texts and voices, each by what the active data
 *  set has of it (GameLanguages).  Until a voice is chosen, the voices go with
 *  the texts where the data has them. */
@Composable
private fun GameLanguageScreen(a: LauncherActivity) {
    val preferences = remember { GamePreferences.get(a) }
    val active = a.activeSet
    val texts = remember(active) { if (active == null) emptyList() else GameLanguages.texts(a.dataRoot()) }
    val voices = remember(active) { if (active == null) emptyList() else GameLanguages.voices(a.dataRoot()) }
    var written by remember(active) { mutableStateOf(GameLanguages.chosenTexts(preferences, texts, voices)) }
    var spoken by remember(active) { mutableStateOf(GameLanguages.chosenVoices(preferences, texts, voices)) }
    ScreenFrame(stringResource(R.string.game_language_title), onBack = { a.go(LauncherActivity.Screen.Language) }) {
        if (active == null) {
            Hint(stringResource(R.string.no_active_data_set))
            return@ScreenFrame
        }
        Hint(stringResource(R.string.game_language_note))
        val choose = { key: String, language: GameLanguages.Language ->
            preferences.edit().putString(key, language.id).commit()
            written = GameLanguages.chosenTexts(preferences, texts, voices)
            spoken = GameLanguages.chosenVoices(preferences, texts, voices)
        }
        TwoPanes(
            scrollNarrow = false,
            first = { modifier, _ ->
                Panel(modifier) {
                    Label(stringResource(R.string.game_language_texts))
                    ChoiceList(texts.map { it.title }, texts.indexOf(written)) { choose(GamePreferences.GAME_LANGUAGE, texts[it]) }
                }
            },
            second = { modifier, _ ->
                if (voices.isNotEmpty()) Panel(modifier) {
                    Label(stringResource(R.string.game_language_voices))
                    ChoiceList(voices.map { it.title }, voices.indexOf(spoken)) { choose(GamePreferences.GAME_SPEECH, voices[it]) }
                }
            },
        )
    }
}

/** Language of the launcher only. */
@Composable
private fun LauncherLanguageScreen(a: LauncherActivity) {
    val preferences = remember { GamePreferences.get(a) }
    val tags = remember { a.resources.getStringArray(R.array.language_tags) }
    val names = remember { a.resources.getStringArray(R.array.language_names) }
    val current = preferences.getString(GamePreferences.UI_LANGUAGE, GamePreferences.UI_LANGUAGE_SYSTEM)
    ScreenFrame(stringResource(R.string.launcher_language_title), onBack = { a.go(LauncherActivity.Screen.Language) }) {
        Panel(Modifier.widthIn(max = MENU_WIDTH)) {
            ChoiceList(names.toList(), tags.indexOf(current).coerceAtLeast(0)) { index ->
                if (tags[index] != current) {
                    // commit, not apply: recreate() reads this back in attachBaseContext.
                    preferences.edit().putString(GamePreferences.UI_LANGUAGE, tags[index]).commit()
                    a.go(LauncherActivity.Screen.Main)
                    a.recreate()
                }
            }
        }
    }
}

// ---- Data ----

/** The Data menu: game data, saved games and the launcher's own settings. */
@Composable
private fun DataScreen(a: LauncherActivity) {
    ScreenFrame(stringResource(R.string.data_settings), onBack = { a.go(LauncherActivity.Screen.Main) }) {
        Column(Modifier.widthIn(max = MENU_WIDTH), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            MainMenuButton(stringResource(R.string.game_data_title)) { a.go(LauncherActivity.Screen.GameData) }
            MainMenuButton(stringResource(R.string.saves_title)) { a.go(LauncherActivity.Screen.Saves) }
            MainMenuButton(stringResource(R.string.launcher_settings_title)) { a.go(LauncherActivity.Screen.LauncherSettings) }
            MainMenuButton(stringResource(R.string.logs_title)) { a.go(LauncherActivity.Screen.Logs) }
        }
    }
}

/* How far a long operation is, under the buttons that started it. */
@Composable
private fun OperationStatus(a: LauncherActivity) {
    if (a.busy) {
        if (a.importPercent < 0)
            LinearProgressIndicator(Modifier.fillMaxWidth(), color = GameColors.Gold, trackColor = GameColors.Pill)
        else
            LinearProgressIndicator(
                progress = { a.importPercent / 100f },
                modifier = Modifier.fillMaxWidth(),
                color = GameColors.Gold,
                trackColor = GameColors.Pill,
            )
    }
    if (a.status.isNotEmpty())
        Hint(a.status, color = if (a.busy) GameColors.MenuBlue else GameColors.Gold)
}

/* The data set the game plays, a way to change it, and the two ways to bring
 * one in. */
@Composable
private fun GameDataScreen(a: LauncherActivity) {
    val active = a.activeSet
    ScreenFrame(stringResource(R.string.game_data_title), onBack = { a.go(LauncherActivity.Screen.Data) }, backEnabled = !a.busy) {
        Panel(Modifier.widthIn(max = 640.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    if (active != null) {
                        val line = stringResource(R.string.active_data_set, active.name)
                        val at = line.indexOf(active.name)
                        Text(
                            buildAnnotatedString {
                                append(line)
                                if (at >= 0)
                                    addStyle(SpanStyle(color = GameColors.Gold, fontWeight = FontWeight.Bold), at, at + active.name.length)
                            },
                            color = GameColors.Silver,
                            style = MaterialTheme.typography.titleMedium,
                        )
                    } else {
                        Hint(stringResource(R.string.no_active_data_set), color = GameColors.Silver)
                    }
                }
                Spacer(Modifier.width(12.dp))
                MenuButton(
                    stringResource(R.string.data_change),
                    onClick = { a.openDataSets(LauncherActivity.Screen.GameData) },
                    enabled = !a.busy && a.dataSets.isNotEmpty(),
                    height = 44.dp,
                )
            }
        }
        Hint(stringResource(R.string.data_import_hint), Modifier.widthIn(max = 640.dp))
        Row(Modifier.widthIn(max = 640.dp), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            MenuButton(stringResource(R.string.import_folder), { a.launchFolderPicker() }, Modifier.weight(1f), enabled = !a.busy)
            MenuButton(stringResource(R.string.import_zip), { a.launchZipPicker() }, Modifier.weight(1f), enabled = !a.busy)
            MenuButton(stringResource(R.string.import_image), { a.launchImagePicker() }, Modifier.weight(1f), enabled = !a.busy)
        }
        Column(Modifier.widthIn(max = 640.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            OperationStatus(a)
        }
    }
}

/* Every data set on the device: make one the game's, or delete one.  The
 * rows keep their places; the active one is framed in gold, and the frame and
 * its mark move to the next one as it is switched to, the row working while
 * its folders move. */
@Composable
private fun DataSetsScreen(a: LauncherActivity) {
    val working = a.dataSetWorking
    ScreenFrame(stringResource(R.string.game_data_title), onBack = { a.go(a.dataSetsFrom) }) {
        Hint(stringResource(R.string.data_sets_hint), Modifier.widthIn(max = 640.dp))
        a.dataSets.forEach { set ->
            key(set.id) {
                val state = when {
                    working == set.id -> DataSetRow.Working
                    set.active -> DataSetRow.Active
                    else -> DataSetRow.Idle
                }
                val frame by animateColorAsState(
                    if (state == DataSetRow.Active) GameColors.Gold else GameColors.Gold.copy(alpha = 0f),
                    tween(300), label = "frame")
                val name by animateColorAsState(
                    if (state == DataSetRow.Active) GameColors.Gold else GameColors.Silver, tween(300), label = "name")
                Panel(Modifier.widthIn(max = 640.dp).border(2.dp, frame, RoundedCornerShape(20.dp))) {
                    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        Row(Modifier.weight(1f), verticalAlignment = Alignment.CenterVertically) {
                            Text(
                                set.name,
                                Modifier.weight(1f, fill = false),
                                color = name,
                                fontWeight = if (state == DataSetRow.Active) FontWeight.Bold else FontWeight.Normal,
                                style = MaterialTheme.typography.titleMedium,
                                maxLines = 2,
                                overflow = TextOverflow.Ellipsis,
                            )
                            IconButton({ a.renaming = set }, Modifier.focusRim(0.dp, corner = ROUND), enabled = working != set.id) {
                                Icon(Icons.Filled.Edit, contentDescription = stringResource(R.string.data_rename_title),
                                    tint = GameColors.MenuBlue, modifier = Modifier.size(20.dp))
                            }
                        }
                        AnimatedContent(
                            targetState = state,
                            transitionSpec = { fadeIn(tween(220)) togetherWith fadeOut(tween(160)) },
                            label = "mark",
                        ) { shown ->
                            when (shown) {
                                DataSetRow.Working -> Box(Modifier.height(40.dp), contentAlignment = Alignment.Center) {
                                    CircularProgressIndicator(Modifier.size(24.dp), color = GameColors.Gold, strokeWidth = 3.dp)
                                }
                                DataSetRow.Active -> Box(Modifier.height(40.dp), contentAlignment = Alignment.Center) {
                                    Text(stringResource(R.string.data_set_active_suffix).trim().trim('(', ')'),
                                        color = GameColors.Gold, style = MaterialTheme.typography.labelLarge)
                                }
                                DataSetRow.Idle -> MenuButton(stringResource(R.string.switch_data), { a.switchDataSet(set) },
                                    enabled = working == null && !a.busy, height = 40.dp)
                            }
                        }
                        QuietButton(stringResource(R.string.delete), { a.confirmDelete(set) }, enabled = working == null && !a.busy)
                    }
                }
            }
        }
    }
}

private enum class DataSetRow { Idle, Working, Active }

/* The set's name in a field, chosen whole so typing replaces it; OK with
 * nothing in it is held back. */
@Composable
private fun RenameDialog(a: LauncherActivity, set: DataSetManager.DataSet) {
    var field by remember(set.id) {
        mutableStateOf(TextFieldValue(set.name, TextRange(0, set.name.length)))
    }
    val focus = remember { FocusRequester() }
    val close = { a.renaming = null }
    val confirm = {
        if (field.text.isNotBlank()) {
            a.renameDataSet(set, field.text)
            close()
        }
    }
    AlertDialog(
        onDismissRequest = close,
        confirmButton = {
            TextButton(onClick = confirm, modifier = Modifier.focusRim(0.dp, corner = ROUND), enabled = field.text.isNotBlank()) {
                Text(stringResource(android.R.string.ok), color = GameColors.Gold, fontWeight = FontWeight.Bold)
            }
        },
        dismissButton = {
            TextButton(onClick = close, modifier = Modifier.focusRim(0.dp, corner = ROUND)) {
                Text(stringResource(android.R.string.cancel), color = GameColors.MenuBlue)
            }
        },
        title = { Text(stringResource(R.string.data_rename_title), color = GameColors.Gold, fontWeight = FontWeight.Black) },
        text = {
            OutlinedTextField(
                value = field,
                onValueChange = { if (it.text.length <= DataSetManager.MAX_NAME) field = it },
                singleLine = true,
                label = { Text(stringResource(R.string.data_rename_label)) },
                keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.Sentences, imeAction = ImeAction.Done),
                keyboardActions = KeyboardActions(onDone = { confirm() }),
                modifier = Modifier.fillMaxWidth().focusRequester(focus),
            )
        },
        containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
    )
    LaunchedEffect(set.id) { focus.requestFocus() }
}

/* Which data set a screen works on: its name in gold within the line, and
 * Change to pick another.  Nothing when no set is active. */
@Composable
private fun ActiveSetLine(a: LauncherActivity, line: String) {
    val active = a.activeSet ?: return
    Panel(Modifier.widthIn(max = 640.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            val at = line.indexOf(active.name)
            Text(
                buildAnnotatedString {
                    append(line)
                    if (at >= 0)
                        addStyle(SpanStyle(color = GameColors.Gold, fontWeight = FontWeight.Bold), at, at + active.name.length)
                },
                Modifier.weight(1f),
                color = GameColors.Silver,
                style = MaterialTheme.typography.titleMedium,
            )
            Spacer(Modifier.width(12.dp))
            MenuButton(stringResource(R.string.data_change), { a.openDataSets(LauncherActivity.Screen.Saves) },
                enabled = !a.busy && a.dataSets.isNotEmpty(), height = 44.dp)
        }
    }
}

@Composable
private fun SavesScreen(a: LauncherActivity) {
    val preferences = remember { GamePreferences.get(a) }
    var withSettings by remember { mutableStateOf(preferences.getBoolean(GamePreferences.SAVES_INCLUDE_SETTINGS, false)) }
    val available = !a.busy && a.activeSet != null
    val backupTime = remember(a.busy, a.activeSet) { a.savesBackupTime() }
    ScreenFrame(stringResource(R.string.saves_title), onBack = { a.go(LauncherActivity.Screen.Data) }, backEnabled = !a.busy) {
        ActiveSetLine(a, stringResource(R.string.saves_of_set, a.activeSet?.name ?: ""))
        Hint(stringResource(R.string.saves_hint), Modifier.widthIn(max = 640.dp))
        Hint(stringResource(R.string.saves_contents), Modifier.widthIn(max = 640.dp))
        Panel(Modifier.widthIn(max = 640.dp)) {
            SwitchRow(stringResource(R.string.saves_include_settings), withSettings, { on ->
                withSettings = on
                preferences.edit().putBoolean(GamePreferences.SAVES_INCLUDE_SETTINGS, on).apply()
            })
        }
        Row(Modifier.widthIn(max = 640.dp), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            MenuButton(stringResource(R.string.import_saves), { a.launchSaveImport() }, Modifier.weight(1f), enabled = available)
            MenuButton(stringResource(R.string.export_saves), { a.launchSaveExport() }, Modifier.weight(1f), enabled = available)
        }
        if (backupTime != 0L)
            MenuButton(stringResource(R.string.saves_restore), { a.confirmRestoreSaves(backupTime) },
                Modifier.widthIn(max = 640.dp).fillMaxWidth(), enabled = available)
        Column(Modifier.widthIn(max = 640.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            OperationStatus(a)
        }
    }
}

/* The logs the game and the app have written: to a file, to another app, to
 * the developer, or gone.  Sorted out in LogBundle. */
@Composable
private fun LogsScreen(a: LauncherActivity) {
    val files = remember(a.logsChanged, a.busy) { LogBundle.files(a) }
    val toDeveloper = stringResource(R.string.developer_email).isNotEmpty()
    ScreenFrame(stringResource(R.string.logs_title), onBack = { a.go(LauncherActivity.Screen.Data) }, backEnabled = !a.busy) {
        Hint(stringResource(R.string.logs_hint), Modifier.widthIn(max = 640.dp))
        Hint(if (files.isEmpty()) stringResource(R.string.logs_no_files)
             else stringResource(R.string.logs_files, files.size, Formatter.formatShortFileSize(a, LogBundle.bytes(files))),
             Modifier.widthIn(max = 640.dp), color = GameColors.Gold)
        Row(Modifier.widthIn(max = 640.dp), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            MenuButton(stringResource(R.string.logs_export), { a.launchLogExport() }, Modifier.weight(1f), enabled = !a.busy)
            MenuButton(stringResource(R.string.logs_share), { a.sendLogs(false) }, Modifier.weight(1f), enabled = !a.busy)
        }
        Row(Modifier.widthIn(max = 640.dp), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            if (toDeveloper)
                MenuButton(stringResource(R.string.logs_send), { a.sendLogs(true) }, Modifier.weight(1f), enabled = !a.busy)
            MenuButton(stringResource(R.string.logs_clear), { a.confirmClearLogs() }, Modifier.weight(1f), enabled = !a.busy)
        }
        Column(Modifier.widthIn(max = 640.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            OperationStatus(a)
        }
    }
}

@Composable
private fun LauncherSettingsScreen(a: LauncherActivity) {
    ScreenFrame(stringResource(R.string.launcher_settings_title), onBack = { a.go(LauncherActivity.Screen.Data) }, backEnabled = !a.busy) {
        Hint(stringResource(R.string.launcher_settings_hint), Modifier.widthIn(max = 640.dp))
        Row(Modifier.widthIn(max = 640.dp), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            MenuButton(stringResource(R.string.import_launcher), { a.launchLauncherImport() }, Modifier.weight(1f), enabled = !a.busy)
            MenuButton(stringResource(R.string.export_launcher), { a.launchLauncherExport() }, Modifier.weight(1f), enabled = !a.busy)
        }
        Column(Modifier.widthIn(max = 640.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            OperationStatus(a)
        }
    }
}

// ---- Controls ----

/* Split screen help lives on the Gamepads screen, beside the steps it walks
 * through. */
@Composable
private fun ControlsScreen(a: LauncherActivity) {
    ScreenFrame(stringResource(R.string.controls_hub), onBack = { a.go(LauncherActivity.Screen.Main) }) {
        Column(Modifier.widthIn(max = MENU_WIDTH), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            MainMenuButton(stringResource(R.string.controls_touch)) { a.go(LauncherActivity.Screen.Touch) }
            MainMenuButton(stringResource(R.string.controls_gamepad)) { a.go(LauncherActivity.Screen.Gamepads) }
            MainMenuButton(stringResource(R.string.controls_force_feedback)) { a.go(LauncherActivity.Screen.ForceFeedback) }
        }
    }
}

/* Where the game's Force Feedback effects are felt: nowhere, on the phone or on
 * the gamepad -- one of them, never two at once.  What each one plays, and how,
 * is GameHaptics' own; how strong a pad plays is the game's own menu's. */
@Composable
private fun ForceFeedbackScreen(a: LauncherActivity) {
    val preferences = remember { GamePreferences.get(a) }
    val outputs = GamePreferences.FORCE_FEEDBACK_OUTPUTS
    // Read again each time the launcher comes back: the game's Vibration button changes it too.
    var output by remember(a.resumes) {
        mutableIntStateOf(GamePreferences.indexOf(outputs, GamePreferences.forceFeedback(preferences)))
    }
    ScreenFrame(stringResource(R.string.controls_force_feedback), onBack = { a.go(LauncherActivity.Screen.Controls) }) {
        Hint(stringResource(R.string.force_feedback_hint), Modifier.widthIn(max = 640.dp))
        Panel(Modifier.widthIn(max = 640.dp)) {
            SegmentedChoice(
                listOf(stringResource(R.string.force_feedback_off), stringResource(R.string.force_feedback_phone),
                    stringResource(R.string.force_feedback_gamepad)),
                output,
                { index ->
                    output = index
                    GamePreferences.setForceFeedback(preferences, outputs[index])
                },
            )
            Hint(stringResource(when (outputs[output]) {
                GamePreferences.FORCE_FEEDBACK_PHONE -> R.string.force_feedback_phone_note
                GamePreferences.FORCE_FEEDBACK_GAMEPAD -> R.string.force_feedback_gamepad_note
                else -> R.string.force_feedback_off_note
            }))
        }
    }
}

/* The on-screen controls: a live preview on the left -- the overlay itself,
 * at the size it will have in the game -- and what can be set about them on
 * the right, each setting written the moment it changes. */
@Composable
private fun TouchScreen(a: LauncherActivity) {
    val preferences = remember { GamePreferences.get(a) }
    fun refresh() = a.touchPreview?.refreshSettings()
    ScreenFrame(stringResource(R.string.touch_settings), onBack = { a.leaveToControls() }, scroll = false) {
        TwoPanes(
            secondWidth = 300.dp,
            first = { modifier, narrow ->
                Column(if (narrow) modifier.height(240.dp) else modifier, verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    AndroidView(
                        factory = { context ->
                            FrameLayout(context).also { host ->
                                val overlay = TouchControlsOverlay(a, true)
                                a.touchPreview = overlay
                                TouchPreviewFrame.attach(a, host, overlay)
                            }
                        },
                        onRelease = { host ->
                            val overlay = host.getChildAt(0) as? TouchControlsOverlay
                            overlay?.releaseAll()
                            if (a.touchPreview === overlay) a.touchPreview = null
                        },
                        modifier = Modifier
                            .fillMaxWidth()
                            .weight(1f)
                            .clip(RoundedCornerShape(20.dp))
                            .background(GameColors.Deep)
                            .border(1.dp, GameColors.PillEdge.copy(alpha = 0.5f), RoundedCornerShape(20.dp)),
                    )
                    Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        MenuButton(stringResource(R.string.edit_touch_layout), { a.openEditor() }, Modifier.weight(1f),
                            height = 48.dp, shrink = true)
                        MenuButton(stringResource(R.string.touch_keys_button), { a.go(LauncherActivity.Screen.TouchKeys) }, height = 48.dp)
                    }
                }
            },
            second = { modifier, narrow ->
                val scroll = rememberScrollState()
                Column(
                    if (narrow) modifier else modifier.scrollBar(scroll).verticalScroll(scroll),
                    verticalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    // Turned off only with the game closed: in a game it would leave no way to play by touch.
                    val gameRunning = remember { GameProcess.running(a) }
                    BooleanSetting(preferences, GamePreferences.TOUCH_ENABLED, true,
                        stringResource(R.string.pref_touch_enabled),
                        if (gameRunning) stringResource(R.string.touch_enabled_game_running) else null,
                        enabled = !gameRunning) { refresh() }
                    val layoutLabel = stringResource(R.string.touch_layout_label)
                    Label(layoutLabel, Modifier.clearAndSetSemantics {})
                    val layouts = arrayOf(GamePreferences.TOUCH_LAYOUT_STANDARD, GamePreferences.TOUCH_LAYOUT_MIRRORED)
                    var layout by remember {
                        mutableIntStateOf(GamePreferences.indexOf(layouts,
                            preferences.getString(GamePreferences.TOUCH_LAYOUT, GamePreferences.TOUCH_LAYOUT_STANDARD)))
                    }
                    DropdownPill(
                        layoutLabel,
                        listOf(stringResource(R.string.layout_right_handed), stringResource(R.string.layout_left_handed)),
                        layout, { index ->
                            layout = index
                            GamePreferences.setTouchLayout(preferences, layouts[index])
                            refresh()
                        }, Modifier.fillMaxWidth())
                    val pointerLabel = stringResource(R.string.touch_pointer_label)
                    Label(pointerLabel, Modifier.clearAndSetSemantics {})
                    val pointers = arrayOf(GamePreferences.TOUCH_POINTER_TAP, GamePreferences.TOUCH_POINTER_TOUCHPAD)
                    var pointer by remember {
                        mutableIntStateOf(GamePreferences.indexOf(pointers,
                            preferences.getString(GamePreferences.TOUCH_POINTER, GamePreferences.TOUCH_POINTER_TAP)))
                    }
                    DropdownPill(
                        pointerLabel,
                        listOf(stringResource(R.string.touch_pointer_tap), stringResource(R.string.touch_pointer_touchpad)),
                        pointer, { index ->
                            pointer = index
                            preferences.edit().putString(GamePreferences.TOUCH_POINTER, pointers[index]).apply()
                        }, Modifier.fillMaxWidth())
                    Hint(stringResource(R.string.touch_pointer_note))
                    IntSetting(preferences, GamePreferences.TOUCH_OPACITY, 65, 20..100, stringResource(R.string.opacity_label), { "$it%" }) { refresh() }
                    IntSetting(preferences, GamePreferences.TOUCH_SIZE, 100, 70..115, stringResource(R.string.size_label), { "$it%" }) { refresh() }
                    IntSetting(preferences, GamePreferences.TOUCH_EDGE, 0, 0..32, stringResource(R.string.touch_edge_label), { "$it dp" }) { refresh() }
                    BooleanSetting(preferences, GamePreferences.TOUCH_NOTCH_SAFE, true,
                        stringResource(R.string.touch_notch_safe), stringResource(R.string.touch_notch_safe_note)) { refresh() }
                    BooleanSetting(preferences, GamePreferences.TOUCH_AUTO_HIDE, false,
                        stringResource(R.string.touch_dim_label), stringResource(R.string.touch_dim_note)) { refresh() }
                    val delayLabel = stringResource(R.string.auto_hide_delay)
                    IntSetting(preferences, GamePreferences.TOUCH_HIDE_SECONDS, 4, 1..30, "", { "" }, { delayLabel.format(it) }) { refresh() }
                }
            },
        )
    }
}

/* Two panes side by side -- the second `secondWidth` wide, or as wide as the
 * first -- or, on a narrow window, one above the other in a column that
 * scrolls.  Each pane is handed the modifier that sizes it and whether the
 * window is narrow. */
@Composable
private fun TwoPanes(
    secondWidth: androidx.compose.ui.unit.Dp? = null,
    scrollNarrow: Boolean = true,
    first: @Composable (Modifier, Boolean) -> Unit,
    second: @Composable (Modifier, Boolean) -> Unit,
) {
    BoxWithConstraints(Modifier.fillMaxWidth()) {
        val bounded = constraints.hasBoundedHeight
        if (maxWidth < NARROW) {
            val scroll = rememberScrollState()
            Column(
                if (scrollNarrow && bounded) Modifier.fillMaxSize().scrollBar(scroll).verticalScroll(scroll) else Modifier.fillMaxWidth(),
                verticalArrangement = Arrangement.spacedBy(16.dp),
            ) {
                first(Modifier.fillMaxWidth(), true)
                second(Modifier.fillMaxWidth(), true)
            }
        } else {
            Row(
                if (bounded) Modifier.fillMaxSize() else Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(20.dp),
            ) {
                val fill = if (bounded) Modifier.fillMaxHeight() else Modifier
                first(Modifier.weight(1f).then(fill), false)
                second((if (secondWidth != null) Modifier.width(secondWidth) else Modifier.weight(1f)).then(fill), false)
            }
        }
    }
}

@Composable
private fun BooleanSetting(
    preferences: android.content.SharedPreferences,
    key: String,
    default: Boolean,
    text: String,
    note: String?,
    enabled: Boolean = true,
    changed: () -> Unit,
) {
    var on by remember { mutableStateOf(preferences.getBoolean(key, default)) }
    SwitchRow(text, on, { value ->
        on = value
        preferences.edit().putBoolean(key, value).apply()
        changed()
    }, note, enabled)
}

@Composable
private fun IntSetting(
    preferences: android.content.SharedPreferences,
    key: String,
    default: Int,
    range: IntRange,
    text: String,
    format: (Int) -> String,
    label: ((Int) -> String)? = null,
    changed: () -> Unit,
) {
    var value by remember { mutableIntStateOf(preferences.getInt(key, default).coerceIn(range)) }
    SliderRow(label?.invoke(value) ?: text, value, range, format) { next ->
        if (next != value) {
            value = next
            preferences.edit().putInt(key, next).apply()
            changed()
        }
    }
}

/* The key each on-screen control is.  The game's controls take the four that
 * drive by themselves, in a running game as well (ControlProfile.lay); another
 * one changed here sends the key chosen, whatever the game has it for. */
@Composable
private fun TouchKeysScreen(a: LauncherActivity) {
    val preferences = remember { GamePreferences.get(a) }
    val actions = remember { GamePreferences.actionLabels(a) }
    val keys = remember { GamePreferences.keyLabels(a) }
    ScreenFrame(stringResource(R.string.touch_keys_title), onBack = { a.go(LauncherActivity.Screen.Touch) }) {
        Hint(stringResource(R.string.touch_keys_hint))
        Panel(Modifier.widthIn(max = 720.dp)) {
            GamePreferences.ACTION_IDS.forEachIndexed { i, action ->
                val drives = i < DRIVING_ACTIONS
                key(action) {
                    val offered = remember {
                        GamePreferences.KEY_VALUES.indices.filter {
                            !drives || ControlProfile.canDriveWith(GamePreferences.keyName(GamePreferences.KEY_VALUES[it]))
                        }
                    }
                    var chosen by remember {
                        mutableIntStateOf(GamePreferences.indexOf(GamePreferences.KEY_VALUES,
                            GamePreferences.getTouchKey(preferences, action)))
                    }
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text(actions[i], Modifier.weight(1f).clearAndSetSemantics {}, color = GameColors.Silver,
                            style = MaterialTheme.typography.bodyLarge)
                        // A key that cannot drive, set before it was left out, shows as none chosen.
                        DropdownPill(actions[i], offered.map { keys[it] }, offered.indexOf(chosen), { index ->
                            chosen = offered[index]
                            preferences.edit().putInt(GamePreferences.touchKey(action), GamePreferences.KEY_VALUES[chosen]).apply()
                        }, Modifier.width(240.dp))
                    }
                }
            }
        }
    }
}

/* Steering and the pedals, the first of GamePreferences.ACTION_IDS. */
private const val DRIVING_ACTIONS = 4

/* Which physical pad is Gamepad 1 and which is Gamepad 2, how each drives a
 * race -- Analog or Digital -- and what their buttons do.  The controls that go
 * with it get into the game by themselves (ControlProfile).  A pad is
 * picked by pressing a button on it rather than from a list, because two pads of
 * the same model share a name and a list could not tell them apart. */
@Composable
private fun GamepadsScreen(a: LauncherActivity) {
    val preferences = remember { GamePreferences.get(a) }
    var edits by remember { mutableIntStateOf(0) }  // Automatic chosen here
    val changes = a.padsChanged + edits  // read, so pads coming and going redraw this
    val pads = remember(changes, a.capturingSlot) { a.pads() }
    ScreenFrame(
        stringResource(R.string.gamepads_title),
        onBack = { a.leaveToControls() },
        action = { QuietButton(stringResource(R.string.controls_help), { a.go(LauncherActivity.Screen.ControlsHelp) }) },
    ) {
        Hint(stringResource(R.string.gamepads_hint))
        val slots = @Composable { modifier: Modifier ->
            for (slot in 0 until GamepadSlots.COUNT) {
                val pinned = GamepadSlots.assigned(preferences, slot).isNotEmpty()
                val pad = pads[slot]
                val status = when {
                    a.capturingSlot == slot -> stringResource(R.string.gamepad_assign_prompt, slot + 1)
                    pinned && pad != null -> pad.name
                    pinned -> stringResource(R.string.gamepad_slot_absent, GamepadSlots.assignedName(preferences, slot))
                    pad != null -> stringResource(R.string.gamepad_slot_auto_now, pad.name)
                    else -> stringResource(R.string.gamepad_slot_auto_none)
                }
                Panel(modifier) {
                    Text(stringResource(R.string.gamepad_slot_label, slot + 1), color = GameColors.Silver,
                        style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Bold)
                    Text(status, color = if (a.capturingSlot == slot) GameColors.Gold else GameColors.MenuBlue,
                        minLines = 2, style = MaterialTheme.typography.bodyMedium)
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        MenuButton(stringResource(R.string.gamepad_assign), { a.capturingSlot = slot }, Modifier.weight(1f), height = 44.dp)
                        QuietButton(stringResource(R.string.gamepad_use_auto), {
                            a.capturingSlot = -1
                            GamepadSlots.useAutomatic(preferences, slot)
                            edits++
                        }, Modifier.weight(1f))
                    }
                    QuietButton(stringResource(R.string.gamepad_buttons), { a.openGamepadButtons(slot) }, Modifier.fillMaxWidth())
                    /* How this pad drives a race: its stick and triggers as
                     * axes, or its D-pad and triggers as keys. */
                    var digital by remember(slot) { mutableStateOf(GamepadButtons.digital(preferences, slot)) }
                    SegmentedChoice(
                        listOf(stringResource(R.string.gamepad_mode_analog), stringResource(R.string.gamepad_mode_digital)),
                        if (digital) 1 else 0,
                        { index ->
                            digital = index == 1
                            GamepadButtons.setDigital(preferences, slot, digital)
                        },
                    )
                    Text(stringResource(if (digital) R.string.gamepad_digital_note else R.string.gamepad_analog_note),
                        color = GameColors.Muted, minLines = 3, style = MaterialTheme.typography.bodyMedium)
                }
            }
        }
        BoxWithConstraints(Modifier.fillMaxWidth()) {
            if (maxWidth < NARROW)
                Column(verticalArrangement = Arrangement.spacedBy(12.dp)) { slots(Modifier.fillMaxWidth()) }
            else
                Row(horizontalArrangement = Arrangement.spacedBy(16.dp)) { slots(Modifier.weight(1f)) }
        }
    }
}

/* What each button of one pad does.  Stored as it is chosen, like the touch
 * keys; NFS3Activity hands it all to the native side when the game starts, and
 * again on going back to a game this was opened over. */
@Composable
private fun GamepadButtonsScreen(a: LauncherActivity) {
    val slot = a.buttonsSlot
    val preferences = remember { GamePreferences.get(a) }
    val buttons = remember { GamepadButtons.buttonLabels(a) }
    val actions = remember { GamepadButtons.actionLabels(a).toList() }
    var generation by remember { mutableIntStateOf(0) }  // Defaults redraws every row
    val digital = remember(slot) { GamepadButtons.digital(preferences, slot) }
    ScreenFrame(
        stringResource(R.string.gamepad_buttons_title, slot + 1),
        onBack = { a.go(LauncherActivity.Screen.Gamepads) },
        action = {
            QuietButton(stringResource(R.string.gamepad_buttons_reset), {
                GamepadButtons.reset(preferences, slot)
                generation++
            })
        },
    ) {
        Hint(stringResource(R.string.gamepad_buttons_hint))
        if (digital)
            Hint(stringResource(R.string.gamepad_buttons_digital_note), color = GameColors.Gold)
        key(generation) {
            Panel(Modifier.widthIn(max = 720.dp)) {
                GamepadButtons.BUTTON_IDS.indices.forEach { button ->
                    var action by remember {
                        mutableIntStateOf(GamePreferences.indexOf(GamepadButtons.ACTION_IDS,
                            GamepadButtons.action(preferences, slot, button)))
                    }
                    /* Digital, the D-pad drives a race whatever it is set to, so
                     * its rows say so instead of offering a choice. */
                    val drives = if (digital) GamepadButtons.digitalAction(button) else null
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text(buttons[button], Modifier.weight(1f).then(if (drives == null) Modifier.clearAndSetSemantics {} else Modifier),
                            color = GameColors.Silver, style = MaterialTheme.typography.bodyLarge)
                        if (drives != null)
                            Text(actions[GamePreferences.indexOf(GamepadButtons.ACTION_IDS, drives)],
                                Modifier.width(240.dp).padding(horizontal = 16.dp), color = GameColors.Gold,
                                style = MaterialTheme.typography.bodyLarge, textAlign = androidx.compose.ui.text.style.TextAlign.Center)
                        else
                            DropdownPill(buttons[button], actions, action, { index ->
                                action = index
                                GamepadButtons.setAction(preferences, slot, button, GamepadButtons.ACTION_IDS[index])
                            }, Modifier.width(240.dp))
                    }
                }
            }
        }
    }
}

/** Order of the split-screen help page: one resource per step, like the FAQ. */
private val CONTROLS_HELP_SECTIONS = intArrayOf(
    R.string.help_split_setup, R.string.help_split_race,
    R.string.help_split_driving, R.string.help_split_digital, R.string.help_split_notes,
)

/** Order of the help page.  One resource per question so that editing one
 *  answer does not invalidate a whole translated page. */
private val FAQ_SECTIONS = intArrayOf(
    R.string.faq_layout_modes, R.string.faq_mouse, R.string.faq_size,
    R.string.faq_edges, R.string.faq_hiding,
    R.string.faq_vibration, R.string.faq_mapping,
    R.string.faq_lights, R.string.faq_screen_data,
    R.string.faq_picture, R.string.faq_network,
)

@Composable
private fun ControlsHelpScreen(a: LauncherActivity) {
    ScreenFrame(stringResource(R.string.controls_help_title), onBack = { a.go(LauncherActivity.Screen.Gamepads) }) {
        HelpSections(remember { CONTROLS_HELP_SECTIONS.map { helpText(a, it) } }, emptyMap())
    }
}

/* The sections one after another, about a blank line apart: a text each, so
 * keys walk the page and a screen reader reads it section by section. */
@Composable
private fun HelpSections(sections: List<AnnotatedString>, icons: Map<String, InlineTextContent>) {
    Panel {
        Column(verticalArrangement = Arrangement.spacedBy(24.dp)) {
            for (section in sections)
                Text(section, Modifier.readable(), color = GameColors.Silver, style = MaterialTheme.typography.bodyLarge,
                    lineHeight = 24.sp, inlineContent = icons)
        }
    }
}

/* The overlay buttons carry no captions, so help text cannot name them.  Each
 * resource string carries the matching symbol instead, and it is shown as the
 * very glyph the overlay draws.  Keeping the symbol in the resource means
 * translators see readable text and cannot lose the mark. */
private val CONTROL_ICONS = mapOf(
    '✓' to R.drawable.ic_faq_confirm,
    '←' to R.drawable.ic_faq_back,
    '↻' to R.drawable.ic_faq_reset,
    '☼' to R.drawable.ic_faq_lights,
)

@Composable
private fun FaqScreen(a: LauncherActivity) {
    val icons = CONTROL_ICONS.map { (marker, drawable) ->
        marker.toString() to InlineTextContent(Placeholder(1.4.em, 1.4.em, PlaceholderVerticalAlign.Center)) {
            Icon(painterResource(drawable), contentDescription = null, tint = GameColors.Gold, modifier = Modifier.fillMaxSize())
        }
    }.toMap()
    ScreenFrame(stringResource(R.string.faq_title), onBack = { a.go(LauncherActivity.Screen.Main) }) {
        HelpSections(remember { FAQ_SECTIONS.map { withControlIcons(helpText(a, it)) } }, icons)
    }
}

/* A section, its <b> markup kept as bold. */
private fun helpText(context: Context, section: Int): AnnotatedString = buildAnnotatedString {
    appendSpanned(context.getText(section))
}

private fun AnnotatedString.Builder.appendSpanned(text: CharSequence) {
    val start = length
    append(text.toString())
    if (text is Spanned) {
        for (span in text.getSpans(0, text.length, StyleSpan::class.java)) {
            val style = when (span.style) {
                Typeface.BOLD -> SpanStyle(fontWeight = FontWeight.Bold, color = GameColors.Gold)
                Typeface.ITALIC -> SpanStyle(fontStyle = FontStyle.Italic)
                Typeface.BOLD_ITALIC -> SpanStyle(fontWeight = FontWeight.Bold, fontStyle = FontStyle.Italic)
                else -> null
            } ?: continue
            addStyle(style, start + text.getSpanStart(span), start + text.getSpanEnd(span))
        }
    }
}

private fun withControlIcons(text: AnnotatedString): AnnotatedString = buildAnnotatedString {
    var from = 0
    text.forEachIndexed { i, c ->
        if (c in CONTROL_ICONS) {
            append(text.subSequence(from, i))
            appendInlineContent(c.toString(), c.toString())
            from = i + 1
        }
    }
    append(text.subSequence(from, text.length))
}

// ---- Display ----

@Composable
private fun DisplayScreen(a: LauncherActivity) {
    val preferences = remember { GamePreferences.get(a) }
    val orientations = arrayOf(GamePreferences.ORIENTATION_AUTO, GamePreferences.ORIENTATION_LANDSCAPE,
        GamePreferences.ORIENTATION_LANDSCAPE_REVERSE)
    /* What is saved, "auto" too -- an unknown value reads as auto, the
     * default, as GamePreferences.screenOrientation reads it. */
    var orientation by remember {
        mutableIntStateOf(GamePreferences.indexOf(orientations,
            preferences.getString(GamePreferences.ORIENTATION, GamePreferences.ORIENTATION_AUTO)).coerceAtLeast(0))
    }
    /* Normal (64 a second, the race's ticks) or Unlimited (the display's refresh). */
    val fpsCaps = intArrayOf(GamePreferences.FPS_NORMAL, GamePreferences.FPS_UNLIMITED)
    var fps by remember {
        mutableIntStateOf(fpsCaps.indexOf(GamePreferences.frameRate(preferences)).coerceAtLeast(0))
    }
    ScreenFrame(stringResource(R.string.display_settings), onBack = { a.go(LauncherActivity.Screen.Main) }) {
        TwoPanes(
            scrollNarrow = false,
            first = { modifier, _ ->
                Panel(modifier) {
                    Label(stringResource(R.string.orientation_label))
                    ChoiceList(
                        listOf(stringResource(R.string.orientation_auto), stringResource(R.string.orientation_landscape),
                            stringResource(R.string.orientation_landscape_reverse)),
                        orientation,
                    ) { index ->
                        orientation = index
                        /* Written the moment it is chosen, and the launcher
                         * turns to it at once; the game picks it up when it
                         * next starts. */
                        preferences.edit().putString(GamePreferences.ORIENTATION, orientations[index]).commit()
                        a.requestedOrientation = a.launcherOrientation()
                    }
                }
            },
            second = { modifier, _ ->
                Panel(modifier) {
                    Label(stringResource(R.string.fps_cap_label))
                    /* Normal draws a frame for each of the race's 64 ticks a
                     * second, as the game did; Unlimited one for every refresh
                     * of the display, the ones between two ticks drawn in
                     * between (the race itself is the same). */
                    ChoiceList(
                        listOf(stringResource(R.string.fps_normal), stringResource(R.string.fps_unlimited)),
                        fps,
                    ) { index ->
                        fps = index
                        preferences.edit().putInt(GamePreferences.FPS_CAP, fpsCaps[index]).apply()
                    }
                }
            },
        )
    }
}

// ---- Advanced ----

/** One build for players and for testing: debug mode off is a release in all
 *  but name -- nothing in the log, the game as a player has it.  On, the log
 *  is open and the switches below reach the game when it next starts
 *  (DebugOptions, NFS3Activity).  In English in every language: it is for
 *  the people testing the port. */
@Composable
private fun AdvancedScreen(a: LauncherActivity) {
    val preferences = remember { GamePreferences.get(a) }
    /* Bumped by Reset, so every switch below is read again. */
    var generation by remember { mutableIntStateOf(0) }
    val width = Modifier.widthIn(max = 720.dp).fillMaxWidth()
    ScreenFrame(stringResource(R.string.advanced_title), onBack = { a.go(LauncherActivity.Screen.Main) }) {
        UpdatesPanel(a, width)
        Panel(width) {
            BooleanSetting(preferences, GamePreferences.SHOW_FPS, false, stringResource(R.string.show_fps),
                stringResource(R.string.show_fps_note)) {}
        }
        Panel(width) {
            SwitchRow(stringResource(R.string.debug_mode), a.debugMode, { on ->
                preferences.edit().putBoolean(DebugOptions.ENABLED, on).apply()
                AppLog.setEnabled(on)
                a.debugMode = on
            }, stringResource(R.string.debug_mode_note))
        }
        if (a.debugMode) {
            key(generation) {
                Panel(width) {
                    Label(stringResource(R.string.debug_traces))
                    for (option in DebugOptions.TRACES)
                        BooleanSetting(preferences, option.preference(), option.byDefault,
                            option.description, option.name) {}
                }
            }
            MenuButton(stringResource(R.string.debug_reset), {
                DebugOptions.reset(preferences)
                generation++
            }, width)
        }
    }
}
