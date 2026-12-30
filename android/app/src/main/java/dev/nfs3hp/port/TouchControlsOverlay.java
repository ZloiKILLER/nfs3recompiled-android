package dev.nfs3hp.port;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.*;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.DisplayCutout;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import org.libsdl.app.SDLActivity;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Map;

/** Digital controls: movement changes held keys; touches starting outside controls pass to SDL. */
public final class TouchControlsOverlay extends ViewGroup {
    /* What the short presses of tap controls are released under, so releasing
     * everything drops those and nothing else.  It used to drop every pending
     * callback, the idle timer too, and a layout rebuilt for new window insets
     * right after the game started left the controls on screen for good. */
    private static final Object PULSES = new Object();
    private final SharedPreferences preferences;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final ArrayList<Control> controls = new ArrayList<>();
    private final Map<Integer,Contact> contacts = new HashMap<>();
    private final TouchKeyState keys;
    private final boolean preview;
    private final Runnable dim = this::fadeIdle;
    private float scale=1;
    private float referenceWidth,referenceHeight;
    /* The area controls are laid out in, in layout units, and where it starts
     * inside the view, in pixels: the whole view in the game, the real screen
     * fitted and centred in a preview (rebuild). */
    private float areaW=1,areaH=1,originX,originY;
    private boolean menuMode;
    private int screenFingers;
    private final java.util.HashSet<Integer> pointers=new java.util.HashSet<>();
    private boolean editing;
    /* Hidden by a press on a gamepad, until the screen is touched again. */
    private boolean gamepadHidden;
    private Control selected;
    private float dragX,dragY;
    private int editorPointer=-1;
    private java.util.function.Consumer<String> selectionChanged;
    private static final class Control {
        final String action,label; final RectF box; final boolean pulse;
        final RectF hitBox=new RectF(); float visualSize=1,layoutSize;
        float baseWidth,baseHeight;
        Face face; boolean lit; // drawn as held
        Control(String a,String l,RectF b,boolean p,float s) { action=a;label=l;box=b;pulse=p;layoutSize=s;baseWidth=b.width();baseHeight=b.height(); }
    }
    /* One control as it is drawn, in a view of its own no larger than itself.  Android draws again the whole of a view
     * that changes: one control lighting up was the whole window drawn again, on the GPU the game draws with.  And of
     * the window it lays over the game's picture only the box round the views that draw: the keyboard's small button in
     * the menus, nothing once the controls are faded out, though nearly all of it in a race. */
    private final class Face extends View {
        private final Control control;
        Face(Context context,Control c) { super(context);control=c; }
        /* Its outline's outer half and the smoothed edge lie outside the control's box. */
        void place() {
            float x=paddingX(),y=paddingY();
            RectF b=control.box;
            layout((int)Math.floor(x+(b.left-2)*scale)-1,(int)Math.floor(y+(b.top-2)*scale)-1,
                (int)Math.ceil(x+(b.right+2)*scale)+1,(int)Math.ceil(y+(b.bottom+2)*scale)+1);
        }
        @Override protected void onDraw(Canvas canvas) {
            canvas.translate(paddingX()-getLeft(),paddingY()-getTop());canvas.scale(scale,scale);
            drawControl(canvas,control);
        }
    }
    private static final class Contact {
        Control control; final ArrayList<Integer> held=new ArrayList<>(); boolean inside=true;
        Contact(Control c) { control=c; }
    }
    TouchControlsOverlay(Context c) { this(c,false); }
    TouchControlsOverlay(Context c,boolean preview) {
        this(c,preview,null);
    }
    TouchControlsOverlay(Context c,boolean preview,TouchKeyState.Sink output) {
        super(c);this.preview=preview;preferences=GamePreferences.get(c);
        menuMode=!preview; // The game starts in its menus; preview opens on the racing layout.
        keys=new TouchKeyState(output!=null?output:(key,down)->{
            if(preview) return;
            if(key<0) NFS3Activity.nativeTouchControl(-1-key,down);
            else if(down) SDLActivity.onNativeKeyDown(key);
            else SDLActivity.onNativeKeyUp(key);
        });
        // The game's has nothing of its own to draw; a preview has the screen's area.
        setWillNotDraw(!preview);setClipToPadding(false);
        setFocusable(false);setContentDescription(c.getString(R.string.touch_preview_description));
        setOnApplyWindowInsetsListener((v,insets)->{
            if(!preview) {
                Rect safe=safeInsets(insets);
                // The insets come again with nothing changed too, and a rebuild lets go of every control held.
                if(safe.left!=getPaddingLeft()||safe.top!=getPaddingTop()
                    ||safe.right!=getPaddingRight()||safe.bottom!=getPaddingBottom()) {
                    setPadding(safe.left,safe.top,safe.right,safe.bottom);rebuild();
                }
            }
            return insets;
        });
    }
    /* What the controls keep clear of: the system's bars where they show, and the camera's cutout unless the
     * player let the controls go to the edge beside it. */
    private Rect safeInsets(WindowInsets insets) {
        boolean cutout=preferences.getBoolean(GamePreferences.TOUCH_NOTCH_SAFE,true);
        if(Build.VERSION.SDK_INT>=30) return AndroidWindowCompat.safeInsets(insets,cutout);
        // Before Android 11 the insets keep the place of a bar that is hidden, and never have the cutout in them.
        Rect safe=barsHidden()?new Rect():AndroidWindowCompat.safeInsets(insets);
        DisplayCutout camera=cutout&&Build.VERSION.SDK_INT>=28?insets.getDisplayCutout():null;
        if(camera!=null)
            safe.set(Math.max(safe.left,camera.getSafeInsetLeft()),Math.max(safe.top,camera.getSafeInsetTop()),
                Math.max(safe.right,camera.getSafeInsetRight()),Math.max(safe.bottom,camera.getSafeInsetBottom()));
        return safe;
    }
    /* Before Android 11: whether the system's bars are off this window.  The flag is what SDL asks for; beside
     * another app and on a desktop (DeX) the bars stay all the same. */
    private boolean barsHidden() {
        Context c=getContext();
        return (getWindowSystemUiVisibility()&SYSTEM_UI_FLAG_HIDE_NAVIGATION)!=0&&!DesktopMode.active(c)
            &&!(c instanceof android.app.Activity&&((android.app.Activity)c).isInMultiWindowMode());
    }
    // The first insets can come before SDL has the bars hidden (barsHidden).
    @Override public void onWindowSystemUiVisibilityChanged(int visible) {
        super.onWindowSystemUiVisibilityChanged(visible);
        if(!preview&&Build.VERSION.SDK_INT<30) requestApplyInsets();
    }
    void refreshSettings() {
        if(!preview) requestApplyInsets(); // TOUCH_NOTCH_SAFE
        rebuild();resumeIdleTimer();
    }
    void setPreviewReference(float w,float h) { referenceWidth=w;referenceHeight=h;rebuild(); }
    void onScreenTouch(MotionEvent e) {
        int action=e.getActionMasked();
        screenFingers=(action==MotionEvent.ACTION_UP||action==MotionEvent.ACTION_CANCEL)?0:
            e.getPointerCount()-(action==MotionEvent.ACTION_POINTER_UP?1:0);
        if(screenFingers>0)reveal();else scheduleHide();
    }
    /* Which layout is up.  The game answers it -- a race is on or it is not
     * (nfs3hp_main.cpp) -- so there is no button for it to be wrong about. */
    void setMenuMode(boolean menu) { if(menuMode==menu)return;menuMode=menu;rebuild(); }
    /* Race buttons player one's car has no use for stay off the screen: the
     * gears with an automatic gearbox, the spike strip unless it is a police
     * car -- the game answers that too.  The rest keep their places, and a
     * preview shows every control, so each can still be placed. */
    private boolean showGears=true,showSpikes=true;
    void setRaceControls(boolean gears,boolean spikes) {
        if(showGears==gears&&showSpikes==spikes)return;
        showGears=gears;showSpikes=spikes;excludeBackGesture();showFaces();
    }
    private boolean shown(Control c) {
        if(preview)return true;
        switch(c.action) {
        case "gear_up": case "gear_down": return showGears;
        case "spike_strip": return showSpikes;
        default: return true;
        }
    }
    boolean isMenuMode() { return menuMode; }
    void setEditing(boolean value,java.util.function.Consumer<String> listener) {
        editing=value;selectionChanged=listener;selected=null;releaseAll();
        if(editing)keepLegacyPositions();
        redraw();
    }
    String selectedAction() { return selected==null?null:selected.action; }
    String selectedLabel() { return selected==null?getContext().getString(R.string.editor_select_control):selected.label; }
    int selectedVisualSize() { return selected==null?100:Math.round(selected.visualSize*100); }
    private String layoutPrefix() {
        return "touch_position_"+(menuMode?"menu_":"race_");
    }
    void resetLayout() {
        SharedPreferences.Editor edit=preferences.edit();
        for(String k:preferences.getAll().keySet()) if(k.startsWith(layoutPrefix())) edit.remove(k);
        edit.apply();selected=null;rebuild();if(selectionChanged!=null)selectionChanged.accept(getContext().getString(R.string.editor_select_control));
    }
    /** How big the control being edited is, as a percentage of its default.
     *  The button, its glyph and what it answers to all change at once: a
     *  control is touched exactly where it is drawn, so the preview shows what
     *  the game will do.  The size a control was given used to be one setting
     *  and the area it answered to another, and a button made bigger kept
     *  answering to the smaller square it started as. */
    void resizeSelected(int percent) {
        if(selected==null)return;
        selected.visualSize=percent/100f;
        float x=selected.box.centerX(),y=selected.box.centerY();
        float w=selected.baseWidth*selected.visualSize,h=selected.baseHeight*selected.visualSize;
        selected.box.set(x-w/2,y-h/2,x+w/2,y+h/2);
        constrain(selected);savePosition(selected);selected.face.place();selected.face.invalidate();
    }
    private float areaWidth() { return areaW; }
    private float areaHeight() { return areaH; }
    private void constrain(Control c) {
        float w=Math.min(c.box.width(),areaWidth()),h=Math.min(c.box.height(),areaHeight());
        float x=Math.max(w/2,Math.min(areaWidth()-w/2,c.box.centerX()));
        float y=Math.max(h/2,Math.min(areaHeight()-h/2,c.box.centerY()));
        c.box.set(x-w/2,y-h/2,x+w/2,y+h/2);
        // What a control covers is what it answers to, less whatever falls off the screen.
        c.hitBox.set(Math.max(0,x-w/2),Math.max(0,y-h/2),Math.min(areaWidth(),x+w/2),Math.min(areaHeight(),y+h/2));
    }
    /* Where a control was put is kept as the distance of its centre from the
     * nearer side edge and from the nearer of top and bottom, in layout units,
     * so the controls along an edge keep their spacing on an area of another
     * size.  It used to be kept as a fraction of the area, and the area a
     * preview showed was not quite the game's: two controls side by side in
     * the editor came closer in the game, and overlapped.  A fraction saved
     * before is still read, and replaced as soon as the editor shows it. */
    private void savePosition(Control c) {
        String k=layoutPrefix()+c.action;
        float x=c.box.centerX(),y=c.box.centerY();
        boolean right=x>areaWidth()/2,bottom=y>areaHeight()/2;
        preferences.edit().remove(k+"_x").remove(k+"_y")
            .putFloat(k+"_dx",right?areaWidth()-x:x).putBoolean(k+"_from_right",right)
            .putFloat(k+"_dy",bottom?areaHeight()-y:y).putBoolean(k+"_from_bottom",bottom)
            // _hit was a touch zone of its own, before a control answered to what it covers.
            .remove(k+"_hit").putFloat(k+"_size",c.visualSize).apply();
    }
    private float savedX(String k,float fallback) {
        if(preferences.contains(k+"_dx")) {
            float distance=preferences.getFloat(k+"_dx",0);
            return preferences.getBoolean(k+"_from_right",false)?areaWidth()-distance:distance;
        }
        return preferences.contains(k+"_x")?preferences.getFloat(k+"_x",0)*areaWidth():fallback;
    }
    private float savedY(String k,float fallback) {
        if(preferences.contains(k+"_dy")) {
            float distance=preferences.getFloat(k+"_dy",0);
            return preferences.getBoolean(k+"_from_bottom",false)?areaHeight()-distance:distance;
        }
        return preferences.contains(k+"_y")?preferences.getFloat(k+"_y",0)*areaHeight():fallback;
    }
    /* One layout unit, in pixels, on an area that many pixels across: a dp,
     * unless 640 x 340 units would then not fit. */
    static float layoutScale(float density,float width,float height) {
        return Math.min(density,Math.min(width/640f,height/340f));
    }
    /* Positions saved as fractions of the area, as layouts were kept before,
     * made distances from the edges once, as the launcher starts and before
     * the game reads them.  The area they were fractions of is the one the
     * layout editor and every preview showed until then -- the launcher's own
     * window (TouchPreviewFrame.windowArea) -- so the game puts each control
     * where the editor showed it, instead of where that fraction of its own,
     * other area falls. */
    static void anchorLegacyPositions(android.app.Activity activity) {
        float[] window=TouchPreviewFrame.windowArea(activity);
        if(window[0]<=0||window[1]<=0) return;
        float unit=layoutScale(activity.getResources().getDisplayMetrics().density,window[0],window[1]);
        anchorLegacyPositions(GamePreferences.get(activity),window[0]/unit,window[1]/unit);
    }
    static void anchorLegacyPositions(SharedPreferences preferences,float areaWidth,float areaHeight) {
        SharedPreferences.Editor edit=null;
        for(Map.Entry<String,?> entry:preferences.getAll().entrySet()) {
            String key=entry.getKey();
            if(!key.startsWith("touch_position_")||!key.endsWith("_x")||!(entry.getValue() instanceof Float)) continue;
            String k=key.substring(0,key.length()-2);
            if(edit==null) edit=preferences.edit();
            edit.remove(k+"_x").remove(k+"_y");
            if(preferences.contains(k+"_dx")) continue;
            float x=(Float)entry.getValue()*areaWidth,y=preferences.getFloat(k+"_y",.5f)*areaHeight;
            boolean right=x>areaWidth/2,bottom=y>areaHeight/2;
            edit.putFloat(k+"_dx",right?areaWidth-x:x).putBoolean(k+"_from_right",right)
                .putFloat(k+"_dy",bottom?areaHeight-y:y).putBoolean(k+"_from_bottom",bottom);
        }
        if(edit!=null) edit.apply();
    }
    /* The editor saves what it shows: a control still placed by a fraction is
     * saved the new way, where it stands on the screen, once the editor is up. */
    private void keepLegacyPositions() {
        for(Control c:controls) {
            String k=layoutPrefix()+c.action;
            if(preferences.contains(k+"_x")&&!preferences.contains(k+"_dx")) savePosition(c);
        }
    }
    /* The game's own area, in pixels, for the previews to lay the controls out
     * in (TouchPreviewFrame): the launcher's window is not the game's -- it
     * keeps the navigation bar, the game hides it and draws beside the cutout.
     * Not from a desktop window (DeX): its shape is whatever the player dragged
     * it to, and the phone's previews would lay controls out in it. */
    private void rememberGameArea(float width,float height) {
        if(DesktopMode.active(getContext())) return;
        int w=Math.round(width),h=Math.round(height);
        if(preferences.getInt(GamePreferences.TOUCH_GAME_WIDTH,0)!=w||preferences.getInt(GamePreferences.TOUCH_GAME_HEIGHT,0)!=h)
            preferences.edit().putInt(GamePreferences.TOUCH_GAME_WIDTH,w).putInt(GamePreferences.TOUCH_GAME_HEIGHT,h).apply();
    }
    @Override protected void onSizeChanged(int w,int h,int ow,int oh) { rebuild(); }
    @Override protected void onLayout(boolean changed,int l,int t,int r,int b) { for(Control c:controls) c.face.place(); }
    // The controls take the finger here, one that slides off its button included.
    @Override public boolean onInterceptTouchEvent(MotionEvent e) { return true; }
    private void rebuild() {
        String selection=selectedAction();releaseAll();controls.clear();removeAllViews();selected=null;
        float width=getWidth()-getPaddingLeft()-getPaddingRight(),height=getHeight()-getPaddingTop()-getPaddingBottom();
        if(width<=0||height<=0) return;
        if(!preview) rememberGameArea(width,height);
        scale=layoutScale(getResources().getDisplayMetrics().density,width,height);
        float pixelScale=1;
        areaW=width/scale;areaH=height/scale;originX=originY=0;
        if(preview&&referenceWidth>0&&referenceHeight>0){
            /* The real screen, fitted into the card and centred.  The layout
             * editor and the settings preview used to lay controls out across
             * their whole card instead, and two cards of different shapes put
             * the same control in two different places -- neither of them the
             * place the game puts it. */
            pixelScale=Math.min(width/referenceWidth,height/referenceHeight);
            float base=layoutScale(getResources().getDisplayMetrics().density,referenceWidth,referenceHeight);
            scale=base*pixelScale;
            areaW=referenceWidth/base;areaH=referenceHeight/base;
            originX=(width-areaW*scale)/2;originY=(height-areaH*scale)/2;
        }
        // Where everything goes by default, on the editor's grid: TouchLayout.
        float size=Math.min(preferences.getInt(GamePreferences.TOUCH_SIZE,100)/100f,1.15f);
        boolean mirrored=GamePreferences.TOUCH_LAYOUT_MIRRORED.equals(preferences.getString(GamePreferences.TOUCH_LAYOUT,"standard"));
        for(TouchLayout.Box b:TouchLayout.defaults(areaWidth(),areaHeight(),preferences.getInt(GamePreferences.TOUCH_EDGE,0),
                size,pixelScale/scale,menuMode,mirrored))
            controls.add(new Control(b.action,getContext().getString(label(b.action)),
                new RectF(b.left(),b.top(),b.right(),b.bottom()),pulse(b.action),size));
        for(Control c:controls) {
            /* The menu's keyboard stays where the layout puts it: the editor
             * arranges only the racing layout, so a menu position saved by 0.74
             * could not be dragged back. */
            if(menuMode) { constrain(c);continue; }
            String k=layoutPrefix()+c.action;
            float x=savedX(k,c.box.centerX()),y=savedY(k,c.box.centerY());
            c.visualSize=preferences.getFloat(k+"_size",1);
            float cw=c.baseWidth*c.visualSize,ch=c.baseHeight*c.visualSize;
            c.box.set(x-cw/2,y-ch/2,x+cw/2,y+ch/2);constrain(c);
            if(c.action.equals(selection))selected=c;
        }
        for(Control c:controls) { c.face=new Face(getContext(),c);c.face.place();addView(c.face); }
        showFaces();
        if(editing)keepLegacyPositions();
        AppLog.i("TouchOverlay",(preview?"preview":"game")+" area "+Math.round(width)+"x"+Math.round(height)
            +" px, "+Math.round(areaW)+"x"+Math.round(areaH)+" units, "+(menuMode?"menu":"race"));
        excludeBackGesture();
        invalidate();
        // A rebuilt layout starts the idle countdown over rather than losing it.
        scheduleHide();
    }
    /* A finger that slides inwards from a side edge is Android's Back gesture, which here is Esc and pauses the
     * race, and the steering buttons and the left column stand at the edge.  So the gesture does not start on a
     * race control that begins within BACK_GESTURE_EDGE layout units of one; beside them it does, and everywhere
     * in the menus and while a gamepad has the controls put away. */
    private static final float BACK_GESTURE_EDGE=40;
    private void excludeBackGesture() {
        if(preview||Build.VERSION.SDK_INT<29) return;
        ArrayList<Rect> taken=new ArrayList<>();
        if(!menuMode&&!gamepadHidden) for(Control c:controls) {
            if(!shown(c)||(c.hitBox.left>=BACK_GESTURE_EDGE&&c.hitBox.right<=areaWidth()-BACK_GESTURE_EDGE)) continue;
            float x=paddingX(),y=paddingY();
            Rect pixels=new Rect();
            new RectF(x+c.hitBox.left*scale,y+c.hitBox.top*scale,x+c.hitBox.right*scale,y+c.hitBox.bottom*scale)
                .roundOut(pixels);
            taken.add(pixels);
        }
        setSystemGestureExclusionRects(taken);
    }
    private int label(String action) {
        switch(action) {
        case "steer_left": return R.string.control_left;
        case "steer_right": return R.string.control_right;
        case "back": return R.string.control_back;
        case "brake": return R.string.control_brake;
        case "accelerate": return R.string.control_gas;
        case "handbrake": return R.string.control_handbrake;
        case "look_behind": return R.string.control_look_back;
        case "camera": return R.string.control_camera;
        case "horn": return R.string.control_horn;
        case "spike_strip": return R.string.control_spikes;
        case "gear_down": return R.string.control_gear_down;
        case "gear_up": return R.string.control_gear_up;
        case "pause": return R.string.control_pause;
        case "keyboard": return R.string.control_keyboard;
        case "headlights": return R.string.control_lights;
        default: return R.string.control_recover;
        }
    }
    /* Held for as long as a finger stays on them; the rest press briefly on touch. */
    private static boolean pulse(String action) {
        switch(action) {
        case "steer_left": case "steer_right": case "brake": case "accelerate":
        case "handbrake": case "look_behind": case "horn": return false;
        default: return true;
        }
    }
    private float paddingX() { return getPaddingLeft()+originX; }
    private float paddingY() { return getPaddingTop()+originY; }
    /* The controls the player has a use for, unless all are faded out. */
    private void showFaces() { for(Control c:controls) c.face.setVisibility(shown(c)&&!faded?VISIBLE:GONE); }
    private void redraw() { invalidate();for(Control c:controls) c.face.invalidate(); }
    /* The controls that light up or go out, drawn again. */
    private void light() {
        for(Control c:controls) {
            boolean down=false;
            for(Contact contact:contacts.values()) if(contact.control==c&&contact.inside) down=true;
            if(c.lit!=down) { c.lit=down;c.face.invalidate(); }
        }
    }
    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);canvas.save();canvas.translate(paddingX(),paddingY());canvas.scale(scale,scale);
        if(preview) {
            // Darker around the screen area, so the card shows where the game's edges are.
            canvas.drawColor(0xff06080c);
            paint.setStyle(Paint.Style.FILL);paint.setColor(0xff0c1017);canvas.drawRect(0,0,areaWidth(),areaHeight(),paint);
            if(editing) {
                drawGrid(canvas);
                text(canvas,getContext().getString(R.string.editor_drag_title),areaWidth()/2,94,24,0xffaab5c6);
                text(canvas,getContext().getString(R.string.editor_resize_hint),areaWidth()/2,124,20,0xff8491a4);
            } else text(canvas,getContext().getString(R.string.touch_preview_hint),areaWidth()/2,118,24,0xff8491a4);
        }
        canvas.restore();
    }
    private void drawControl(Canvas canvas,Control c) {
        int opacity=preferences.getInt(GamePreferences.TOUCH_OPACITY,65);
        boolean down=c.lit;
        paint.setStyle(Paint.Style.FILL);paint.setColor(Color.argb(Math.round(opacity*2.1f),down?88:18,down?64:24,down?30:34));
        float corner=16*c.layoutSize*c.visualSize;
        canvas.drawRoundRect(c.box,corner,corner,paint);
        paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth(down?2.2f:1.4f);
        paint.setColor(down?0xffffbf69:Color.argb(Math.round(opacity*2.55f),203,216,232));
        canvas.drawRoundRect(c.box,corner,corner,paint);
        drawControlGlyph(canvas,c);
        if(editing&&c==selected) {
            /* Which control the size slider works on.  Nothing else is
             * outlined: a control answers to what it covers, so the button
             * already drawn is the touch zone. */
            paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth(2);
            paint.setColor(0xffffbf69);
            paint.setPathEffect(new DashPathEffect(new float[]{4,4},0));
            canvas.drawRoundRect(c.box,corner,corner,paint);paint.setPathEffect(null);
        }
    }
    /* A control's box follows both the global button-size setting and its own
     * size in the editor, and so does everything drawn in it. */
    private void drawControlGlyph(Canvas canvas,Control c) {
        float x=c.box.centerX(),y=c.box.centerY();
        float glyphScale=c.layoutSize*c.visualSize;
        canvas.save();canvas.scale(glyphScale,glyphScale,x,y);
        if(c.action.equals("accelerate")||c.action.equals("brake")) {
            float halfWidth=c.baseWidth/c.layoutSize/2,firstLine=y-13.5f;
            for(int i=0;i<4;i++) canvas.drawLine(x-halfWidth+13,firstLine+i*9,x+halfWidth-13,firstLine+i*9,paint);
        } else icon(canvas,c.action,x,y);
        canvas.restore();
    }
    /* The editor's grid over the area controls can be placed in: a hairline every
     * cell and a brighter line every fourth.  Default positions stand on it, and
     * with Snap to grid a dragged control lands on it. */
    private void drawGrid(Canvas canvas) {
        float w=areaWidth(),h=areaHeight();
        paint.setStyle(Paint.Style.STROKE);paint.setPathEffect(null);
        for(int i=0;i*TouchLayout.GRID<=w;i++) { gridLine(i);canvas.drawLine(i*TouchLayout.GRID,0,i*TouchLayout.GRID,h,paint); }
        for(int i=0;i*TouchLayout.GRID<=h;i++) { gridLine(i);canvas.drawLine(0,i*TouchLayout.GRID,w,i*TouchLayout.GRID,paint); }
    }
    private void gridLine(int index) {
        boolean major=index%4==0;
        paint.setStrokeWidth(major?1.5f/scale:0);paint.setColor(major?0x40aab5c6:0x1caab5c6);
    }
    private void text(Canvas c,String s,float x,float y,float size,int color) {
        paint.setStyle(Paint.Style.FILL);paint.setColor(color);paint.setTextSize(size);
        paint.setTypeface(Typeface.create("sans-serif-medium",0));paint.setTextAlign(Paint.Align.CENTER);c.drawText(s,x,y,paint);
    }
    private void centeredText(Canvas c,String s,float x,float y,float size,int color) {
        paint.setTextSize(size);Paint.FontMetrics metrics=paint.getFontMetrics();
        text(c,s,x,y-(metrics.ascent+metrics.descent)/2,size,color);
    }
    private void arrow(Canvas c,float x,float y,int dx,int dy) {
        c.drawLine(x-dx*4-dy*5,y-dy*4+dx*5,x+dx*3,y+dy*3,paint);
        c.drawLine(x-dx*4+dy*5,y-dy*4-dx*5,x+dx*3,y+dy*3,paint);
    }
    /* The caller has already put the opacity setting -- and the pressed
     * highlight -- into the paint, so the glyphs drawn as text below take their
     * colour from it rather than naming one.  Spelling out a literal here is
     * what left "+", "-" and "P" fully opaque whatever the slider said, while
     * every control drawn with the paint itself faded correctly. */
    private void icon(Canvas c,String a,float x,float y) {
        paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth(2);paint.setStrokeCap(Paint.Cap.ROUND);
        switch(a) {
        case "gear_up": centeredText(c,"+",x,y,24,paint.getColor());break;
        case "gear_down": centeredText(c,"−",x,y,24,paint.getColor());break;
        case "steer_left": arrow(c,x,y,-1,0);break;
        case "steer_right": arrow(c,x,y,1,0);break;
        case "back": arrow(c,x,y,-1,0);break;
        case "pause": c.drawLine(x-4,y-6,x-4,y+6,paint);c.drawLine(x+4,y-6,x+4,y+6,paint);break;
        case "headlights":
            c.drawArc(new RectF(x-10,y-7,x+3,y+7),90,180,false,paint);c.drawLine(x-4,y-7,x-4,y+7,paint);
            for(int i=-1;i<=1;i++) c.drawLine(x+1,y+i*5,x+10,y+i*5,paint);break;
        case "recover":
            c.drawArc(new RectF(x-9,y-7,x+9,y+7),35,280,false,paint);arrow(c,x+7,y-5,0,1);break;
        case "look_behind":
            RectF eye=new RectF(x-10,y-6,x+10,y+6);
            c.drawArc(eye,200,140,false,paint);c.drawArc(eye,20,140,false,paint);
            c.drawCircle(x,y,2.5f,paint);break;
        case "keyboard":
            c.drawRoundRect(new RectF(x-13,y-8,x+13,y+8),3,3,paint);
            for(int row=0;row<2;row++)for(int col=0;col<5;col++)
                c.drawPoint(x-9+col*4.5f,y-4+row*5,paint);
            c.drawLine(x-8,y+5,x+8,y+5,paint);break;
        case "camera":
            c.drawRoundRect(new RectF(x-10,y-6,x+10,y+7),3,3,paint);c.drawCircle(x,y,4,paint);c.drawLine(x-4,y-9,x+3,y-9,paint);break;
        case "horn":
            Path p=new Path();p.moveTo(x-9,y-3);p.lineTo(x-3,y-3);p.lineTo(x+3,y-8);p.lineTo(x+3,y+8);p.lineTo(x-3,y+3);p.lineTo(x-9,y+3);p.close();c.drawPath(p,paint);
            c.drawArc(new RectF(x+1,y-7,x+13,y+7),-60,120,false,paint);break;
        case "spike_strip":
            for(int i=-1;i<=1;i++) {
                Path spike=new Path();float sx=x+i*7;
                spike.moveTo(sx-3,y+5);spike.lineTo(sx,y-6);spike.lineTo(sx+3,y+5);spike.close();c.drawPath(spike,paint);
            }
            c.drawLine(x-12,y+6,x+12,y+6,paint);break;
        case "handbrake": text(c,"P",x,y+6,18,paint.getColor());break;
        default: break;
        }
    }
    @Override public boolean onTouchEvent(MotionEvent e) {
        int action=e.getActionMasked(),index=e.getActionIndex(),id=e.getPointerId(index);
        float x=(e.getX(index)-getPaddingLeft()-originX)/scale,y=(e.getY(index)-getPaddingTop()-originY)/scale;
        if(editing) return editTouch(e,x,y);
        if(action==MotionEvent.ACTION_DOWN||action==MotionEvent.ACTION_POINTER_DOWN) {
            Control hit=hitTest(x,y);
            if(hit==null&&action==MotionEvent.ACTION_DOWN)return false;
            pointers.add(id);reveal();
            if(hit==null) return true;
            reveal();
            if(hit.action.equals("keyboard")) {
                if(!preview&&getContext() instanceof NFS3Activity)
                    ((NFS3Activity)getContext()).showTouchKeyboard();
                return true;
            }
            Contact contact=new Contact(hit);contacts.put(id,contact);
            if(hit.pulse) { int key=key(hit.action);keys.press(key);handler.postAtTime(()->keys.release(key),PULSES,SystemClock.uptimeMillis()+90); }
            else update(contact,x,y);
            light();return true;
        }
        if(action==MotionEvent.ACTION_MOVE) {
            // A held finger sends these all the time: drawn again only when a button lights up or goes out.
            boolean changed=false;
            for(int i=0;i<e.getPointerCount();i++) {
                Contact c=contacts.get(e.getPointerId(i));
                if(c!=null&&!c.control.pulse) {
                    float atX=(e.getX(i)-getPaddingLeft()-originX)/scale,atY=(e.getY(i)-getPaddingTop()-originY)/scale;
                    Control before=c.control;boolean inside=c.inside;
                    c.control=steeringAt(before,atX,atY);
                    update(c,atX,atY);
                    changed|=c.control!=before||c.inside!=inside;
                }
            }
            if(changed) light();
            return true;
        }
        if(action==MotionEvent.ACTION_CANCEL) { releaseAll();scheduleHide();return true; }
        if(action==MotionEvent.ACTION_UP||action==MotionEvent.ACTION_POINTER_UP) {
            pointers.remove(id);
            Contact c=contacts.remove(id);if(c!=null) release(c);
            scheduleHide();light();return true;
        }
        return !contacts.isEmpty();
    }
    private Control hitTest(float x,float y) {
        Control best=null;float distance=Float.MAX_VALUE;
        for(Control c:controls) if(shown(c)&&c.hitBox.contains(x,y)) {
            float dx=(x-c.box.centerX())/c.hitBox.width(),dy=(y-c.box.centerY())/c.hitBox.height();
            float d=dx*dx+dy*dy;if(d<distance){best=c;distance=d;}
        }
        return best;
    }
    /* The control a finger that moves works on: the one it pressed, except that from one steering button it can
     * slide onto the other and steer the other way without being lifted. */
    private Control steeringAt(Control pressed,float x,float y) {
        String other=pressed.action.equals("steer_left")?"steer_right":pressed.action.equals("steer_right")?"steer_left":null;
        if(other!=null&&!pressed.hitBox.contains(x,y))
            for(Control c:controls) if(c.action.equals(other)&&c.hitBox.contains(x,y)) return c;
        return pressed;
    }
    private boolean editTouch(MotionEvent e,float x,float y) {
        int action=e.getActionMasked();
        if(action==MotionEvent.ACTION_DOWN) {
            selected=hitTest(x,y);editorPointer=e.getPointerId(0);
            if(selected!=null){dragX=x-selected.box.centerX();dragY=y-selected.box.centerY();}
            if(selectionChanged!=null)selectionChanged.accept(selected==null?getContext().getString(R.string.editor_select_control):selected.label);
            if(getParent()!=null)getParent().requestDisallowInterceptTouchEvent(true);redraw();
        } else if(action==MotionEvent.ACTION_MOVE&&selected!=null) {
            int i=e.findPointerIndex(editorPointer);
            if(i>=0){x=(e.getX(i)-getPaddingLeft()-originX)/scale;y=(e.getY(i)-getPaddingTop()-originY)/scale;
                selected.box.offset(x-dragX-selected.box.centerX(),y-dragY-selected.box.centerY());
                // The centre onto the nearest grid point, while dragging, so it shows where the control lands.
                if(preferences.getBoolean(GamePreferences.TOUCH_SNAP,true))
                    selected.box.offset(TouchLayout.snap(selected.box.centerX())-selected.box.centerX(),
                                        TouchLayout.snap(selected.box.centerY())-selected.box.centerY());
                constrain(selected);selected.face.place();selected.face.invalidate();}
        } else if(action==MotionEvent.ACTION_UP||action==MotionEvent.ACTION_CANCEL) {
            if(selected!=null)savePosition(selected);editorPointer=-1;
            if(getParent()!=null)getParent().requestDisallowInterceptTouchEvent(false);
        }
        return true;
    }
    /* What a control presses: in a race, below zero, one of the car's controls (nativeTouchControl), whichever
     * key or axis the game has it on -- the steering and the pedals on any key, another while the player gave it no key
     * of its own in Controls -> Touch -> Keys.  Else a key, 0 for none. */
    private int key(String action) {
        int key=GamePreferences.getTouchKey(preferences,action.equals("back")?"pause":action);
        int function=menuMode||key==0?-1:ControlProfile.function(action);
        return function>=0&&(ControlProfile.drives(function)||key==GamePreferences.defaultTouchKey(action))?-1-function:key;
    }
    private void update(Contact c,float x,float y) {
        ArrayList<Integer> wanted=new ArrayList<>();
        c.inside=c.control.hitBox.contains(x,y);
        if(c.inside) wanted.add(key(c.control.action));
        for(Integer k:c.held) if(!wanted.contains(k)) keys.release(k);
        for(Integer k:wanted) if(!c.held.contains(k)) keys.press(k);
        c.held.clear();c.held.addAll(wanted);
    }
    private void release(Contact c) { for(Integer k:c.held) keys.release(k);c.held.clear(); }
    void releaseAll() { handler.removeCallbacksAndMessages(PULSES);keys.releaseAll();contacts.clear();pointers.clear();screenFingers=0;light(); }
    private void fadeIdle() { if(!gamepadHidden&&screenFingers==0&&pointers.isEmpty()&&contacts.isEmpty())fadeOut(350); }
    /* Faded out, they are not drawn at all, and Android stops laying the window, clear by then, over the game's picture.
     * This view still takes the finger, and keeps the back gesture off the controls. */
    private boolean faded;
    private void fadeOut(long ms) { animate().alpha(0f).setDuration(ms).withEndAction(()->{faded=true;showFaces();}).start(); }
    void resumeIdleTimer() { if(gamepadHidden)return;reveal();scheduleHide(); }
    private void reveal() {
        if(gamepadHidden) { gamepadHidden=false;excludeBackGesture(); }
        handler.removeCallbacks(dim);animate().cancel();
        if(faded) { faded=false;showFaces(); }
        setAlpha(1);
    }
    private void scheduleHide() {
        handler.removeCallbacks(dim);
        if(!preview&&!gamepadHidden&&screenFingers==0&&contacts.isEmpty()&&pointers.isEmpty()&&preferences.getBoolean(GamePreferences.TOUCH_AUTO_HIDE,false))
            handler.postDelayed(dim,Math.max(1,preferences.getInt(GamePreferences.TOUCH_HIDE_SECONDS,4))*1000L);
    }
    /* A press on a gamepad: the controls get out of the way at once, whatever the
     * auto-hide setting says, and stay away until the screen is touched again. */
    void hideForGamepad() {
        if(preview||gamepadHidden||screenFingers>0||!contacts.isEmpty()||!pointers.isEmpty())return;
        gamepadHidden=true;excludeBackGesture();
        handler.removeCallbacks(dim);animate().cancel();fadeOut(120);
    }
    @Override public void onWindowFocusChanged(boolean focus) { super.onWindowFocusChanged(focus);if(!focus) releaseAll();else scheduleHide(); }
    @Override protected void onDetachedFromWindow() { releaseAll();handler.removeCallbacks(dim);super.onDetachedFromWindow(); }
}
