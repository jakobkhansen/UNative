package dev.unative.shell;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.FileObserver;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.io.ByteArrayOutputStream;
import java.util.ArrayDeque;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Iterator;
import java.util.Map;
import java.util.Set;

// AchievementPopup -- "Achievement unlocked" over the game, in the bottom
// right corner as Steam's overlay shows it on a PC, for every kind of game
// this shell runs.
//
// Whatever runs the game, its Steam stand-in (core/steam) rewrites
// achievements/local.json in the game's internal files the moment an
// achievement unlocks (a temporary name, then a rename). This watches for that
// rename, and pops up each achievement that is new: unlocked now and not in
// game.txt, which the launcher wrote before the launch with everything already
// unlocked. Name and description come from game.txt, the icon from the
// launcher's cached icons (schema.json names the file). Several in a row
// queue, one after another.
//
// Nothing here knows a game or a runtime: GameActivity and NativeGameActivity
// both start one with the game's internal directory.
final class AchievementPopup
{
    private static final String TAG = "UNativeAchievement";
    private static final long SHOW_MS = 4500;
    private static final long FADE_MS = 300;

    private final Activity activity;
    private final File dir;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Set<String> known = new HashSet<>();
    private final Map<String, String[]> texts = new HashMap<>();   // name -> {display, description}
    private final Map<String, String> icons = new HashMap<>();     // name -> icon file
    private final ArrayDeque<String> queue = new ArrayDeque<>();
    private FileObserver observer;
    private boolean showing;

    private AchievementPopup(Activity activity, File gameFiles)
    {
        this.activity = activity;
        this.dir = new File(gameFiles, "achievements");
    }

    /** Starts watching, or returns null for a game the launcher did not prepare for Steam. */
    static AchievementPopup start(Activity activity, File gameFiles)
    {
        AchievementPopup p = new AchievementPopup(activity, gameFiles);
        if (!p.readGameFile()) return null;
        p.readIcons();
        p.known.addAll(p.unlockedNow());
        p.watch();
        return p;
    }

    void stop()
    {
        if (observer != null) observer.stopWatching();
        observer = null;
        main.removeCallbacksAndMessages(null);
    }

    // game.txt: "a <name> <unlocked> <time> <hidden> <display> <description> ..." per achievement.
    private boolean readGameFile()
    {
        String text = read(new File(dir, "game.txt"));
        if (text == null || !text.startsWith("unative-steam\t")) return false;
        for (String line : text.split("\n"))
        {
            String[] f = line.split("\t", -1);
            if (f.length < 7 || !f[0].equals("a")) continue;
            texts.put(f[1], new String[] { f[5], f[6] });
            if (f[2].equals("1")) known.add(f[1]);
        }
        return true;
    }

    private void readIcons()
    {
        try
        {
            String text = read(new File(dir, "schema.json"));
            if (text == null) return;
            JSONArray list = new JSONObject(text).getJSONArray("achievements");
            for (int i = 0; i < list.length(); i++)
            {
                JSONObject a = list.getJSONObject(i);
                String icon = a.optString("icon", "");
                if (!icon.isEmpty()) icons.put(a.getString("name"), icon);
            }
        }
        catch (Exception e)
        {
            android.util.Log.w(TAG, "could not read the achievement icons: " + e);
        }
    }

    private Set<String> unlockedNow()
    {
        Set<String> out = new HashSet<>();
        try
        {
            String text = read(new File(dir, "local.json"));
            if (text == null) return out;
            JSONObject unlocked = new JSONObject(text).optJSONObject("unlocked");
            if (unlocked == null) return out;
            for (Iterator<String> it = unlocked.keys(); it.hasNext(); ) out.add(it.next());
        }
        catch (Exception e)
        {
            android.util.Log.w(TAG, "could not read local.json: " + e);
        }
        return out;
    }

