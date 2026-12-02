package org.shiguang.share;

import android.content.Context;
import android.graphics.*;
import android.graphics.drawable.*;

/** Lightweight programmatic drawables matching docs/images/transfer-native SVGs. */
final class TransferDrawables {
    static final int BG_PAGE = 0xFFFAFCFD;
    static final int BG_WHITE = 0xFFFFFFFF;
    static final int BG_SOFT = 0xFFF1F5F8;
    static final int ACCENT = 0xFF226EB4;
    static final int BRAND = 0xFF2679BA;
    static final int INK = 0xFF172635;
    static final int INK_SUB = 0xFF526579;
    static final int INK_MUTED = 0xFF687C8C;
    static final int DIVIDER = 0xFFDFE6EB;
    static final int TRACK = 0xFFE4EAF0;
    static final int GREEN = 0xFF177653;
    static final int WARN = 0xFFB45309;
    static final int DANGER = 0xFFC43E3E;
    static final int DOT_OFF = 0xFF94A3B8;

    private TransferDrawables() {}

    static int dp(Context c, float v) {
        return Math.round(v * c.getResources().getDisplayMetrics().density);
    }

    static GradientDrawable roundRect(int fill, float radiusPx) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(radiusPx);
        return d;
    }

    static GradientDrawable roundRectStroke(int fill, int stroke, int strokePx, float radiusPx) {
        GradientDrawable d = roundRect(fill, radiusPx);
        d.setStroke(strokePx, stroke);
        return d;
    }

    static GradientDrawable topRounded(int fill, float radiusPx) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadii(new float[]{radiusPx, radiusPx, radiusPx, radiusPx, 0, 0, 0, 0});
        return d;
    }

    static GradientDrawable dot(int color, int sizePx) {
        GradientDrawable d = new GradientDrawable();
        d.setShape(GradientDrawable.OVAL);
        d.setColor(color);
        d.setSize(sizePx, sizePx);
        return d;
    }

    static Drawable brandBadge(final Context c) {
        final int size = dp(c, 26);
        final float r = dp(c, 7);
        return new Drawable() {
            private final Paint bg = new Paint(Paint.ANTI_ALIAS_FLAG);
            private final Paint fg = new Paint(Paint.ANTI_ALIAS_FLAG);
            { bg.setColor(BRAND); fg.setColor(Color.WHITE); }

            @Override public void draw(Canvas canvas) {
                Rect b = getBounds();
                float w = b.width(), h = b.height();
                canvas.drawRoundRect(new RectF(b), r, r, bg);
                float sx = w / 28f, sy = h / 28f;
                Path star = new Path();
                star.moveTo(b.left + 13f * sx, b.top + 4f * sy);
                star.cubicTo(b.left + 14f * sx, b.top + 10f * sy, b.left + 17f * sx, b.top + 13f * sy, b.left + 22f * sx, b.top + 14f * sy);
                star.cubicTo(b.left + 17f * sx, b.top + 15f * sy, b.left + 14f * sx, b.top + 17f * sy, b.left + 13f * sx, b.top + 24f * sy);
                star.cubicTo(b.left + 12f * sx, b.top + 17f * sy, b.left + 10f * sx, b.top + 15f * sy, b.left + 4f * sx, b.top + 14f * sy);
                star.cubicTo(b.left + 10f * sx, b.top + 13f * sy, b.left + 12f * sx, b.top + 10f * sy, b.left + 13f * sx, b.top + 4f * sy);
                star.close();
                canvas.drawPath(star, fg);
                canvas.drawCircle(b.left + 22f * sx, b.top + 6f * sy, 2f * Math.min(sx, sy), fg);
            }
            @Override public int getIntrinsicWidth() { return size; }
            @Override public int getIntrinsicHeight() { return size; }
            @Override public void setAlpha(int a) {}
            @Override public void setColorFilter(ColorFilter cf) {}
            @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
        };
    }

    static Drawable devicesIcon(final Context c, final int color) {
        final int size = dp(c, 22);
        return new Drawable() {
            private final Paint p = strokePaint(color, dp(c, 1.7f));
            @Override public void draw(Canvas canvas) {
                Rect b = getBounds();
                float sx = b.width() / 24f, sy = b.height() / 24f;
                canvas.drawRect(b.left + 2f * sx, b.top + 5f * sy, b.left + 16f * sx, b.top + 14f * sy, p);
                canvas.drawLine(b.left + 6f * sx, b.top + 18f * sy, b.left + 12f * sx, b.top + 18f * sy, p);
                canvas.drawLine(b.left + 9f * sx, b.top + 14f * sy, b.left + 9f * sx, b.top + 18f * sy, p);
                canvas.drawRect(b.left + 17f * sx, b.top + 9f * sy, b.left + 22f * sx, b.top + 21f * sy, p);
            }
            @Override public int getIntrinsicWidth() { return size; }
            @Override public int getIntrinsicHeight() { return size; }
            @Override public void setAlpha(int a) {}
            @Override public void setColorFilter(ColorFilter cf) {}
            @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
        };
    }

    static Drawable monitorIcon(final Context c, final int color) {
        final int size = dp(c, 22);
        return new Drawable() {
            private final Paint p = strokePaint(color, dp(c, 1.7f));
            @Override public void draw(Canvas canvas) {
                Rect b = getBounds();
                float sx = b.width() / 24f, sy = b.height() / 24f;
                canvas.drawRect(b.left + 3f * sx, b.top + 4f * sy, b.left + 21f * sx, b.top + 17f * sy, p);
                canvas.drawLine(b.left + 9f * sx, b.top + 21f * sy, b.left + 15f * sx, b.top + 21f * sy, p);
                canvas.drawLine(b.left + 12f * sx, b.top + 17f * sy, b.left + 12f * sx, b.top + 21f * sy, p);
            }
            @Override public int getIntrinsicWidth() { return size; }
            @Override public int getIntrinsicHeight() { return size; }
            @Override public void setAlpha(int a) {}
            @Override public void setColorFilter(ColorFilter cf) {}
            @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
        };
    }

    static Drawable categoryTile(final Context c, final String category) {
        final int size = dp(c, 44);
        final float r = dp(c, 8);
        final int bgColor;
        final int fgColor;
        if ("image".equals(category)) {
            bgColor = 0xFFDFEBED;
            fgColor = 0xFF547C86;
        } else if ("video".equals(category)) {
            bgColor = 0xFFE7F0FA;
            fgColor = ACCENT;
        } else if ("doc".equals(category)) {
            bgColor = 0xFFF0EDF6;
            fgColor = 0xFF7C7094;
        } else {
            bgColor = 0xFFEDF2F7;
            fgColor = INK_SUB;
        }
        return new Drawable() {
            private final Paint bg = new Paint(Paint.ANTI_ALIAS_FLAG);
            private final Paint stroke = strokePaint(fgColor, dp(c, 1.6f));
            { bg.setColor(bgColor); }

            @Override public void draw(Canvas canvas) {
                Rect b = getBounds();
                canvas.drawRoundRect(new RectF(b), r, r, bg);
                float pad = b.width() * 0.24f;
                float l = b.left + pad, t = b.top + pad, w = b.width() - pad * 2, h = b.height() - pad * 2;
                float sx = w / 24f, sy = h / 24f;
                if ("video".equals(category)) {
                    canvas.drawRect(l + 3f * sx, t + 5f * sy, l + 21f * sx, t + 19f * sy, stroke);
                    Path tri = new Path();
                    tri.moveTo(l + 10f * sx, t + 9f * sy);
                    tri.lineTo(l + 15f * sx, t + 12f * sy);
                    tri.lineTo(l + 10f * sx, t + 15f * sy);
                    tri.close();
                    canvas.drawPath(tri, stroke);
                } else if ("image".equals(category)) {
                    canvas.drawRect(l + 3f * sx, t + 4f * sy, l + 21f * sx, t + 20f * sy, stroke);
                    canvas.drawCircle(l + 9f * sx, t + 9.5f * sy, 1.8f * sx, stroke);
                    Path mtn = new Path();
                    mtn.moveTo(l + 4f * sx, t + 18f * sy);
                    mtn.lineTo(l + 10f * sx, t + 13f * sy);
                    mtn.lineTo(l + 14f * sx, t + 16f * sy);
                    mtn.lineTo(l + 17f * sx, t + 13f * sy);
                    mtn.lineTo(l + 20f * sx, t + 18f * sy);
                    canvas.drawPath(mtn, stroke);
                } else {
                    Path doc = new Path();
                    doc.moveTo(l + 5f * sx, t + 2f * sy);
                    doc.lineTo(l + 14f * sx, t + 2f * sy);
                    doc.lineTo(l + 19f * sx, t + 7f * sy);
                    doc.lineTo(l + 19f * sx, t + 22f * sy);
                    doc.lineTo(l + 5f * sx, t + 22f * sy);
                    doc.close();
                    canvas.drawPath(doc, stroke);
                    canvas.drawLine(l + 14f * sx, t + 2f * sy, l + 14f * sx, t + 8f * sy, stroke);
                    canvas.drawLine(l + 14f * sx, t + 8f * sy, l + 19f * sx, t + 8f * sy, stroke);
                    canvas.drawLine(l + 8f * sx, t + 13f * sy, l + 16f * sx, t + 13f * sy, stroke);
                    canvas.drawLine(l + 8f * sx, t + 17f * sy, l + 14f * sx, t + 17f * sy, stroke);
                }
            }
            @Override public int getIntrinsicWidth() { return size; }
            @Override public int getIntrinsicHeight() { return size; }
            @Override public void setAlpha(int a) {}
            @Override public void setColorFilter(ColorFilter cf) {}
            @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
        };
    }

    private static Paint strokePaint(int color, float width) {
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        p.setColor(color);
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(width);
        p.setStrokeCap(Paint.Cap.ROUND);
        p.setStrokeJoin(Paint.Join.ROUND);
        return p;
    }
}
