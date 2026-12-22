package dev.nfs3hp.port

import androidx.compose.animation.core.Animatable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.snapshotFlow
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.collectLatest
import androidx.compose.foundation.ScrollState
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import android.provider.Settings
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.RepeatMode
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.platform.LocalContext
import kotlin.math.PI
import kotlin.math.roundToInt
import kotlin.math.sin
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.interaction.InteractionSource
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsFocusedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.displayCutout
import androidx.compose.foundation.layout.navigationBars
import androidx.compose.foundation.layout.union
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.TextAutoSize
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LocalTextStyle
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusDirection
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.InputMode
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.key
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.LocalInputModeManager
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

/* The launcher in the colours of the game's own menus -- the royal blue of the
 * title and car screens, the indigo pills its buttons are, the gold of its
 * headings -- sampled from the game's screens and then calmed for a screen that
 * is read rather than raced past: the blue deeper and less loud, the pills
 * darker so their lettering stands out, the text near white. */
object GameColors {
    val Night = Color(0xFF06081A)
    val Deep = Color(0xFF0D1233)
    val Royal = Color(0xFF16205C)
    val Pill = Color(0xFF151B47)
    val PillEdge = Color(0xFF3A479C)
    val Gold = Color(0xFFE9CF4E)
    val GoldDim = Color(0xFFC8A040)
    /* The yellow of the game's own menu titles ("PLAYER CAR"), taken from a
     * screenshot: a shade lighter and paler than Gold. */
    val MenuYellow = Color(0xFFF0DE6E)
    val MenuBlue = Color(0xFFDCE6FF)
    val Silver = Color(0xFFEEF1F8)
    val Muted = Color(0xFF9FAACB)
    val PanelFill = Color(0xD910163F)
}

private val GameScheme = darkColorScheme(
    primary = GameColors.Gold,
    onPrimary = Color(0xFF1B1500),
    primaryContainer = Color(0xFF4A3F0C),
    onPrimaryContainer = Color(0xFFFFF0A8),
    secondary = GameColors.MenuBlue,
    onSecondary = Color(0xFF0A1440),
    secondaryContainer = GameColors.Pill,
    onSecondaryContainer = Color(0xFFD6DEFF),
    tertiary = GameColors.GoldDim,
    onTertiary = Color(0xFF1B1500),
    background = GameColors.Night,
    onBackground = GameColors.Silver,
    surface = Color(0xFF10163F),
    onSurface = GameColors.Silver,
    surfaceVariant = Color(0xFF1A2152),
    onSurfaceVariant = GameColors.Muted,
    surfaceContainerLowest = GameColors.Night,
    surfaceContainerLow = GameColors.Deep,
    surfaceContainer = Color(0xFF121A48),
    surfaceContainerHigh = Color(0xFF182052),
    surfaceContainerHighest = Color(0xFF1F285F),
    outline = GameColors.PillEdge,
    outlineVariant = Color(0xFF26306E),
)

/* The launcher is laid out for a landscape phone at least this tall.  A screen
 * shorter than that in dp -- a small phone, or a large "display size" setting
 * -- gets a proportionally smaller density rather than cut-off controls, and a
 * large system font is held to a scale the layouts still hold. */
/** What the launcher keeps clear of: the cutout and the navigation bar.  Not
 *  the status bar -- the launcher is full screen, and the first frame still
 *  reports the bar before it is gone, which moved every screen up a moment
 *  after it appeared. */
val LauncherInsets: WindowInsets
    @Composable get() = WindowInsets.displayCutout.union(WindowInsets.navigationBars)

private const val DESIGN_SHORT_SIDE_DP = 400f
private const val MAX_FONT_SCALE = 1.15f

@Composable
fun GameTheme(content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = GameScheme) {
        BoxWithConstraints(Modifier.fillMaxSize()) {
            val system = LocalDensity.current
            val shortSide = minOf(maxWidth.value, maxHeight.value)
            val scale = if (shortSide > 0f && shortSide < DESIGN_SHORT_SIDE_DP) shortSide / DESIGN_SHORT_SIDE_DP else 1f
            val density = Density(system.density * scale, minOf(system.fontScale, MAX_FONT_SCALE))
            CompositionLocalProvider(LocalDensity provides density) {
                Box(Modifier.fillMaxSize().movingBackground()) {
                    content()
                }
            }
        }
    }
}

