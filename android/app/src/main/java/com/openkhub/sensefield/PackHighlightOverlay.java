package com.openkhub.sensefield;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.RectF;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;

/**
 * Non-interactive, opt-in visual highlight overlay for .sfpack cue intents.
 * Strictly FLAG_NOT_FOCUSABLE | FLAG_NOT_TOUCHABLE: renders a high-contrast
 * bounding box and label for low-vision players without ever intercepting touch.
 */
final class PackHighlightOverlay implements AutoCloseable {
    private static final String TAG = "SenseFieldPackOverlay";

    private final WindowManager windows;
    private final HighlightView view;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final WindowManager.LayoutParams params;
    private final Runnable clearTask = this::clearOnMainThread;
    private volatile boolean attached;
    private volatile boolean closed;

    static PackHighlightOverlay createIfAllowed(Context context) {
        if (!Settings.canDrawOverlays(context)) return null;
        try {
            return new PackHighlightOverlay(context.getApplicationContext());
        } catch (RuntimeException error) {
            Log.w(TAG, "Could not create pack highlight overlay", error);
            return null;
        }
    }

    private PackHighlightOverlay(Context context) {
        windows = context.getSystemService(WindowManager.class);
        view = new HighlightView(context);
        view.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
        params = new WindowManager.LayoutParams(
                WindowManager.LayoutParams.MATCH_PARENT,
                WindowManager.LayoutParams.MATCH_PARENT,
                WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                        | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE
                        | WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN
                        | WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS
                        | WindowManager.LayoutParams.FLAG_SECURE,
                PixelFormat.TRANSLUCENT);
        params.gravity = Gravity.START | Gravity.TOP;
        params.setTitle("听野能力包视觉高亮");
        main.post(this::attachOnMainThread);
    }

    private void attachOnMainThread() {
        if (closed || attached || windows == null) return;
        try {
            windows.addView(view, params);
            attached = true;
        } catch (RuntimeException error) {
            try {
                if (attached || view.isAttachedToWindow()) {
                    windows.removeViewImmediate(view);
                }
            } catch (RuntimeException ignored) {
            }
            attached = false;
            closed = true;
            Log.w(TAG, "Could not attach pack highlight overlay", error);
        }
    }

    void show(PackRuntimeBridge.HighlightBox box, long ttlMs) {
        if (closed || box == null) return;
        long boundedTtl = Math.max(500L, Math.min(15000L, ttlMs));
        main.post(() -> {
            if (closed) return;
            main.removeCallbacks(clearTask);
            view.setHighlight(box);
            main.postDelayed(clearTask, boundedTtl);
        });
    }

    void clear() {
        if (closed) return;
        main.post(this::clearOnMainThread);
    }

    private void clearOnMainThread() {
        if (closed) return;
        main.removeCallbacks(clearTask);
        view.setHighlight(null);
    }

    @Override public void close() {
        if (closed) return;
        closed = true;
        main.post(() -> {
            main.removeCallbacks(clearTask);
            try {
                if (windows != null && (attached || view.isAttachedToWindow())) {
                    windows.removeViewImmediate(view);
                }
            } catch (RuntimeException error) {
                Log.w(TAG, "Could not remove pack highlight overlay", error);
            }
            attached = false;
        });
    }

    private static final class HighlightView extends View {
        private final Paint outerStroke = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint innerStroke = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint pillFill = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF boxRect = new RectF();
        private final RectF pillRect = new RectF();
        private PackRuntimeBridge.HighlightBox current;

        HighlightView(Context context) {
            super(context);
            float density = context.getResources().getDisplayMetrics().density;
            outerStroke.setStyle(Paint.Style.STROKE);
            outerStroke.setStrokeWidth(7f * density);
            outerStroke.setColor(Color.argb(230, 25, 49, 57));

            innerStroke.setStyle(Paint.Style.STROKE);
            innerStroke.setStrokeWidth(4f * density);
            innerStroke.setColor(Color.rgb(255, 213, 79));

            pillFill.setStyle(Paint.Style.FILL);
            pillFill.setColor(Color.argb(232, 35, 104, 116));

            textPaint.setColor(Color.WHITE);
            textPaint.setTextSize(17f * density);
            textPaint.setFakeBoldText(true);
        }

        void setHighlight(PackRuntimeBridge.HighlightBox box) {
            current = box;
            invalidate();
        }

        @Override protected void onDraw(Canvas canvas) {
            PackRuntimeBridge.HighlightBox box = current;
            if (box == null) return;
            int w = getWidth();
            int h = getHeight();
            if (w <= 0 || h <= 0) return;

            float left = box.x * w;
            float top = box.y * h;
            float right = (box.x + box.w) * w;
            float bottom = (box.y + box.h) * h;
            float radius = 14f * getResources().getDisplayMetrics().density;
            boxRect.set(left, top, right, bottom);
            canvas.drawRoundRect(boxRect, radius, radius, outerStroke);
            canvas.drawRoundRect(boxRect, radius, radius, innerStroke);

            if (!box.label.isEmpty()) {
                float padX = 14f * getResources().getDisplayMetrics().density;
                float padY = 8f * getResources().getDisplayMetrics().density;
                float textW = textPaint.measureText(box.label);
                Paint.FontMetrics fm = textPaint.getFontMetrics();
                float pillH = (fm.descent - fm.ascent) + padY * 2f;
                float pillW = textW + padX * 2f;
                float pillLeft = Math.max(8f, Math.min(w - pillW - 8f, left));
                float pillTop = top - pillH - 8f;
                if (pillTop < 8f) pillTop = Math.min(h - pillH - 8f, bottom + 8f);
                pillRect.set(pillLeft, pillTop, pillLeft + pillW, pillTop + pillH);
                canvas.drawRoundRect(pillRect, radius, radius, pillFill);
                canvas.drawText(box.label, pillLeft + padX, pillTop + padY - fm.ascent, textPaint);
            }
        }
    }
}
