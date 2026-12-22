package org.libsdl.app;

import android.content.*;
import android.os.Build;
import android.text.Editable;
import android.view.*;
import android.view.inputmethod.BaseInputConnection;
import android.widget.EditText;

class SDLInputConnection extends BaseInputConnection
{
    protected EditText mEditText;
    protected String mCommittedText = "";

    SDLInputConnection(View targetView, boolean fullEditor) {
        super(targetView, fullEditor);
        mEditText = new EditText(SDL.getContext());
    }

    @Override
    public Editable getEditable() {
        return mEditText.getEditableText();
    }

    @Override
    public boolean sendKeyEvent(KeyEvent event) {
        /*
         * This used to handle the keycodes from soft keyboard (and IME-translated input from hardkeyboard)
         * However, as of Ice Cream Sandwich and later, almost all soft keyboard doesn't generate key presses
         * and so we need to generate them ourselves in commitText.  To avoid duplicates on the handful of keys
         * that still do, we empty this out.
         */

        /*
         * Return DOES still generate a key event, however.  So rather than using it as the 'click a button' key
         * as we do with physical keyboards, let's just use it to hide the keyboard.
         */

        if (event.getKeyCode() == KeyEvent.KEYCODE_ENTER) {
            if (SDLActivity.onNativeSoftReturnKey()) {
                return true;
            }
        }

        final boolean sent = super.sendKeyEvent(event);
        if (event.getKeyCode() == KeyEvent.KEYCODE_ENTER) {
            lineEntered();
        }
        return sent;
    }

    @Override
    public boolean commitText(CharSequence text, int newCursorPosition) {
        if (!super.commitText(text, newCursorPosition)) {
            return false;
        }
        updateText();
        return true;
    }

    @Override
    public boolean setComposingText(CharSequence text, int newCursorPosition) {
        if (!super.setComposingText(text, newCursorPosition)) {
            return false;
        }
        updateText();
        return true;
    }

    @Override
    public boolean deleteSurroundingText(int beforeLength, int afterLength) {
        if (Build.VERSION.SDK_INT <= 29 /* Android 10.0 (Q) */) {
            // Workaround to capture backspace key. Ref: http://stackoverflow.com/questions>/14560344/android-backspace-in-webview-baseinputconnection
            // and https://bugzilla.libsdl.org/show_bug.cgi?id=2265
            if (beforeLength > 0 && afterLength == 0) {
                // backspace(s)
                while (beforeLength-- > 0) {
                    nativeGenerateScancodeForUnichar('\b');
                }
                return true;
           }
        }

        if (!super.deleteSurroundingText(beforeLength, afterLength)) {
            return false;
        }
        updateText();
        return true;
    }

    /* nfs3hp: some keyboards delete by code points. */
    @Override
    public boolean deleteSurroundingTextInCodePoints(int beforeLength, int afterLength) {
        if (!super.deleteSurroundingTextInCodePoints(beforeLength, afterLength)) {
            return false;
        }
        updateText();
        return true;
    }

    /* nfs3hp: the text as the game can take it: its fonts' characters, a byte each (Latin-1), and Return.  The
     * quotes, dashes and dots a phone's keyboard sets in their place become the plain ones; anything else, an
     * emoji or another alphabet, is left out here, so that the backspaces below count only what was sent. */
    private static String typedText(CharSequence text) {
        StringBuilder typed = new StringBuilder();
        for (int i = 0; i < text.length(); ++i) {
            char c = text.charAt(i);
            switch (c) {
            case '\u2018': case '\u2019': case '\u201a': case '\u2032': typed.append('\''); break;
            case '\u201c': case '\u201d': case '\u201e': case '\u2033': typed.append('"'); break;
            case '\u2010': case '\u2011': case '\u2013': case '\u2014': case '\u2212': typed.append('-'); break;
            case '\u2026': typed.append("..."); break;
            case '\u00a0': typed.append(' '); break;
            default:
                if (c == '\n' || (c >= 0x20 && c < 0x7f) || (c > 0xa0 && c <= 0xff)) {
                    typed.append(c);
                }
            }
        }
        return typed.toString();
    }

    /* nfs3hp: the line has been entered and the game starts an empty one: so does this side, or the keyboard would
     * go on correcting words that are no longer there. */
    private void lineEntered() {
        final Editable content = getEditable();
        if (content != null) {
            content.clear();
        }
        mCommittedText = "";
    }

    /* nfs3hp: what was typed since the last time, and before it the backspaces for what is gone.  SDL's own sends
     * the whole of it after its keys, Return's among them, and the whole as one text of any characters. */
    protected void updateText() {
        final Editable content = getEditable();
        if (content == null) {
            return;
        }

        final String text = typedText(content);
        final int compareLength = Math.min(text.length(), mCommittedText.length());
        int matchLength = 0;
        while (matchLength < compareLength && mCommittedText.charAt(matchLength) == text.charAt(matchLength)) {
            ++matchLength;
        }
        for (int gone = matchLength; gone < mCommittedText.length(); ++gone) {
            nativeGenerateScancodeForUnichar('\b');
        }
        mCommittedText = text;

        for (int from = matchLength; from < text.length(); ) {
            int end = text.indexOf('\n', from);
            final boolean entered = end >= 0;
            if (!entered) {
                end = text.length();
            }
            if (end > from) {
                final String typed = text.substring(from, end);
                if (!SDLActivity.dispatchingKeyEvent()) {
                    for (int i = 0; i < typed.length(); ++i) {
                        /* Higher code points don't generate simulated scancodes */
                        if (typed.charAt(i) < 128) {
                            nativeGenerateScancodeForUnichar(typed.charAt(i));
                        }
                    }
                }
                SDLInputConnection.nativeCommitText(typed, 0);
            }
            if (entered) {
                if (!SDLActivity.onNativeSoftReturnKey()) {
                    nativeGenerateScancodeForUnichar('\n');
                }
                lineEntered();
                return;
            }
            from = end;
        }
    }

    public static native void nativeCommitText(String text, int newCursorPosition);

    public static native void nativeGenerateScancodeForUnichar(char c);
}