/* The background: royal blue at the top to night at the bottom, the deep blue
 * between them slowly rising and falling -- from a quarter of the way down to
 * three quarters and back, once in about eight seconds.  Read in the draw
 * phase only, so it redraws the background and recomposes nothing.  With the
 * system's animations off it stands still at the middle; Android draws no
 * frames for it while the launcher is out of sight. */
@Composable
private fun Modifier.movingBackground(): Modifier {
    val context = LocalContext.current
    val moving = remember {
        Settings.Global.getFloat(context.contentResolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f) > 0f
    }
    if (!moving)
        return background(backgroundBrush(0.5f))
    val phase by rememberInfiniteTransition(label = "background").animateFloat(
        initialValue = 0f,
        targetValue = (2 * PI).toFloat(),
        animationSpec = infiniteRepeatable(tween(BACKGROUND_CYCLE_MS, easing = LinearEasing), RepeatMode.Restart),
        label = "phase",
    )
    return drawBehind { drawRect(backgroundBrush(0.5f + 0.25f * sin(phase))) }
}

private fun backgroundBrush(middle: Float): Brush = Brush.verticalGradient(
    0f to GameColors.Royal,
    middle to GameColors.Deep,
    1f to GameColors.Night,
)

/* One rise and fall of the deep blue. */
private const val BACKGROUND_CYCLE_MS = 7854

/** A list that scrolls shows where it is: a thin bar just right of it, in the
 *  frame's margin, its length the part of the list in view.  As in today's
 *  apps it is there for the first seconds after the screen opens and while the
 *  list is being moved, and fades a moment after it stops.  Put before the
 *  verticalScroll of the same state, so it is drawn in the list's window and
 *  outside its clip; read in the draw phase only, so the fading recomposes
 *  nothing.  Nothing is drawn while everything fits. */
@Composable
fun Modifier.scrollBar(state: ScrollState): Modifier {
    val shown = remember { Animatable(1f) }
    LaunchedEffect(state) {
        var opening = true
        snapshotFlow { state.isScrollInProgress }.collectLatest { moving ->
            if (moving) {
                opening = false
                shown.animateTo(1f, tween(SCROLL_BAR_IN_MS))
            } else {
                delay(if (opening) SCROLL_BAR_FIRST_MS else SCROLL_BAR_LINGER_MS)
                opening = false
                shown.animateTo(0f, tween(SCROLL_BAR_OUT_MS))
            }
        }
    }
    return drawWithContent {
        drawContent()
        val alpha = shown.value
        val hidden = state.maxValue.toFloat()
        if (alpha <= 0f || hidden <= 0f || hidden == Float.POSITIVE_INFINITY) return@drawWithContent
        val width = 4.dp.toPx()
        val track = size.height
        val length = (track * track / (track + hidden)).coerceAtLeast(32.dp.toPx()).coerceAtMost(track)
        val top = (track - length) * (state.value / hidden)
        val x = size.width + 6.dp.toPx()
        drawRoundRect(GameColors.PillEdge.copy(alpha = 0.35f * alpha), Offset(x, 0f), Size(width, track), CornerRadius(width / 2))
        drawRoundRect(GameColors.MenuBlue.copy(alpha = 0.75f * alpha), Offset(x, top), Size(width, length), CornerRadius(width / 2))
    }
}

/* How long the scroll bar stays as a screen opens and after the list stops,
 * and how fast it comes and goes. */
private const val SCROLL_BAR_FIRST_MS = 3000L
private const val SCROLL_BAR_LINGER_MS = 1000L
private const val SCROLL_BAR_IN_MS = 150
private const val SCROLL_BAR_OUT_MS = 400

/** The frame every screen but the first sits in: back, a gold title in heavy
 *  capitals set a little close, as the game letters its screens, an optional
 *  action on the right, then the screen's own content, which scrolls when it
 *  has to. */
