package app.premote.android;

import android.content.Context;
import android.view.MotionEvent;
import android.view.VelocityTracker;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.OverScroller;

final class RemoteTouch extends View {
    record Layout(float left, float top, float width, float height,
                  float canvasLeft, float canvasTop, float canvasWidth, float canvasHeight) {
        static Layout fit(int width, int height, Video.Frame frame) {
            Video.Region region = frame.region();
            float scale = Math.min(width/(frame.width()*region.width()),height/(frame.height()*region.height()));
            float canvasWidth = frame.width()*scale, canvasHeight = frame.height()*scale;
            float pictureWidth = canvasWidth*region.width(), pictureHeight = canvasHeight*region.height();
            float left = (width-pictureWidth)*.5f, top = (height-pictureHeight)*.5f;
            return new Layout(left,top,pictureWidth,pictureHeight,
                left-region.x()*canvasWidth,top-region.y()*canvasHeight,canvasWidth,canvasHeight);
        }
        boolean contains(float x, float y) { return x>=left && x<left+width && y>=top && y<top+height; }
        double x(float point) { return (point-left)/width; }
        double y(float point) { return (point-top)/height; }
    }

    interface Listener {
        void tap(double x,double y);
        void scroll(double x,double y,double delta, boolean horizontal);
        void wake();
    }
    private enum Axis { undecided, vertical, horizontal }
    private final Listener listener;
    private final OverScroller scroller;
    private Layout layout, drag, coast;
    private VelocityTracker velocity;
    private boolean idle, multi;
    private Axis axis = Axis.undecided;
    private float anchorX,anchorY, consumed;
    private long lastSent, coastStart;
    private double coastX,coastY;
    private int lastCoast;
    private final Runnable coastTick = this::advanceCoast;

    RemoteTouch(Context context,Listener listener) {
        super(context);
        this.listener=listener;
        scroller=new OverScroller(context);
        setClickable(true);
    }

    void layout(Layout next,boolean idle) {
        this.idle=idle;
        if (layout != null && !layout.equals(next)) stop();
        layout=next;
    }

    void stop() {
        endVelocity();
        stopCoast();
        drag=null;
    }

    private float dp(float value) { return value*getResources().getDisplayMetrics().density; }

    @Override public boolean onTouchEvent(MotionEvent edge) {
        if (idle) {
            if (edge.getActionMasked()==MotionEvent.ACTION_UP) listener.wake();
            return true;
        }
        float x=edge.getX(), y=edge.getY();
        switch(edge.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                stop();
                if(layout==null || !layout.contains(x,y)) return false;
                drag=layout;
                anchorX=x;
                anchorY=y;
                lastSent=0;
                axis=Axis.undecided;
                multi=false;
                velocity=VelocityTracker.obtain();
                velocity.addMovement(edge);
                return true;
            case MotionEvent.ACTION_POINTER_DOWN:
                multi=true;
                endVelocity();
                return true;
            case MotionEvent.ACTION_MOVE:
                if (drag==null || multi) return true;
                velocity.addMovement(edge);
                move(x,y,edge.getEventTime(),false);
                return true;
            case MotionEvent.ACTION_UP:
                if (drag!=null && !multi) {
                    velocity.addMovement(edge);
                    move(x,y,edge.getEventTime(),true);
                    if (axis==Axis.vertical) fling();
                    else if (axis==Axis.undecided && Math.hypot(x-anchorX,y-anchorY)<dp(8) &&
                        edge.getEventTime()-edge.getDownTime()<=ViewConfiguration.getLongPressTimeout() && drag.contains(x,y)) {
                        listener.tap(drag.x(x),drag.y(y));
                        performClick();
                    }
                }
                endVelocity();
                drag=null;
                return true;
            case MotionEvent.ACTION_CANCEL:
                stop();
                return true;
            default: return true;
        }
    }

    @Override public boolean performClick() { super.performClick(); return true; }

    private void move(float x,float y,long now,boolean ending) {
        float dx=Math.abs(x-anchorX),dy=Math.abs(y-anchorY);
        if(axis==Axis.undecided) {
            if(Math.hypot(dx,dy)<dp(4)) return;
            if(dy>=dx) {axis=Axis.vertical;consumed=anchorY;}
            else if(dx>1.35f*dy) {axis=Axis.horizontal;consumed=anchorX;}
            else return;
        }
        boolean horizontal=axis==Axis.horizontal;
        float span=horizontal ? drag.width : drag.height;
        float movement=(horizontal ? x:y)-consumed;
        if(Math.abs(movement)<dp(1) || (!ending && now-lastSent<16)) return;
        float gain=horizontal ? 1 : gain(speed(),span);
        double delta=limit(movement*(double)gain/span);
        listener.scroll(drag.x(anchorX),drag.y(anchorY),delta,horizontal);
        consumed+=(float)(delta*span/gain);
        lastSent=now;
    }

    private float speed() {
        velocity.computeCurrentVelocity(1000,ViewConfiguration.get(getContext()).getScaledMaximumFlingVelocity());
        return velocity.getYVelocity();
    }

    static float gain(float pixelsPerSecond,float height) {
        float speed=Math.abs(pixelsPerSecond)/height;
        return 1.15f+1.45f*Math.max(0,Math.min(1,(speed-.30f)/1.50f));
    }
    private static double limit(double value) { return Math.max(-.15,Math.min(.15,value)); }

    private void fling() {
        float speed=speed();
        float height=drag.height;
        if(Math.abs(speed)<Math.max(height*.52f,ViewConfiguration.get(getContext()).getScaledMinimumFlingVelocity())) return;
        int limit=Math.round(height*.55f);
        int velocity=Math.round(Math.max(-height*3,Math.min(height*3,speed*gain(speed,height))));
        coast=drag;
        coastX=drag.x(anchorX);
        coastY=drag.y(anchorY);
        coastStart=android.os.SystemClock.uptimeMillis();
        lastCoast=0;
        scroller.fling(0,0,0,velocity,0,0,-limit,limit);
        postOnAnimation(coastTick);
    }

    private void advanceCoast() {
        if(coast==null || !coast.equals(layout) || android.os.SystemClock.uptimeMillis()-coastStart>=330 ||
            !scroller.computeScrollOffset()) { stopCoast(); return; }
        int position=scroller.getCurrY();
        if(position!=lastCoast) {
            listener.scroll(coastX,coastY,limit((position-lastCoast)/(double)coast.height),false);
            lastCoast=position;
        }
        postOnAnimation(coastTick);
    }

    private void stopCoast() {
        removeCallbacks(coastTick);
        scroller.forceFinished(true);
        coast=null;
    }

    private void endVelocity() {
        if(velocity!=null) { velocity.recycle(); velocity=null; }
    }
}