    @SuppressWarnings("deprecation")
    private void watch()
    {
        dir.mkdirs();
        // The String constructor: the File one is API 29.
        observer = new FileObserver(dir.getAbsolutePath(), FileObserver.MOVED_TO | FileObserver.CLOSE_WRITE)
        {
            @Override public void onEvent(int event, String path)
            {
                if ("local.json".equals(path)) changed();
            }
        };
        observer.startWatching();
    }

    // On the observer's thread.
    private void changed()
    {
        Set<String> now = unlockedNow();
        for (String name : now)
        {
            synchronized (known)
            {
                if (!known.add(name)) continue;
            }
            android.util.Log.i(TAG, "unlocked " + name);
            main.post(() -> {
                queue.add(name);
                next();
            });
        }
    }

    private void next()
    {
        if (showing || queue.isEmpty() || activity.isFinishing()) return;
        showing = true;
        View card = card(queue.poll());
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT,
            Gravity.BOTTOM | Gravity.END);
        lp.bottomMargin = dp(16);
        lp.rightMargin = dp(16);
        try
        {
            activity.addContentView(card, lp);
        }
        catch (RuntimeException e)
        {
            android.util.Log.w(TAG, "could not show the achievement: " + e);
            showing = false;
            return;
        }
        card.setAlpha(0f);
        // A fade, not a slide: over a game's SurfaceView the window above it is a hole, and the part of a moving view outside where it started is not redrawn into it.
        card.animate().alpha(1f).setDuration(FADE_MS).start();
        main.postDelayed(() -> card.animate().alpha(0f).setDuration(FADE_MS)
            .withEndAction(() -> {
                if (card.getParent() instanceof android.view.ViewGroup)
                    ((android.view.ViewGroup) card.getParent()).removeView(card);
                showing = false;
                next();
            }).start(), SHOW_MS);
    }

    private View card(String name)
    {
        String[] t = texts.get(name);
        String display = t != null && !t[0].isEmpty() ? t[0] : name;
        String description = t != null ? t[1] : "";

        LinearLayout card = new LinearLayout(activity);
        card.setOrientation(LinearLayout.HORIZONTAL);
        card.setGravity(Gravity.CENTER_VERTICAL);
        card.setPadding(dp(12), dp(10), dp(18), dp(10));
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0xEE1C1618);
        bg.setCornerRadius(dp(12));
        bg.setStroke(dp(1), 0x66A8455A);
        card.setBackground(bg);
        card.setElevation(dp(8));

        Bitmap icon = icon(name);
        if (icon != null)
        {
            ImageView image = new ImageView(activity);
            image.setImageBitmap(icon);
            LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(dp(48), dp(48));
            ilp.rightMargin = dp(12);
            card.addView(image, ilp);
        }

        LinearLayout lines = new LinearLayout(activity);
        lines.setOrientation(LinearLayout.VERTICAL);
        lines.addView(text("ACHIEVEMENT UNLOCKED", 11, 0xFFB5A9AC, true));
        lines.addView(text(display, 16, Color.WHITE, true));
        if (!description.isEmpty()) lines.addView(text(description, 13, 0xFFB5A9AC, false));
        card.addView(lines, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT,
            LinearLayout.LayoutParams.WRAP_CONTENT));
        return card;
    }

    private TextView text(String s, int sp, int color, boolean bold)
    {
        TextView v = new TextView(activity);
        v.setText(s);
        v.setTextColor(color);
        v.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        v.setMaxWidth(dp(360));
        v.setMaxLines(2);
        if (bold) v.setTypeface(Typeface.DEFAULT_BOLD);
        return v;
    }

    private Bitmap icon(String name)
    {
        String file = icons.get(name);
        if (file == null || file.contains("/")) return null;
        File f = new File(new File(dir, "icons"), file);
        return f.isFile() ? BitmapFactory.decodeFile(f.getAbsolutePath()) : null;
    }

    private int dp(int v)
    {
        return Math.round(v * activity.getResources().getDisplayMetrics().density);
    }

    private static String read(File f)
    {
        if (!f.isFile()) return null;
        try (InputStream in = new FileInputStream(f))
        {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            return out.toString("UTF-8");
        }
        catch (Exception e)
        {
            return null;
        }
    }
}
