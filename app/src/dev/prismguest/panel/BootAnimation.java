// SPDX-License-Identifier: GPL-3.0-or-later
package dev.prismguest.panel;

import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;

/** Three prism faces. The splash and launcher use the same 108-unit drawing. */
final class BootAnimation {
    static final float INTRO = 0.55f;
    static final float WIDTH = 52, TOP = -30, BOTTOM = 30;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path[] faces = {
        face(54,24,80,39,54,54,28,39), face(28,42,52,56,52,84,28,70),
        face(56,56,80,42,80,70,56,84)
    };
    private final int[] colors = {0xff65e5dc, 0xff379faf, 0xff697bda};

    private static Path face(float... xy) {
        Path result = new Path();
        result.moveTo(xy[0], xy[1]);
        for (int i = 2; i < xy.length; i += 2) result.lineTo(xy[i], xy[i + 1]);
        result.close();
        return result;
    }

    void draw(Canvas canvas, float x, float y, float scale, float seconds) {
        int state = canvas.save();
        canvas.translate(x, y);
        canvas.scale(scale, scale);
        canvas.translate(-54, -54);
        for (int i = 0; i < faces.length; i++) {
            paint.setColor(colors[i]);
            paint.setAlpha(Math.min(255, Math.round(255 * seconds / INTRO)));
            canvas.drawPath(faces[i], paint);
        }
        canvas.restoreToCount(state);
    }
}
