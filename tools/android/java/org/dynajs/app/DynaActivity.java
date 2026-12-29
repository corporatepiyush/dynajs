package org.dynajs.app;

import android.graphics.Rect;
import android.os.Build;
import android.os.Bundle;
import android.view.View;
import android.view.WindowInsets;
import org.libsdl.app.SDLActivity;

public class DynaActivity extends SDLActivity {
    private static native void nativeKeyboardInset(int bottom);

    private int lastKeyboardInset = -1;

    private void reportKeyboardInset(int bottom) {
        if (bottom < 0) {
            bottom = 0;
        }
        if (bottom == lastKeyboardInset) {
            return;
        }
        lastKeyboardInset = bottom;
        try {
            nativeKeyboardInset(bottom);
        } catch (UnsatisfiedLinkError ignored) {
            lastKeyboardInset = -1;
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        final View decor = getWindow().getDecorView();
        decor.setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener() {
            @Override
            public WindowInsets onApplyWindowInsets(View v, WindowInsets insets) {
                int bottom = 0;
                if (Build.VERSION.SDK_INT >= 30) {
                    bottom = insets.getInsets(WindowInsets.Type.ime()).bottom;
                } else {
                    Rect r = new Rect();
                    v.getWindowVisibleDisplayFrame(r);
                    int diff = v.getHeight() - r.bottom;
                    if (diff > v.getHeight() / 6) {
                        bottom = diff;
                    }
                }
                reportKeyboardInset(bottom);
                return v.onApplyWindowInsets(insets);
            }
        });
        decor.requestApplyInsets();
    }
}
