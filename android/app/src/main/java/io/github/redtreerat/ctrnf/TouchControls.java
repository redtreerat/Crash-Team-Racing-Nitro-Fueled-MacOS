package io.github.redtreerat.ctrnf;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.util.SparseArray;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;

/**
 * On-screen controls laid out for racing: steer with the left thumb, hold accelerate with the right
 * and roll onto a hop button without lifting. A finger that slides off one button onto another
 * presses the new one.
 */
final class TouchControls extends View {
    // PS4 pad bits (runtime_pad.c).
    private static final int L1 = 0x400, R1 = 0x800, L2 = 0x100, R2 = 0x200, TRIANGLE = 0x1000, CIRCLE = 0x2000,
            CROSS = 0x4000, SQUARE = 0x8000, OPTIONS = 0x8, TOUCHPAD = 0x100000;
    private static final int MENU = -1;

    private static final class Button {
        final int bit;
        final String label;
        final int color;
        float x, y, radius;

        Button(int bit, String label, int color) {
            this.bit = bit;
            this.label = label;
            this.color = color;
        }

        boolean hit(float px, float py) {
            final float r = radius * 1.18f;
            return (px - x) * (px - x) + (py - y) * (py - y) <= r * r;
        }
    }

    private final Button cross = new Button(CROSS, "cross", Color.rgb(124, 178, 232));
    private final Button circle = new Button(CIRCLE, "circle", Color.rgb(230, 102, 102));
    private final Button square = new Button(SQUARE, "square", Color.rgb(214, 146, 196));
    private final Button triangle = new Button(TRIANGLE, "triangle", Color.rgb(90, 190, 160));
    private final Button hopLeft = new Button(L1, "L1", Color.WHITE), hopRight = new Button(R1, "R1", Color.WHITE);
    private final Button l2 = new Button(L2, "L2", Color.WHITE), r2 = new Button(R2, "R2", Color.WHITE);
    private final Button options = new Button(OPTIONS, "START", Color.WHITE);
    private final Button pad = new Button(TOUCHPAD, "PAD", Color.WHITE);
    private final Button menu = new Button(MENU, "MENU", Color.WHITE);
    private final Button[] buttons = {cross, circle, square, triangle, hopLeft, hopRight, l2, r2, options, pad, menu};

    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), line = new Paint(Paint.ANTI_ALIAS_FLAG),
            text = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();
    private final RectF box = new RectF();
    private final Runnable onMenu;
    private final SparseArray<Button> held = new SparseArray<>();
    private int stickPointer = -1;
    private float homeX, homeY, stickRadius, baseX, baseY, knobX, knobY;
    private int lastButtons, lastX = 128, lastY = 128;

    TouchControls(Context context, Runnable onMenu) {
        super(context);
        this.onMenu = onMenu;
        line.setStyle(Paint.Style.STROKE);
        text.setTextAlign(Paint.Align.CENTER);
        text.setFakeBoldText(true);
        setFocusable(false);
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldW, int oldH) {
        // Thumb-sized on any phone: from the density, and never over half of a small screen.
        final float unit = Math.min(getResources().getDisplayMetrics().density * 34, h * 0.105f);
        final float edge = Math.max(unit * 1.1f, w * 0.03f);
        line.setStrokeWidth(unit * 0.07f);
        stickRadius = unit * 1.75f;
        homeX = baseX = knobX = edge + stickRadius;
        homeY = baseY = knobY = h - unit * 0.9f - stickRadius;
        final float right = w - edge, bottom = h - unit * 0.9f;
        place(cross, right - unit * 2.0f, bottom - unit * 1.15f, unit * 1.15f);
        place(circle, right - unit * 0.35f, bottom - unit * 2.75f, unit * 0.8f);
        place(square, right - unit * 4.1f, bottom - unit * 1.45f, unit * 0.8f);
        place(triangle, right - unit * 2.55f, bottom - unit * 3.4f, unit * 0.7f);
        place(hopRight, right - unit * 0.55f, bottom - unit * 5.3f, unit * 1.0f);
        place(r2, right - unit * 2.75f, bottom - unit * 5.6f, unit * 0.7f);
        place(hopLeft, edge + unit * 0.55f, bottom - unit * 5.3f, unit * 1.0f);
        place(l2, edge + unit * 2.75f, bottom - unit * 5.6f, unit * 0.7f);
        place(pad, w / 2f - unit * 1.5f, unit * 0.95f, unit * 0.55f);
        place(options, w / 2f, unit * 0.95f, unit * 0.55f);
        place(menu, w / 2f + unit * 1.5f, unit * 0.95f, unit * 0.55f);
    }

    private static void place(Button b, float x, float y, float radius) {
        b.x = x;
        b.y = y;
        b.radius = radius;
    }

    private Button at(float x, float y) {
        for (Button b : buttons) {
            if (b.hit(x, y)) {
                return b;
            }
        }
        return null;
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        final int action = event.getActionMasked(), index = event.getActionIndex(), id = event.getPointerId(index);
        if (action == MotionEvent.ACTION_DOWN && GameActivity.nativeMenuOpen()) {
            return false; // the in-game menu takes the touch (SDL's view below)
        }
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                final float x = event.getX(index), y = event.getY(index);
                final Button b = at(x, y);
                if (b == menu) {
                    performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                    releaseAll();
                    onMenu.run();
                    return true;
                }
                if (b != null) {
                    performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                    held.put(id, b);
                } else if (stickPointer < 0 && x < getWidth() * 0.45f && y > getHeight() * 0.3f) {
                    // The stick comes to the thumb.
                    stickPointer = id;
                    baseX = knobX = x;
                    baseY = knobY = y;
                }
                break;
            }
            case MotionEvent.ACTION_MOVE:
                for (int i = 0; i < event.getPointerCount(); ++i) {
                    final int pointer = event.getPointerId(i);
                    if (pointer == stickPointer) {
                        moveStick(event.getX(i), event.getY(i));
                    } else if (event.getX(i) > getWidth() * 0.5f || held.get(pointer) != null) {
                        final Button b = at(event.getX(i), event.getY(i));
                        // Between two buttons the old one stays pressed: a thumb that rolls does not let go.
                        if (b != null && b != menu) {
                            held.put(pointer, b);
                        }
                    }
                }
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL:
                releaseAll();
                return true;
            case MotionEvent.ACTION_POINTER_UP:
                held.remove(id);
                if (id == stickPointer) {
                    centreStick();
                }
                break;
            default:
                return true;
        }
        send();
        return true;
    }

    private void moveStick(float x, float y) {
        final float dx = x - baseX, dy = y - baseY, distance = (float) Math.hypot(dx, dy);
        final float scale = distance > stickRadius ? stickRadius / distance : 1;
        knobX = baseX + dx * scale;
        knobY = baseY + dy * scale;
    }

    private void centreStick() {
        stickPointer = -1;
        baseX = knobX = homeX;
        baseY = knobY = homeY;
    }

    void releaseAll() {
        held.clear();
        centreStick();
        send();
    }

    private int axis(float offset) {
        final float v = offset / stickRadius;
        if (Math.abs(v) < 0.08f) {
            return 128;
        }
        return Math.max(0, Math.min(255, Math.round(128 + v * 127.5f)));
    }

    private void send() {
        int bits = 0;
        for (int i = 0; i < held.size(); ++i) {
            bits |= held.valueAt(i).bit;
        }
        final int x = axis(knobX - baseX), y = axis(knobY - baseY);
        if (bits != lastButtons || x != lastX || y != lastY) {
            lastButtons = bits;
            lastX = x;
            lastY = y;
            GameActivity.nativeTouch(bits, x, y, 128, 128);
        }
        invalidate();
    }

    @Override
    protected void onDraw(Canvas canvas) {
        fill.setColor(Color.argb(50, 0, 0, 0));
        line.setColor(Color.argb(110, 255, 255, 255));
        canvas.drawCircle(baseX, baseY, stickRadius, fill);
        canvas.drawCircle(baseX, baseY, stickRadius, line);
        fill.setColor(Color.argb(stickPointer >= 0 ? 190 : 110, 255, 255, 255));
        canvas.drawCircle(knobX, knobY, stickRadius * 0.42f, fill);
        for (Button b : buttons) {
            drawButton(canvas, b, held.indexOfValue(b) >= 0);
        }
    }

    private void drawButton(Canvas canvas, Button b, boolean down) {
        fill.setColor(down ? (b.color & 0xffffff) | 0x78000000 : Color.argb(70, 0, 0, 0));
        canvas.drawCircle(b.x, b.y, b.radius, fill);
        line.setColor((b.color & 0xffffff) | (down ? 0xff000000 : 0x96000000));
        canvas.drawCircle(b.x, b.y, b.radius, line);
        final float s = b.radius * 0.42f;
        switch (b.label) {
            case "cross":
                canvas.drawLine(b.x - s, b.y - s, b.x + s, b.y + s, line);
                canvas.drawLine(b.x - s, b.y + s, b.x + s, b.y - s, line);
                break;
            case "circle":
                canvas.drawCircle(b.x, b.y, s * 1.1f, line);
                break;
            case "square":
                box.set(b.x - s, b.y - s, b.x + s, b.y + s);
                canvas.drawRect(box, line);
                break;
            case "triangle":
                path.rewind();
                path.moveTo(b.x, b.y - s * 1.15f);
                path.lineTo(b.x + s * 1.1f, b.y + s * 0.8f);
                path.lineTo(b.x - s * 1.1f, b.y + s * 0.8f);
                path.close();
                canvas.drawPath(path, line);
                break;
            default:
                text.setColor(line.getColor());
                text.setTextSize(b.radius * (b.label.length() > 2 ? 0.52f : 0.75f));
                canvas.drawText(b.label, b.x, b.y - (text.ascent() + text.descent()) / 2, text);
                break;
        }
    }
}