@Composable
fun ScreenFrame(
    title: String,
    onBack: () -> Unit,
    backEnabled: Boolean = true,
    action: (@Composable RowScope.() -> Unit)? = null,
    scroll: Boolean = true,
    content: @Composable ColumnScope.() -> Unit,
) {
    Column(
        Modifier
            .fillMaxSize()
            .windowInsetsPadding(LauncherInsets)
            .padding(horizontal = 20.dp, vertical = 12.dp)
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            IconButton(onClick = onBack, modifier = Modifier.focusRim(0.dp, corner = ROUND), enabled = backEnabled) {
                Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = stringResource(R.string.back_to_launcher),
                    tint = GameColors.MenuBlue)
            }
            Text(
                title.uppercase(),
                modifier = Modifier.weight(1f).padding(start = 4.dp),
                style = MaterialTheme.typography.headlineSmall,
                color = GameColors.Gold,
                fontWeight = FontWeight.Black,
                letterSpacing = (-0.5).sp,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            if (action != null) action()
        }
        Spacer(Modifier.size(8.dp))
        val body = Modifier.fillMaxWidth().weight(1f)
        val scrolled = rememberScrollState()
        Column(
            if (scroll) body.scrollBar(scrolled).verticalScroll(scrolled) else body,
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            content()
        }
    }
}

private val PillShape = RoundedCornerShape(50)

/* What a gamepad or a keyboard has chosen wears a rim: bright, and on gold a
 * dark one a little inside the edge.  Never with touch, where a button takes
 * no focus; a slider does, so focusRim asks for itself. */
private val FOCUS_RIM = 3.dp
val ROUND = 100.dp

/** The border of a button: `resting`, or the bright rim while it is chosen. */
@Composable
fun focusBorder(source: InteractionSource, resting: BorderStroke): BorderStroke {
    val focused by source.collectIsFocusedAsState()
    return if (focused) BorderStroke(FOCUS_RIM, GameColors.Silver) else resting
}

/** The rim for all that has no border of its own, drawn over it, `x` and `y`
 *  inside its edges: it takes no room.  A row's text begins at its edge, so
 *  there the rim lies a little outside.  Put before what takes the focus. */
@Composable
fun Modifier.focusRim(x: Dp = (-6).dp, y: Dp = 0.dp, corner: Dp = 12.dp, color: Color = GameColors.Silver): Modifier {
    var focused by remember { mutableStateOf(false) }
    val input = LocalInputModeManager.current
    return onFocusChanged { focused = it.hasFocus }.drawWithContent {
        drawContent()
        if (!focused || input.inputMode == InputMode.Touch) return@drawWithContent
        val line = FOCUS_RIM.toPx()
        val at = Offset(x.toPx() + line / 2, y.toPx() + line / 2)
        val rim = Size(size.width - 2 * at.x, size.height - 2 * at.y)
        drawRoundRect(color, at, rim, CornerRadius(minOf(corner.toPx(), rim.minDimension / 2)), Stroke(line))
    }
}

/** A label's size on a button that may be short of room for it: as it was, or as
 *  much smaller as makes it fit. */
@Composable
fun shrinkToFit(): TextAutoSize =
    TextAutoSize.StepBased(minFontSize = 10.sp, maxFontSize = LocalTextStyle.current.fontSize)

/** A button as the game's menus draw theirs: an indigo pill with a lighter
 *  rim and pale blue lettering.  `shrink`: a label too long for it is set smaller, not cut. */
@Composable
fun MenuButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    height: Dp = 52.dp,
    shrink: Boolean = false,
) {
    val source = remember { MutableInteractionSource() }
    FilledTonalButton(
        onClick = onClick,
        enabled = enabled,
        modifier = modifier.heightIn(min = height),
        shape = PillShape,
        border = focusBorder(source, BorderStroke(1.dp, if (enabled) GameColors.PillEdge else GameColors.PillEdge.copy(alpha = 0.3f))),
        colors = ButtonDefaults.filledTonalButtonColors(
            containerColor = GameColors.Pill,
            contentColor = GameColors.MenuBlue,
        ),
        interactionSource = source,
    ) {
        Text(text, autoSize = if (shrink) shrinkToFit() else null, fontWeight = FontWeight.SemiBold, maxLines = 1,
            overflow = TextOverflow.Ellipsis)
    }
}

