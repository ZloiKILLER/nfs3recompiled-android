package dev.nfs3hp.port;

import android.view.MotionEvent;

/** A finger on the game's picture: where it lands, where it moves and where it
 *  lifts, handed to the game as they happen.  What the finger does is the
 *  game's to decide (nfs3hp_main.cpp, pointerTick), by what is under it on the
 *  screen: a slider is taken up at once, a tap clicks, a finger held still
 *  presses and holds, a finger slid along a list scrolls it (and let go, the
 *  list rolls on and slows), and anywhere else it only points.
 *
 *  The first finger owns the pointer until it lifts; the rest are ignored, so a
 *  second finger cannot take over what the first one is holding. */
final class TouchPointer {
    interface Sink { void touch(int action,float x,float y); }
    /** The finger's steps, as the native side counts them. */
    static final int LANDED=3, MOVED=4, LIFTED=5, TAKEN_AWAY=6;
    private final Sink sink;
    private int pointer=-1;
    private float lastX,lastY;
    TouchPointer(Sink sink) {
        this.sink=sink;
    }
    boolean onTouch(MotionEvent e) {
        switch(e.getActionMasked()) {
        case MotionEvent.ACTION_DOWN:
            cancel();
            pointer=e.getPointerId(0);
            send(LANDED,e.getX(),e.getY());
            break;
        case MotionEvent.ACTION_MOVE: {
            if(pointer<0)break;
            int i=e.findPointerIndex(pointer);
            if(i>=0)send(MOVED,e.getX(i),e.getY(i));
            break;
        }
        case MotionEvent.ACTION_POINTER_UP:
            if(e.getPointerId(e.getActionIndex())==pointer) {
                pointer=-1;
                send(LIFTED,e.getX(e.getActionIndex()),e.getY(e.getActionIndex()));
            }
            break;
        case MotionEvent.ACTION_UP:
            if(pointer>=0) { pointer=-1;send(LIFTED,e.getX(),e.getY()); }
            break;
        case MotionEvent.ACTION_CANCEL:
            cancel();break;
        default:
            break;
        }
        return true;
    }
    /** The gesture was taken away (the system's back gesture, another view, the
     *  window losing focus, the game pausing): the finger lets go of whatever
     *  it holds, where it was last seen, and clicks nothing. */
    void cancel() {
        if(pointer<0)return;
        pointer=-1;
        send(TAKEN_AWAY,lastX,lastY);
    }
    private void send(int action,float x,float y) { lastX=x;lastY=y;sink.touch(action,x,y); }
}