/** The one gold button: Play, and whatever a screen is mainly for. */
@Composable
fun GoldButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    height: Dp = 56.dp,
) {
    Button(
        onClick = onClick,
        enabled = enabled,
        modifier = modifier.heightIn(min = height).focusRim(3.dp, 3.dp, color = GameColors.Night),
        shape = RoundedCornerShape(16.dp),
        colors = ButtonDefaults.buttonColors(containerColor = GameColors.MenuYellow),
    ) {
        Text(
            text.uppercase(),
            fontWeight = FontWeight.Black,
            fontSize = 20.sp,
            letterSpacing = 1.sp,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
    }
}

/** A quieter button beside a pill: a rim and nothing inside. */
@Composable
fun QuietButton(text: String, onClick: () -> Unit, modifier: Modifier = Modifier, enabled: Boolean = true) {
    val source = remember { MutableInteractionSource() }
    OutlinedButton(
        onClick = onClick,
        enabled = enabled,
        modifier = modifier.heightIn(min = 48.dp),
        shape = PillShape,
        border = focusBorder(source, BorderStroke(1.dp, GameColors.PillEdge)),
        interactionSource = source,
    ) {
        Text(text, color = GameColors.MenuBlue, maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}

/** A panel on the blue, as the game frames its lists. */
@Composable
fun Panel(modifier: Modifier = Modifier, content: @Composable ColumnScope.() -> Unit) {
    Card(
        modifier = modifier.fillMaxWidth(),
        shape = RoundedCornerShape(20.dp),
        colors = CardDefaults.cardColors(containerColor = GameColors.PanelFill),
        border = BorderStroke(1.dp, GameColors.PillEdge.copy(alpha = 0.5f)),
    ) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(10.dp), content = content)
    }
}

@Composable
fun Hint(text: String, modifier: Modifier = Modifier, color: Color = GameColors.Muted) {
    Text(text, modifier = modifier, style = MaterialTheme.typography.bodyMedium, color = color)
}

@Composable
fun Label(text: String, modifier: Modifier = Modifier) {
    Text(text, modifier = modifier, style = MaterialTheme.typography.titleMedium, color = GameColors.Silver)
}

/** A setting that is on or off: the whole row is the switch. */
@Composable
fun SwitchRow(text: String, checked: Boolean, onChange: (Boolean) -> Unit, note: String? = null, enabled: Boolean = true) {
    Column {
        Row(
            Modifier
                .fillMaxWidth()
                .focusRim()
                .alpha(if (enabled) 1f else 0.45f)
                .toggleable(value = checked, enabled = enabled, role = Role.Switch, onValueChange = onChange)
                .padding(vertical = 4.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(text, Modifier.weight(1f), style = MaterialTheme.typography.bodyLarge, color = GameColors.Silver)
            Switch(
                checked = checked,
                onCheckedChange = null,
                colors = SwitchDefaults.colors(
                    checkedThumbColor = GameColors.Night,
                    checkedTrackColor = GameColors.Gold,
                    uncheckedTrackColor = GameColors.Deep,
                    uncheckedBorderColor = GameColors.PillEdge,
                    uncheckedThumbColor = GameColors.MenuBlue,
                ),
            )
        }
        if (note != null) Hint(note)
    }
}

/** A number chosen on a slider, written as it moves; the value in gold. */
@Composable
fun SliderRow(
    text: String,
    value: Int,
    range: IntRange,
    format: (Int) -> String,
    onChange: (Int) -> Unit,
) {
    val focus = LocalFocusManager.current
    val shown = format(value)
    Column(Modifier.focusRim()) {
        // Read out with the slider itself.
        Row(Modifier.clearAndSetSemantics {}, verticalAlignment = Alignment.CenterVertically) {
            Text(text, Modifier.weight(1f), style = MaterialTheme.typography.bodyLarge, color = GameColors.Silver)
            Text(shown, color = GameColors.Gold, fontWeight = FontWeight.Bold)
        }
        Slider(
            value = value.toFloat(),
            onValueChange = { onChange(it.roundToInt().coerceIn(range)) },
            modifier = Modifier
                .semantics {
                    contentDescription = text
                    if (shown.isNotEmpty()) stateDescription = shown
                }
                /* A press of a key is one step: the slider's own is a hundredth
                 * of the range, less than one.  Up and down go to the next
                 * control, where the slider would keep them for itself. */
                .onPreviewKeyEvent { event ->
                    val down = event.type == KeyEventType.KeyDown
                    when (event.key) {
                        Key.DirectionLeft -> if (down) onChange((value - 1).coerceIn(range))
                        Key.DirectionRight -> if (down) onChange((value + 1).coerceIn(range))
                        Key.DirectionUp -> if (down) focus.moveFocus(FocusDirection.Up)
                        Key.DirectionDown -> if (down) focus.moveFocus(FocusDirection.Down)
                        else -> return@onPreviewKeyEvent false
                    }
                    true
                },
            valueRange = range.first.toFloat()..range.last.toFloat(),
            steps = 0,
            colors = SliderDefaults.colors(
                thumbColor = GameColors.Gold,
                activeTrackColor = GameColors.Gold,
                inactiveTrackColor = GameColors.Pill,
            ),
        )
    }
}

/** One of a few choices, each a row with its round mark. */
@Composable
fun ChoiceList(options: List<String>, selected: Int, onSelect: (Int) -> Unit) {
    Column {
        options.forEachIndexed { index, option ->
            Row(
                Modifier
                    .fillMaxWidth()
                    .focusRim()
                    .selectable(selected = index == selected, role = Role.RadioButton, onClick = { onSelect(index) })
                    .padding(vertical = 2.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                RadioButton(selected = index == selected, onClick = null)
                Spacer(Modifier.width(8.dp))
                Text(option, style = MaterialTheme.typography.bodyLarge, color = GameColors.Silver)
            }
        }
    }
}

/** One of two or three choices side by side, a pill each: the chosen one
 *  filled in gold, the others drawn as the menus draw a button. */
@Composable
fun SegmentedChoice(options: List<String>, selected: Int, onSelect: (Int) -> Unit, modifier: Modifier = Modifier) {
    Row(modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        options.forEachIndexed { index, option ->
            val chosen = index == selected
            val rim = if (chosen) 3.dp else 0.dp
            Box(
                Modifier
                    .weight(1f)
                    .heightIn(min = 44.dp)
                    .focusRim(rim, rim, ROUND, if (chosen) GameColors.Night else GameColors.Silver)
                    .clip(PillShape)
                    .background(if (chosen) GameColors.Gold else GameColors.Pill)
                    .border(1.dp, if (chosen) GameColors.Gold else GameColors.PillEdge, PillShape)
                    .selectable(selected = chosen, role = Role.RadioButton, onClick = { onSelect(index) })
                    .padding(horizontal = 10.dp, vertical = 8.dp),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    option,
                    color = if (chosen) GameColors.Night else GameColors.MenuBlue,
                    fontWeight = if (chosen) FontWeight.Bold else FontWeight.SemiBold,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
    }
}

/** One of many choices, behind a pill that opens the list.  `label` names the
 *  choice to a screen reader; the same text shown beside the pill is kept from
 *  it, or it would be read twice. */
@Composable
fun DropdownPill(label: String, options: List<String>, selected: Int, onSelect: (Int) -> Unit, modifier: Modifier = Modifier) {
    var open by remember { mutableStateOf(false) }
    val chosen = options.getOrElse(selected) { "" }
    Box(modifier) {
        MenuButton(
            text = "$chosen  ▾",
            onClick = { open = true },
            modifier = Modifier.fillMaxWidth().semantics {
                contentDescription = label
                stateDescription = chosen
            },
            height = 44.dp,
        )
        DropdownMenu(expanded = open, onDismissRequest = { open = false }) {
            options.forEachIndexed { index, option ->
                DropdownMenuItem(
                    text = { Text(option, color = if (index == selected) GameColors.Gold else GameColors.Silver) },
                    onClick = {
                        open = false
                        onSelect(index)
                    },
                )
            }
        }
    }
}
