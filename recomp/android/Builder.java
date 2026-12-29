package recomp.rugrats;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.content.Context;
import android.content.DialogInterface;
import android.content.Intent;
import android.content.res.ColorStateList;
import android.database.Cursor;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.graphics.drawable.ClipDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.InsetDrawable;
import android.graphics.drawable.LayerDrawable;
import android.graphics.drawable.RippleDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.text.TextUtils;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.text.SimpleDateFormat;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;
import org.json.JSONArray;
import org.json.JSONObject;

/* The app (recomp/tools/make_installer.py packs it): a list of games, and a page for each with Install / Play, its settings,
   saves and build log. It builds a game on the phone from the user's own disc, so the APK carries no game code.
   The games come from assets/games.json (written by make_installer.py from tools/games.py, regions.txt and launcher.py's
   settings table). Each has its folders: Search for Reptar the app's own (files/, Android/data/recomp.rugrats/files), as
   before there was a second game; any other <id>/ in both. In the first libmain.so, in the second the disc copy
   (<file>.bin), <file>.ini, saves/ and the logs.
   Install: asks for the disc image (system file picker), copies it to <file>.bin.new, then
     1. unpacks our sources (assets/src.zip: runtime, studio, compiled shaders, SDL headers, tagsites.txt, regions.txt) to
        files/src and the C headers + crt objects (assets/sys.zip) to files/sys, when the APK is newer than the last unpack;
     2. recompiles the disc to files/src/gen with librecomp_exe.so (= recomp/tools/recomp.c, checks the SHA1); for a
        European disc it also writes gen/runtime, our runtime with the addresses moved to that game, which is compiled
        instead of src/runtime; gen/flags.txt has the game's and disc's compiler flags;
     3. compiles gen (-O1) + runtime (-O2) with the carried clang (libclang_exe.so, Termux's clang) on every core;
        clang's two big libraries (libLLVM.so, libclang-cpp.so: ~200 MB) ship compressed in assets/llvm.zip (APK
        ~85 MB instead of ~210 MB), are unpacked to files/llvm for the build and removed after it;
     4. links the game's libmain.so with lld.
   Play starts Game (SDL's activity loading that library) in the process ":game". One game runs at a time: playing another
   one ends that process first (after asking), and so does playing a game that was built again or got saves imported since
   it started. After an app update a game must be built again ("Update").
   "Change disc" replaces <file>.bin only once the game is built from the new one. A disc that fails a check is kept
   (<file>.bin.unrecognised); only the user's own Uninstall deletes it.
   One build at a time (busy, job): reopening the app during a build shows that build (log and status are kept in statics
   and drawn by whichever Builder is on screen, ui). Android freezes the app while it is in the background, so a copy or
   build also runs BuildService (a foreground service; no notification permission is asked for, so Android lists it under
   the quick settings' active apps), which keeps it going while the user is in another app.
   Saves: export = the game's saves/ files (memory card card1.mcd, quick saves <file>_slotN.state) + its ini into one .zip
   the user places with the system picker; import = such a .zip, or a bare 128 KB memory card .mcd (PC build, emulators).
   Before an import overwrites anything, the current files are copied to saves/before-import-<date>/ (never deleted).
   Extras: "game" = <id> opens that game's page (the icon's shortcuts); for tests also "play" / "rebuild" = true, and
   "env" is passed on to the game (see Game.java). */
public class Builder extends Activity {
    static final int PICK = 1, EXPORT = 2, IMPORT = 3;
    /* look: the PC launcher's dark theme with its purple accent (launcher.py C = {...}) */
    static final int BG = 0xff17151c, CARD = 0xff1d1a24, FIELD = 0xff25222d, LINE = 0xff322e3b, TEXT = 0xfff0edf6,
        MUTED = 0xffaba5b8, LOGTXT = 0xffb9b3c6, ACCENT = 0xff7a48e6, OFF = 0xff777085, SOFT = 0xffbda6ff, ERR = 0xffff9aa8;
    static final int W = ViewGroup.LayoutParams.WRAP_CONTENT, M = ViewGroup.LayoutParams.MATCH_PARENT;
    static final Typeface REGULAR = Typeface.create("sans-serif", Typeface.NORMAL),
        MEDIUM = Typeface.create("sans-serif-medium", Typeface.NORMAL);

    /* ---- the games (assets/games.json) ---- */
    static final class Row {   /* one setting: launcher.py SETTINGS */
        String tab, section, label, sec, key, hint;
        int def;
        int[] val;
        String[] name;
        boolean onOff;
        String text(int v) {
            for (int i = 0; i < val.length; i++) if (val[i] == v) return name[i];
            return String.valueOf(v);
        }
    }

    static final class GameInfo {
        String id, name, title, file, extra, discText, discHint;
        int color;
        boolean ready;                              /* false = "Coming soon" */
        final Set<Long> sizes = new HashSet<>();    /* bytes of each supported disc image */
        final Set<String> skip = new HashSet<>();   /* runtime files that are not part of this game */
        final List<Row> rows = new ArrayList<>();
        File files, ext;
        /* what its page says until the next action: null = its state */
        volatile String msgTitle, msg;
        volatile boolean fail, pick;                /* pick: the disc image here is no good, ask for another */
        final StringBuffer log = new StringBuffer();

        File lib() { return new File(files, "libmain.so"); }
        File disc() { return new File(ext, file + ".bin"); }
        /* a disc just chosen, until the game is built from it (not *.bin: the game takes the .bin in this folder) */
        File newDisc() { return new File(ext, file + ".bin.new"); }
        File partDisc() { return new File(ext, file + ".bin.part"); }
        File badDisc() { return new File(ext, file + ".bin.unrecognised"); }
        File ini() { return new File(ext, file + ".ini"); }
        File savesDir() { File d = new File(ext, "saves"); d.mkdirs(); return d; }
        File imported() { return new File(files, "imported"); }   /* its time = the last import */
        /* built, and not older than this APK (an app update brings new runtime code: build again, when the disc is
           there to build from) */
        boolean built() {
            return lib().exists() && (lib().lastModified() >= apkTime() || !disc().exists());
        }
        long discMax() { long m = 1; for (long n : sizes) m = Math.max(m, n); return m; }
        void say(String t, String d, boolean f) { msgTitle = t; msg = d; fail = f; }
    }
    static final List<GameInfo> games = new ArrayList<>();
    static GameInfo game(String id) {
        for (GameInfo g : games) if (g.ready && g.id.equals(id)) return g;
        return null;
    }
    static long apkTime() { return new File(app.getApplicationInfo().sourceDir).lastModified(); }

    static String[] strings(JSONArray a) throws Exception {
        String[] s = new String[a.length()];
        for (int i = 0; i < s.length; i++) s[i] = a.getString(i);
        return s;
    }

    void loadGames() {
        if (!games.isEmpty()) return;
        try (InputStream in = getAssets().open("games.json")) {
            ByteArrayOutputStream bo = new ByteArrayOutputStream();
            copy(in, bo, Long.MAX_VALUE);
            JSONArray a = new JSONArray(bo.toString("UTF-8"));
            List<GameInfo> l = new ArrayList<>();
            for (int i = 0; i < a.length(); i++) {
                JSONObject o = a.getJSONObject(i);
                GameInfo g = new GameInfo();
                g.id = o.getString("id");
                g.name = o.getString("name");
                g.color = (int) Long.parseLong(o.getString("color"), 16) | 0xff000000;
                g.ready = o.has("file");
                l.add(g);
                if (!g.ready) continue;
                g.title = o.getString("title");
                g.file = o.getString("file");
                g.extra = o.optString("extra", "");
                g.discText = o.getString("disc_text");
                g.discHint = o.getString("disc_hint");
                JSONArray z = o.getJSONArray("sizes");
                for (int k = 0; k < z.length(); k++) g.sizes.add(z.getLong(k));
                g.skip.addAll(Arrays.asList(strings(o.getJSONArray("skip"))));
                JSONArray r = o.getJSONArray("settings");
                for (int k = 0; k < r.length(); k++) {
                    JSONObject s = r.getJSONObject(k);
                    Row w = new Row();
                    w.tab = s.getString("tab"); w.section = s.getString("section"); w.label = s.getString("label");
                    w.sec = s.getString("sec"); w.key = s.getString("key"); w.hint = s.getString("hint");
                    w.def = s.getInt("def"); w.onOff = s.getBoolean("onoff");
                    w.name = strings(s.getJSONArray("names"));
                    JSONArray v = s.getJSONArray("vals");
                    w.val = new int[v.length()];
                    for (int j = 0; j < w.val.length; j++) w.val[j] = v.getInt(j);
                    g.rows.add(w);
                }
                g.files = Game.dir(getFilesDir(), g.id);
                g.ext = Game.dir(getExternalFilesDir(null), g.id);
                g.files.mkdirs();
                g.ext.mkdirs();
            }
            games.addAll(l);
        } catch (Exception e) { throw new RuntimeException("games.json", e); }
    }

    /* ---- the copy or build that is running ---- */
    static final AtomicBoolean busy = new AtomicBoolean();
    static volatile GameInfo job;             /* whose */
    static Context app;                       /* application context, for the service */
    static volatile Builder ui;               /* the Builder on screen */
    static PrintWriter logf;
    static volatile int stProg = -1;          /* 0-1000, -1 = no bar */
    static volatile String stTitle = "", stDetail = "", stPct = "";
    String nld, ldpath;
    File files;

    void log(final String s) {
        Log.i("phonebuild", s);
        final GameInfo g = job;
        synchronized (Builder.class) {
            if (logf != null) { logf.println(s); logf.flush(); }
            if (g != null) g.log.append(shortPaths(s)).append('\n');
        }
        redraw();
    }

    /* on screen, the app's own folders are shortened (build.log keeps them in full) */
    static String appDir = "";
    static String shortPaths(String s) {
        return appDir.isEmpty() ? s : s.replace(appDir + "/", "").replace(appDir, "");
    }

    /* the log of the last build, also after the app was closed */
    static String logOf(GameInfo g) {
        if (g.log.length() == 0) {
            File f = new File(g.ext, "build.log");
            if (f.exists() && f.length() < 1 << 20) try (InputStream in = new FileInputStream(f)) {
                ByteArrayOutputStream bo = new ByteArrayOutputStream();
                copy(in, bo, 1 << 20);
                return shortPaths(bo.toString("UTF-8"));
            } catch (IOException e) { }
        }
        return g.log.toString();
    }

    /* any thread: the screen shows the present state */
    static void redraw() {
        final Builder u = ui;
        if (u != null) u.runOnUiThread(new Runnable() { public void run() { u.refresh(); } });
    }

    /* any thread: how far the job is */
    void show(String title, String detail, int prog, String pct) {
        stTitle = title; stDetail = detail; stProg = prog; stPct = pct == null ? "" : pct;
        if (busy.get()) BuildService.update(job.name + ": " + title, prog);
        redraw();
    }

    /* UI thread, app on screen (Android allows starting a foreground service only then). false = another job runs */
    boolean beginJob(GameInfo g) {
        if (!busy.compareAndSet(false, true)) return false;
        g.say(null, null, false);
        job = g;
        tab = TAB_LOG;
        synchronized (Builder.class) {
            if (logf != null) logf.close();
            g.log.setLength(0);
            try { logf = new PrintWriter(new FileWriter(new File(g.ext, "build.log"))); } catch (IOException e) { logf = null; }
        }
        BuildService.begin(this);
        return true;
    }
    /* any thread */
    void endJob() {
        busy.set(false);
        BuildService.end(app);
        redraw();
    }

    /* ---- the running game (process ":game", Game.java) ---- */
    static int gamePid() {
        ActivityManager am = (ActivityManager) app.getSystemService(ACTIVITY_SERVICE);
        List<ActivityManager.RunningAppProcessInfo> l = am.getRunningAppProcesses();   /* only this app's own */
        if (l != null) for (ActivityManager.RunningAppProcessInfo p : l)
            if (p.processName.equals(app.getPackageName() + ":game")) return p.pid;
        return 0;
    }
    static File runningFile() { return new File(app.getFilesDir(), "running"); }
    /* the game that is running, or null */
    static GameInfo running() {
        if (gamePid() == 0) return null;
        try (BufferedReader r = new BufferedReader(new FileReader(runningFile()))) {
            String s = r.readLine();
            return s == null ? null : game(s.trim());
        } catch (IOException e) { return null; }
    }
    /* built again or saves imported since it started: it must start anew (an old memory card in its memory would be
       written back over the imported one) */
    static boolean stale(GameInfo g) {
        long t = runningFile().lastModified();
        return g.lib().lastModified() > t || g.imported().lastModified() > t;
    }

    void play(final GameInfo g) {
        final GameInfo r = running();
        if (r != null && r != g) {
            confirm("Close " + r.name + "?", "It is still running, and only one game can run at a time. Anything you "
                + "didn't save in it is lost.", "Close and play", new Runnable() { public void run() { launch(g, true); } });
            return;
        }
        launch(g, r == null || stale(g));
    }

    /* fresh: end the process that runs a game now, if any, and start anew; else go back to the running game */
    void launch(GameInfo g, final boolean fresh) {
        g.say(null, null, false);
        final Intent i = new Intent(this, Game.class).putExtra("game", g.id).putExtra("title", g.title);
        String env = getIntent().getStringExtra("env");
        if (env != null) i.putExtra("env", env);   /* tests */
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        if (!fresh) { startActivity(i); return; }
        i.addFlags(Intent.FLAG_ACTIVITY_CLEAR_TASK);   /* not the old screen with the old game's name in it */
        new Thread(new Runnable() { public void run() {
            endGame();
            runOnUiThread(new Runnable() { public void run() { startActivity(i); } });
        } }).start();
    }

    /* not on the UI thread: waits until it is gone */
    static void endGame() {
        int pid = gamePid();
        if (pid == 0) return;
        android.os.Process.killProcess(pid);
        for (int k = 0; k < 60 && gamePid() == pid; k++) try { Thread.sleep(50); } catch (InterruptedException e) { break; }
    }

    AlertDialog.Builder dialog() { return new AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert); }
    /* in the app's colours */
    void show(AlertDialog.Builder b) {
        AlertDialog d = b.create();
        d.getWindow().setBackgroundDrawable(new InsetDrawable(shape(FIELD, dp(18), LINE, dp(1)), dp(16)));
        d.show();
        for (int k : new int[] { DialogInterface.BUTTON_POSITIVE, DialogInterface.BUTTON_NEGATIVE }) {
            Button x = d.getButton(k);
            if (x != null) { x.setTextColor(SOFT); x.setAllCaps(false); }
        }
    }

    void confirm(String title, String text, String yes, final Runnable then) {
        show(dialog().setTitle(title).setMessage(text)
            .setNegativeButton("Cancel", null)
            .setPositiveButton(yes, new DialogInterface.OnClickListener() { public void onClick(DialogInterface d, int w) { then.run(); } }));
    }

    /* ---- drawing ---- */
    int dp(float v) { return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics())); }

    static GradientDrawable shape(int fill, float radius, int stroke, int strokeW) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(radius);
        if (strokeW > 0) g.setStroke(strokeW, stroke);
        return g;
    }
    /* a touchable surface; the ripple also marks what a gamepad's d-pad has selected */
    static Drawable touch(Drawable d) { return new RippleDrawable(ColorStateList.valueOf(0x50ffffff), d, null); }

    TextView text(float sp, int color, Typeface tf) {
        TextView v = new TextView(this);
        v.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        v.setTextColor(color);
        v.setTypeface(tf);
        v.setIncludeFontPadding(false);
        return v;
    }
    TextView text(float sp, int color, Typeface tf, String s) { TextView v = text(sp, color, tf); v.setText(s); return v; }

    static LinearLayout.LayoutParams lp(int w, int h, int left, int top) {
        LinearLayout.LayoutParams l = new LinearLayout.LayoutParams(w, h);
        l.leftMargin = left;
        l.topMargin = top;
        return l;
    }
    /* room to its right: goes away with a hidden button */
    LinearLayout.LayoutParams gap(LinearLayout.LayoutParams l) { l.rightMargin = dp(10); return l; }
    static LinearLayout.LayoutParams weight(LinearLayout.LayoutParams l, float w) { l.weight = w; return l; }

    LinearLayout box(int orientation) {
        LinearLayout b = new LinearLayout(this);
        b.setOrientation(orientation);
        return b;
    }

    Button button(String s, boolean main, float size, View.OnClickListener c) {
        Button b = new Button(this);
        b.setText(s);
        b.setAllCaps(false);
        b.setSingleLine(true);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, size);
        b.setTypeface(MEDIUM);
        b.setTextColor(main ? 0xffffffff : TEXT);
        b.setStateListAnimator(null);
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setMinHeight(0);
        b.setMinimumHeight(0);
        b.setPadding(dp(main ? 32 : 16), 0, dp(main ? 32 : 16), 0);
        b.setBackground(touch(main ? shape(ACCENT, dp(14), 0, 0) : shape(FIELD, dp(12), LINE, dp(1))));
        b.setOnClickListener(c);
        return b;
    }
    static void enable(View v, boolean on) { v.setEnabled(on); v.setAlpha(on ? 1f : 0.45f); }
    static void vis(View v, boolean on) { v.setVisibility(on ? View.VISIBLE : View.GONE); }

    /* a game's mark: a disc in its colour */
    static final class Disc extends View {
        final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        final int color, back;
        Disc(Context c, int color, int back) { super(c); this.color = color; this.back = back; }
        @Override protected void onDraw(Canvas c) {
            float x = getWidth() / 2f, y = getHeight() / 2f, r = Math.min(x, y);
            p.setStyle(Paint.Style.FILL);
            p.setColor(color); c.drawCircle(x, y, r, p);
            p.setColor(0x30000000); c.drawCircle(x, y, r * 0.42f, p);
            p.setColor(back); c.drawCircle(x, y, r * 0.17f, p);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(r * 0.05f);
            p.setColor(0x38ffffff);
            c.drawArc(x - r * 0.72f, y - r * 0.72f, x + r * 0.72f, y + r * 0.72f, 200, 60, false, p);
            c.drawArc(x - r * 0.72f, y - r * 0.72f, x + r * 0.72f, y + r * 0.72f, 20, 60, false, p);
        }
    }

    static final class Toggle extends View {
        final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        boolean on;
        Toggle(Context c) { super(c); }
        @Override protected void onDraw(Canvas c) {
            float h = getHeight(), w = getWidth(), r = h / 2;
            p.setColor(on ? ACCENT : 0xff47415a);
            c.drawRoundRect(0, 0, w, h, r, r, p);
            p.setColor(0xffffffff);
            c.drawCircle(on ? w - r : r, r, r * 0.72f, p);
        }
    }

    /* ---- the two screens: the list of games (page null), a game's page ---- */
    GameInfo page;
    static final int TAB_SETTINGS = 0, TAB_SAVES = 1, TAB_LOG = 2;
    static final String[] TABS = { "Settings", "Saves", "Build log" };
    int tab, drawnTab = -1;
    TextView title, detail, pct, hint, logView, savesView, savesNote;
    TextView[] cardState;
    Button action, change, remove, close, tabs[];
    View progress;
    ProgressBar bar;
    LinearLayout body;
    ScrollView logScroll;

    /* what the list says under a game's name */
    String state(GameInfo g, GameInfo run) {
        if (!g.ready) return "Coming soon";
        if (busy.get() && job == g) return stPct.isEmpty() ? stTitle : stTitle + "  " + stPct;
        if (run == g) return "Running";
        if (g.built()) return "Ready to play";
        return g.lib().exists() ? "Update needed" : "Not installed";
    }

    void openList() {
        page = null;
        LinearLayout root = box(LinearLayout.VERTICAL);
        root.setBackgroundColor(BG);
        root.setPadding(dp(48), dp(24), dp(48), dp(28));
        ImageView logo = new ImageView(this);   /* the Babygames logo + name (tools/brand.py) */
        logo.setImageResource(getResources().getIdentifier("babygames", "drawable", getPackageName()));
        logo.setScaleType(ImageView.ScaleType.FIT_START);
        logo.setContentDescription("Babygames: Rugrats Recomps");
        root.addView(logo, lp(dp(186), dp(48), 0, 0));
        root.addView(text(22, TEXT, MEDIUM, "Choose a game"), lp(M, W, 0, dp(20)));

        LinearLayout row = box(LinearLayout.HORIZONTAL);
        cardState = new TextView[games.size()];
        for (int i = 0; i < games.size(); i++) {
            final GameInfo g = games.get(i);
            LinearLayout c = box(LinearLayout.VERTICAL);
            c.setGravity(Gravity.CENTER);
            c.setPadding(dp(12), dp(16), dp(12), dp(16));
            Drawable d = shape(CARD, dp(18), LINE, dp(1));
            c.setBackground(g.ready ? touch(d) : d);
            c.addView(new Disc(this, g.color, CARD), lp(dp(84), dp(84), 0, 0));
            TextView n = text(17, TEXT, MEDIUM, g.name);
            n.setGravity(Gravity.CENTER);
            c.addView(n, lp(M, W, 0, dp(18)));
            TextView s = cardState[i] = text(13, MUTED, REGULAR);
            s.setGravity(Gravity.CENTER);
            s.setFontFeatureSettings("tnum");
            c.addView(s, lp(M, W, 0, dp(8)));
            if (g.ready) c.setOnClickListener(new View.OnClickListener() { public void onClick(View v) { openPage(g); } });
            else c.setAlpha(0.5f);
            row.addView(c, weight(lp(0, M, i > 0 ? dp(14) : 0, 0), 1f));
        }
        root.addView(row, weight(lp(M, 0, 0, dp(18)), 1f));
        setContentView(root);
        refresh();
    }

    void openPage(final GameInfo g) {
        if (page != g) tab = busy.get() && job == g ? TAB_LOG : TAB_SETTINGS;
        page = g;
        LinearLayout root = box(LinearLayout.HORIZONTAL);
        root.setBackgroundColor(BG);
        root.setPadding(dp(48), dp(24), dp(32), dp(24));

        /* left: install and play */
        LinearLayout left = box(LinearLayout.VERTICAL);
        left.addView(button("\u2039  All games", false, 14, new View.OnClickListener() { public void onClick(View v) { openList(); } }),
            lp(W, dp(40), 0, 0));
        LinearLayout head = box(LinearLayout.HORIZONTAL);
        head.setGravity(Gravity.CENTER_VERTICAL);
        head.addView(new Disc(this, g.color, BG), lp(dp(40), dp(40), 0, 0));
        TextView name = text(26, TEXT, MEDIUM, g.name);
        name.setSingleLine(true);
        name.setEllipsize(TextUtils.TruncateAt.END);
        head.addView(name, lp(W, W, dp(14), 0));
        left.addView(head, lp(M, W, 0, dp(20)));
        title = text(16, SOFT, MEDIUM);
        left.addView(title, lp(M, W, 0, dp(18)));
        detail = text(14, MUTED, REGULAR);
        detail.setLineSpacing(dp(4), 1f);
        left.addView(detail, lp(M, W, 0, dp(8)));

        LinearLayout prow = box(LinearLayout.HORIZONTAL);
        prow.setGravity(Gravity.CENTER_VERTICAL);
        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        LayerDrawable track = new LayerDrawable(new Drawable[] { shape(FIELD, dp(3), 0, 0),
            new ClipDrawable(shape(ACCENT, dp(3), 0, 0), Gravity.START, ClipDrawable.HORIZONTAL) });
        track.setId(0, android.R.id.background);
        track.setId(1, android.R.id.progress);
        bar.setProgressDrawable(track);
        prow.addView(bar, weight(lp(0, dp(6), 0, 0), 1f));
        pct = text(13, MUTED, MEDIUM);
        pct.setFontFeatureSettings("tnum");
        prow.addView(pct, lp(W, W, dp(16), 0));
        progress = prow;
        left.addView(prow, lp(M, W, 0, dp(20)));

        action = button("", true, 16, new View.OnClickListener() { public void onClick(View v) { mainAction(g); } });
        left.addView(action, lp(W, dp(52), 0, dp(20)));
        hint = text(12, MUTED, REGULAR, g.discHint);
        left.addView(hint, lp(M, W, 0, dp(10)));
        LinearLayout more = box(LinearLayout.HORIZONTAL);
        change = button("Change disc", false, 14, new View.OnClickListener() { public void onClick(View v) { pickFile(PICK); } });
        more.addView(change, gap(lp(W, dp(44), 0, 0)));
        close = button("Close game", false, 14, new View.OnClickListener() { public void onClick(View v) {
            confirm("Close " + g.name + "?", "Anything you didn't save in it is lost.", "Close game", new Runnable() { public void run() {
                new Thread(new Runnable() { public void run() { endGame(); redraw(); } }).start();
            } });
        } });
        more.addView(close, gap(lp(W, dp(44), 0, 0)));
        remove = button("Uninstall", false, 14, new View.OnClickListener() { public void onClick(View v) { uninstall(g); } });
        more.addView(remove, lp(W, dp(44), 0, 0));
        left.addView(more, lp(W, W, 0, dp(14)));
        ScrollView ls = new ScrollView(this);   /* large fonts */
        ls.setVerticalScrollBarEnabled(false);
        ls.addView(left);
        root.addView(ls, weight(lp(0, M, 0, 0), 1f));

        /* right: settings, saves, build log */
        LinearLayout card = box(LinearLayout.VERTICAL);
        card.setBackground(shape(CARD, dp(18), LINE, dp(1)));
        card.setPadding(dp(16), dp(14), dp(12), 0);
        LinearLayout trow = box(LinearLayout.HORIZONTAL);
        tabs = new Button[TABS.length];
        for (int i = 0; i < TABS.length; i++) {
            final int k = i;
            tabs[i] = button(TABS[i], false, 14, new View.OnClickListener() { public void onClick(View v) { tab = k; refresh(); } });
            trow.addView(tabs[i], lp(W, dp(40), i > 0 ? dp(8) : 0, 0));
        }
        card.addView(trow);
        body = box(LinearLayout.VERTICAL);
        card.addView(body, weight(lp(M, 0, 0, dp(12)), 1f));
        root.addView(card, weight(lp(0, M, dp(28), 0), 1.25f));
        setContentView(root);
        drawnTab = -1;
        refresh();
    }

    /* UI thread: bring what is on screen up to date */
    void refresh() {
        final GameInfo run = running();
        if (page == null) {
            for (int i = 0; i < cardState.length; i++) {
                GameInfo g = games.get(i);
                cardState[i].setText(state(g, run));
                cardState[i].setTextColor(busy.get() && job == g || run == g ? SOFT : MUTED);
            }
            return;
        }
        final GameInfo g = page;
        final boolean mine = busy.get() && job == g, isRun = run == g, built = g.built(), lib = g.lib().exists(),
            waiting = g.newDisc().exists(), hasDisc = g.disc().exists() || waiting;
        String t, d, a;
        if (mine) { t = stTitle; d = stDetail; a = null; }
        else if (isRun) { t = "Running"; d = stale(g) ? "It was started before your last change here: Play starts it again."
                              : "Settings you change here apply the next time it starts."; a = stale(g) ? "Play" : "Resume"; }
        else if (built) { t = "Ready to play"; d = "It is installed on this phone. Have fun!"; a = "Play"; }
        else if (lib) { t = "Update needed"; d = "The app has a newer version of the game. It is built again from your disc copy, "
                              + "which takes about a minute. Saves and settings stay."; a = "Update"; }
        else if (hasDisc && !g.pick) { t = "Not installed"; d = "Your disc image is already here. Building the game takes about a minute."; a = "Install"; }
        else { t = "Not installed"; d = g.discText; a = "Install"; }
        if (!mine && g.msg != null) { t = g.msgTitle; d = g.msg; }
        final boolean other = busy.get() && !mine;
        if (other && !built) d = job.name + " is being installed. Wait until it is done.";
        title.setText(t);
        title.setTextColor(!mine && g.fail ? ERR : SOFT);
        detail.setText(d);
        vis(progress, mine && stProg >= 0);
        if (mine && stProg >= 0) bar.setProgress(stProg, true);
        pct.setText(stPct);
        vis(action, a != null);
        if (a != null) action.setText(a);
        enable(action, built || !other);
        vis(hint, a != null && a.equals("Install") && (!hasDisc || g.pick));
        vis(change, lib && !mine && g.sizes.size() > 1);
        enable(change, !other);
        vis(close, isRun);
        vis(remove, !mine && !isRun && (lib || hasDisc));
        enable(remove, !other);

        if (drawnTab != tab) {
            drawnTab = tab;
            for (int i = 0; i < tabs.length; i++) {
                tabs[i].setTextColor(i == tab ? 0xffffffff : MUTED);
                tabs[i].setBackground(touch(i == tab ? shape(0xff3d2a70, dp(12), 0, 0) : shape(CARD, dp(12), 0, 0)));
            }
            body.removeAllViews();
            if (tab == TAB_SETTINGS) settingsTab(g); else if (tab == TAB_SAVES) savesTab(g); else logTab();
        }
        if (tab == TAB_SAVES) savesView.setText(savesList(g));
        if (tab == TAB_LOG) {
            String l = logOf(g);
            logView.setTextColor(l.isEmpty() ? OFF : LOGTXT);
            logView.setText(l.isEmpty() ? "Each step of the build is listed here." : l);
            logScroll.post(new Runnable() { public void run() { logScroll.fullScroll(View.FOCUS_DOWN); } });
        }
    }

    ScrollView scroller(View v) {
        ScrollView s = new ScrollView(this);
        s.setOverScrollMode(View.OVER_SCROLL_NEVER);
        s.addView(v);
        body.addView(s, weight(lp(M, 0, 0, 0), 1f));
        return s;
    }

    void logTab() {
        logView = text(11.5f, LOGTXT, Typeface.MONOSPACE);
        logView.setLineSpacing(dp(3), 1f);
        logView.setPadding(dp(4), 0, dp(8), dp(12));
        logScroll = scroller(logView);
        logScroll.setVerticalScrollBarEnabled(false);
        logScroll.setFocusable(false);   /* it scrolls by itself; the d-pad goes past it */
    }

    void savesTab(final GameInfo g) {
        LinearLayout l = box(LinearLayout.VERTICAL);
        l.setPadding(dp(4), dp(4), dp(8), dp(12));
        savesView = text(13, LOGTXT, Typeface.MONOSPACE);
        savesView.setLineSpacing(dp(4), 1f);
        l.addView(savesView);
        LinearLayout r = box(LinearLayout.HORIZONTAL);
        r.addView(button("Export", false, 14, new View.OnClickListener() { public void onClick(View v) { exportSaves(g); } }), lp(W, dp(44), 0, 0));
        r.addView(button("Import", false, 14, new View.OnClickListener() { public void onClick(View v) { pickFile(IMPORT); } }), lp(W, dp(44), dp(10), 0));
        l.addView(r, lp(W, W, 0, dp(18)));
        savesNote = text(13, MUTED, REGULAR, SAVES_TEXT);
        savesNote.setLineSpacing(dp(4), 1f);
        l.addView(savesNote, lp(M, W, 0, dp(14)));
        scroller(l);
    }

    void settingsTab(final GameInfo g) {
        final Map<String, String> ini = readIni(g);
        LinearLayout l = box(LinearLayout.VERTICAL);
        l.setPadding(0, 0, dp(4), dp(12));
        String last = "";
        for (final Row r : g.rows) {
            String h = r.tab + (r.section.isEmpty() ? "" : "  \u00b7  " + r.section);
            if (!r.tab.equals(last) || !r.section.isEmpty()) {
                TextView t = text(12, SOFT, MEDIUM, h.toUpperCase(Locale.ROOT));
                t.setLetterSpacing(0.08f);
                l.addView(t, lp(M, W, dp(8), last.isEmpty() ? dp(4) : dp(18)));
            }
            last = r.tab;
            LinearLayout row = box(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(dp(8), dp(10), dp(8), dp(10));
            row.setBackground(touch(shape(CARD, dp(10), 0, 0)));
            LinearLayout words = box(LinearLayout.VERTICAL);
            words.addView(text(14.5f, TEXT, MEDIUM, r.label));
            TextView hn = text(12, MUTED, REGULAR, r.hint);
            hn.setLineSpacing(dp(2), 1f);
            hn.setMaxLines(3);   /* some are long: holding the row shows all of it */
            hn.setEllipsize(TextUtils.TruncateAt.END);
            words.addView(hn, lp(M, W, 0, dp(4)));
            row.addView(words, weight(lp(0, W, 0, 0), 1f));
            final Toggle tg = r.onOff ? new Toggle(this) : null;
            final TextView val = text(14, SOFT, MEDIUM);
            val.setGravity(Gravity.END);
            if (r.onOff) row.addView(tg, lp(dp(44), dp(24), dp(16), 0));
            else row.addView(val, lp(dp(116), W, dp(12), 0));
            final int[] cur = { iniInt(ini, r) };
            final Runnable draw = new Runnable() { public void run() {
                if (tg != null) { tg.on = cur[0] == r.val[1]; tg.invalidate(); tg.setContentDescription(r.text(cur[0])); }
                else val.setText(r.text(cur[0]));
            } };
            draw.run();
            row.setOnClickListener(new View.OnClickListener() { public void onClick(View v) {
                if (r.onOff) { set(g, r, cur, cur[0] == r.val[1] ? r.val[0] : r.val[1]); draw.run(); return; }
                int at = -1;
                for (int i = 0; i < r.val.length; i++) if (r.val[i] == cur[0]) at = i;
                show(dialog().setTitle(r.label)
                    .setSingleChoiceItems(r.name, at, new DialogInterface.OnClickListener() { public void onClick(DialogInterface d, int i) {
                        set(g, r, cur, r.val[i]);
                        draw.run();
                        d.dismiss();
                    } }).setNegativeButton("Cancel", null));
            } });
            row.setOnLongClickListener(new View.OnLongClickListener() { public boolean onLongClick(View v) {
                show(dialog().setTitle(r.label)
                    .setMessage(r.hint).setPositiveButton("OK", null));
                return true;
            } });
            l.addView(row, lp(M, W, 0, dp(2)));
        }
        scroller(l);
    }

    /* ---- the game's ini (host_common.c reads and writes it the same way) ---- */
    static List<String> iniLines(GameInfo g) {
        List<String> l = new ArrayList<>();
        try (BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(g.ini()), "ISO-8859-1"))) {   /* any byte comes back as it was */
            for (String s; (s = r.readLine()) != null; ) l.add(s);
        } catch (IOException e) { }
        return l;
    }
    static String section(String line) {
        String s = line.trim();
        int e = s.indexOf(']');
        return s.startsWith("[") && e > 0 ? s.substring(1, e).trim().toLowerCase(Locale.ROOT) : null;
    }
    static String iniKey(String line) {
        String s = line.trim();
        int e = s.indexOf('=');
        return s.startsWith(";") || e < 0 ? null : s.substring(0, e).trim().toLowerCase(Locale.ROOT);
    }
    static Map<String, String> readIni(GameInfo g) {
        Map<String, String> m = new HashMap<>();
        String sec = "";
        for (String s : iniLines(g)) {
            String n = section(s), k = iniKey(s);
            if (n != null) sec = n;
            else if (k != null && !m.containsKey(sec + "." + k)) m.put(sec + "." + k, s.substring(s.indexOf('=') + 1).trim());   /* the first one counts */
        }
        return m;
    }
    static int iniInt(Map<String, String> m, Row r) {
        String s = m.get(r.sec + "." + r.key);
        if (s == null || s.isEmpty()) return r.def;
        java.util.regex.Matcher x = java.util.regex.Pattern.compile("[-+]?\\d{1,9}").matcher(s);
        return x.lookingAt() ? Integer.parseInt(x.group()) : 0;
    }
    void set(GameInfo g, Row r, int[] cur, int v) {
        List<String> l = iniLines(g);
        String sec = "", want = r.key + "=" + v;
        int at = -1, end = -1;   /* the key's line; behind the last line of its section */
        for (int i = 0; i < l.size() && at < 0; i++) {
            String n = section(l.get(i));
            if (n != null) sec = n;
            if (!sec.equals(r.sec)) continue;
            if (r.key.equals(iniKey(l.get(i)))) at = i;
            if (!l.get(i).trim().isEmpty()) end = i + 1;
        }
        if (at >= 0) l.set(at, want);
        else if (end >= 0) l.add(end, want);
        else { if (!l.isEmpty()) l.add(""); l.add("[" + r.sec + "]"); l.add(want); }
        File tmp = new File(g.ext, g.file + ".ini.tmp");
        try {
            try (Writer w = new OutputStreamWriter(new FileOutputStream(tmp), "ISO-8859-1")) { for (String s : l) w.write(s + "\n"); }
            if (!tmp.renameTo(g.ini())) throw new IOException("rename failed");
            cur[0] = v;
        } catch (IOException e) {
            tmp.delete();
            g.say("Couldn't save that setting", "Android reported: " + e.getMessage(), true);
            refresh();
        }
    }

    /* ---- the activity ---- */
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        getWindow().getDecorView().setBackgroundColor(BG);
        /* the app draws behind the navigation bar (Android 15+): keep the screens clear of it */
        findViewById(android.R.id.content).setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener() {
            @SuppressWarnings("deprecation")
            public WindowInsets onApplyWindowInsets(View v, WindowInsets w) {
                v.setPadding(0, 0, w.getSystemWindowInsetRight(), w.getSystemWindowInsetBottom());
                return w;
            }
        });
        app = getApplicationContext();
        files = getFilesDir();
        appDir = files.getParent();   /* /data/user/0/recomp.rugrats */
        loadGames();
        ui = this;
        GameInfo g = b != null ? game(b.getString("page", "")) : null;
        if (g != null) { openPage(g); tab = b.getInt("tab"); refresh(); } else openList();
        if (b == null) follow(getIntent());
    }

    @Override protected void onSaveInstanceState(Bundle b) {   /* the file picker may push the app out of memory */
        super.onSaveInstanceState(b);
        if (page != null) { b.putString("page", page.id); b.putInt("tab", tab); }
    }

    @Override protected void onNewIntent(Intent i) {   /* singleTask: the icon's shortcuts while the app is open */
        super.onNewIntent(i);
        setIntent(i);
        follow(i);
    }

    void follow(Intent i) {
        GameInfo g = game(String.valueOf(i.getStringExtra("game")));
        if (g == null) return;
        openPage(g);
        if (i.getBooleanExtra("rebuild", false)) startBuild(g);
        else if (i.getBooleanExtra("play", false)) mainAction(g);
    }

    @Override protected void onResume() {
        super.onResume();
        ui = this;
        refresh();
        getWindow().getDecorView().postDelayed(new Runnable() { public void run() { if (ui == Builder.this) refresh(); } }, 1000);   /* a game that just quit is gone by then */
    }

    @Override protected void onDestroy() {
        if (ui == this) ui = null;
        super.onDestroy();
    }

    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() {
        if (page != null) openList(); else super.onBackPressed();
    }

    /* the big button */
    void mainAction(GameInfo g) {
        if (busy.get() && job == g) return;
        if (g.built()) play(g);
        else if (!g.pick && (g.disc().exists() || g.newDisc().exists())) startBuild(g);
        else pickFile(PICK);
    }

    void pickFile(int req) {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, req);
    }

    void uninstall(final GameInfo g) {
        final File[] l = { g.lib(), g.disc(), g.newDisc(), g.partDisc(), g.badDisc() };
        long n = 0;
        for (File f : l) n += f.length();
        confirm("Uninstall " + g.name + "?", "The built game and the app's own copy of the disc image are deleted ("
            + n / 1000000 + " MB). Your saves and settings stay, and the disc image you picked it from is not touched.", "Uninstall",
            new Runnable() { public void run() {
                if (busy.get()) return;
                for (File f : l) f.delete();
                delTree(new File(files, "src/gen"));   /* the last build's C code */
                g.pick = false;
                g.say(null, null, false);
                refresh();
            } });
    }

    void startBuild(final GameInfo g) {
        if (!beginJob(g)) return;
        new Thread(new Runnable() { public void run() { runBuild(g); } }).start();
    }

    static final String BUILDING = "Your disc is translated to C and compiled on this phone. This takes about a minute; "
        + "you can use other apps in the meantime.";

    /* on a worker thread, with busy set; clears it */
    void runBuild(GameInfo g) {
        show("Building", BUILDING, -1, null);
        boolean ok = false;
        badDisc = false;
        try { ok = build(g); } catch (Throwable t) { log("CRASH " + t); }
        log(ok ? "BUILD OK" : "BUILD FAILED");
        g.pick = badDisc;
        if (badDisc) g.say("This disc image doesn't match", "It is not a disc of " + g.name + " this app knows, or the image is "
            + "damaged. The copy was kept in the app's folder; choose another .bin file.", true);
        else if (!ok) g.say("The build didn't finish", "The log shows what went wrong. Nothing was lost: you can try again.", true);
        final Builder u = ui;
        if (ok && u != null) u.runOnUiThread(new Runnable() { public void run() { if (u.tab == TAB_LOG) u.tab = TAB_SETTINGS; } });
        endJob();
    }

    @Override protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        final GameInfo g = page;
        if (res != RESULT_OK || data == null || data.getData() == null || g == null) return;
        if (req == EXPORT) writeExport(g, data.getData());
        else if (req == IMPORT) importSaves(g, data.getData());
        else if (req == PICK) copyDisc(g, data.getData());
    }

    /* a picked file's name and size ("" / -1 = unknown) */
    Object[] about(Uri u) {
        String name = "";
        long size = -1;
        try (Cursor c = getContentResolver().query(u, null, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int ni = c.getColumnIndex(OpenableColumns.DISPLAY_NAME), si = c.getColumnIndex(OpenableColumns.SIZE);
                if (ni >= 0 && !c.isNull(ni)) name = c.getString(ni);
                if (si >= 0 && !c.isNull(si)) size = c.getLong(si);
            }
        } catch (Exception e) { }
        return new Object[] { name, size };
    }

    void refuse(GameInfo g, String t, String d) { g.say(t, d, true); refresh(); }

    void copyDisc(final GameInfo g, final Uri u) {
        Object[] a = about(u);
        String name = (String) a[0];
        final long size = (Long) a[1];
        if (name.toLowerCase(Locale.ROOT).endsWith(".cue")) {
            refuse(g, "Choose the .bin file", "That is the .cue file. The disc image is the .bin file next to it.");
            return;
        }
        if (size >= 0 && !g.sizes.contains(size)) {
            for (GameInfo o : games) if (o != g && o.sizes.contains(size)) {
                refuse(g, "That looks like " + o.name, "Go back to the list and choose " + o.name + " to install it, or pick "
                    + "your " + g.name + " disc image here.");
                return;
            }
            refuse(g, "This file doesn't match", "It has " + size + " bytes, and no disc image of " + g.name + " has that size. "
                + "Choose the .bin file of your disc.");
            return;
        }
        if (!beginJob(g)) return;
        log("picked " + name + " (" + size + " bytes)");
        final long total = size > 0 ? size : g.discMax();
        final String what = "The disc image is copied into the app's folder.";
        show("Copying your disc", what, 0, "0%");
        new Thread(new Runnable() { public void run() {
            File part = g.partDisc();
            long n = 0, t0 = System.nanoTime();
            try (InputStream in = getContentResolver().openInputStream(u); OutputStream o = new FileOutputStream(part)) {
                byte[] buf = new byte[1 << 20];
                int k, last = -1;
                while ((k = in.read(buf)) > 0) {
                    o.write(buf, 0, k);
                    n += k;
                    int p = (int) Math.min(1000, n * 1000 / total);
                    if (p != last) { last = p; show("Copying your disc", what, p, p / 10 + "%"); }
                }
            } catch (Exception e) {
                part.delete();
                log("copy failed: " + e);
                g.say("Couldn't read that file", "Android reported: " + e.getMessage() + ". Check the free space and choose it again.", true);
                endJob();
                return;
            }
            log("copied " + n + " bytes in " + (System.nanoTime() - t0) / 1000000 + " ms");
            if (!g.sizes.contains(n)) {
                g.say("This file doesn't match", "No disc image of " + g.name + " has that size. Choose the .bin file.", true);
                endJob();
                return;
            }
            if (!part.renameTo(g.newDisc())) {
                g.say("Couldn't save the disc image", "The copy could not be put in the app's folder. Check the free space and try again.", true);
                endJob();
                return;
            }
            runBuild(g);   /* busy stays set: no second build can start in between */
        } }).start();
    }

    volatile boolean badDisc;

    /* ---- saves: export / import ---- */
    static final String SAVES_TEXT = "Export puts your memory card, quick saves and settings in one .zip file wherever you choose. "
        + "Import reads such a file, or a memory card (.mcd) from the PC version or an emulator.";

    static boolean saveName(String n) {
        return n.matches("[A-Za-z0-9_.\\-]{1,64}") && (n.endsWith(".mcd") || n.endsWith(".state"));
    }

    static List<File> saveFiles(GameInfo g) {
        List<File> l = new ArrayList<>();
        File[] k = g.savesDir().listFiles();
        if (k != null) for (File f : k) if (f.isFile() && saveName(f.getName())) l.add(f);
        Collections.sort(l);
        return l;
    }

    static String savesList(GameInfo g) {
        SimpleDateFormat df = new SimpleDateFormat("d MMM yyyy, HH:mm", Locale.getDefault());
        StringBuilder sb = new StringBuilder();
        for (File f : saveFiles(g)) {
            String n = f.getName();
            String what = n.endsWith(".mcd") ? "Memory card" : n.matches(g.file + "_slot\\d+\\.state")
                ? "Quick save " + n.replaceAll("\\D", "") : n;
            sb.append(String.format(Locale.ROOT, "%-14s %s%n", what, df.format(new Date(f.lastModified()))));
        }
        if (g.ini().exists()) sb.append(String.format(Locale.ROOT, "%-14s %s%n", "Settings", df.format(new Date(g.ini().lastModified()))));
        return sb.length() == 0 ? "No saves yet." : sb.toString().trim();
    }

    /* any thread: the result, under the Export / Import buttons if they are still on screen */
    static void note(final GameInfo g, final String s) {
        Log.i("phonebuild", g.id + ": " + s);
        final Builder u = ui;
        if (u != null) u.runOnUiThread(new Runnable() { public void run() {
            if (u.page != g) return;
            u.tab = TAB_SAVES;
            u.drawnTab = -1;    /* imported settings: every row is read again */
            u.refresh();
            u.savesNote.setText(s);
        } });
    }

    void exportSaves(GameInfo g) {
        Intent i = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("application/zip");
        i.putExtra(Intent.EXTRA_TITLE, g.name + " saves " + new SimpleDateFormat("yyyy-MM-dd", Locale.ROOT).format(new Date()) + ".zip");
        startActivityForResult(i, EXPORT);
    }

    void writeExport(final GameInfo g, final Uri u) {
        new Thread(new Runnable() { public void run() {
            int n = 0;
            try (ZipOutputStream z = new ZipOutputStream(new BufferedOutputStream(getContentResolver().openOutputStream(u)))) {
                for (File f : saveFiles(g)) { zipFile(z, f, "saves/" + f.getName()); n++; }
                if (g.ini().exists()) zipFile(z, g.ini(), g.ini().getName());
            } catch (Exception e) {
                note(g, "Couldn't write the file (" + e.getMessage() + "). Try another place.");
                return;
            }
            note(g, "Exported " + n + (n == 1 ? " save file" : " save files") + " and your settings. Keep the .zip "
                + "somewhere safe; Import reads it back, on this phone or another.");
        } }).start();
    }

    static void zipFile(ZipOutputStream z, File f, String name) throws IOException {
        ZipEntry e = new ZipEntry(name);
        e.setTime(f.lastModified());
        z.putNextEntry(e);
        try (InputStream in = new FileInputStream(f)) { copy(in, z, Long.MAX_VALUE); }
        z.closeEntry();
    }

    static long copy(InputStream in, OutputStream o, long max) throws IOException {
        byte[] buf = new byte[1 << 16];
        long n = 0;
        int k;
        while ((k = in.read(buf)) > 0) {
            n += k;
            if (n > max) throw new IOException("file too large");
            o.write(buf, 0, k);
        }
        return n;
    }

    /* the current saves + settings, copied aside before an import replaces any of them (never deleted) */
    static File backupCurrent(GameInfo g) throws IOException {
        File d = new File(g.savesDir(), "before-import-" + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()));
        List<File> l = saveFiles(g);
        if (g.ini().exists()) l.add(g.ini());
        if (l.isEmpty()) return null;
        d.mkdirs();
        for (File f : l) try (InputStream in = new FileInputStream(f); OutputStream o = new FileOutputStream(new File(d, f.getName()))) { copy(in, o, Long.MAX_VALUE); }
        return d;
    }

    void importSaves(final GameInfo g, final Uri u) {
        Object[] a = about(u);
        final String name = (String) a[0];
        final long size = (Long) a[1];
        new Thread(new Runnable() { public void run() {
            String msg;
            try { msg = doImport(g, u, name, size); }
            catch (Exception e) { msg = "Couldn't read that file (" + e.getMessage() + ")."; }
            note(g, msg);
        } }).start();
    }

    static final int CARD_BYTES = 131072;

    static void touchImported(GameInfo g) throws IOException {
        g.imported().delete();
        new FileOutputStream(g.imported()).close();
    }

    String doImport(GameInfo g, Uri u, String name, long size) throws IOException {
        String low = name.toLowerCase(Locale.ROOT);
        if (low.endsWith(".mcd") || low.endsWith(".mcr") || size == CARD_BYTES) {   /* a bare memory card */
            if (size != CARD_BYTES) return "That isn't a memory card: a card is 128 KB.";
            ByteArrayOutputStream bo = new ByteArrayOutputStream();
            try (InputStream in = getContentResolver().openInputStream(u)) { copy(in, bo, CARD_BYTES); }
            if (bo.size() != CARD_BYTES) return "That isn't a memory card: a card is 128 KB.";
            File back = backupCurrent(g);
            try (OutputStream o = new FileOutputStream(new File(g.savesDir(), "card1.mcd"))) { bo.writeTo(o); }
            touchImported(g);
            return "Memory card imported." + (back != null ? " Your previous saves were kept in saves/" + back.getName() + "." : "");
        }
        /* a .zip from Export: only saves/<card or state> and this game's ini are taken */
        final String ini = g.ini().getName();
        Map<String, byte[]> got = new LinkedHashMap<>();
        GameInfo other = null;
        try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(getContentResolver().openInputStream(u)))) {
            ZipEntry e;
            while ((e = z.getNextEntry()) != null) {
                String n = e.getName();
                /* the games' memory cards have the same name: another game's export must not replace this one's */
                for (GameInfo o : games) if (o.ready && o != g && (n.equals(o.file + ".ini") || n.startsWith("saves/" + o.file + "_slot"))) other = o;
                boolean ok = n.equals(ini) || (n.startsWith("saves/") && saveName(n.substring(6)));
                if (!ok || e.isDirectory()) continue;
                ByteArrayOutputStream bo = new ByteArrayOutputStream();
                copy(z, bo, 64L << 20);
                got.put(n, bo.toByteArray());
            }
        } catch (IOException e) { return "That file isn't a saves .zip from Export, or a memory card (.mcd)."; }
        if (other != null) return "Those are saves of " + other.name + ". Import them on its page. Nothing was changed.";
        if (got.isEmpty()) return "That file has no saves in it. Choose a .zip made by Export, or a memory card (.mcd).";
        File back = backupCurrent(g);
        int n = 0;
        for (Map.Entry<String, byte[]> en : got.entrySet()) {
            String k = en.getKey();
            File dst = k.equals(ini) ? g.ini() : new File(g.savesDir(), k.substring(6));
            try (OutputStream o = new FileOutputStream(dst)) { o.write(en.getValue()); }
            if (!k.equals(ini)) n++;
        }
        touchImported(g);
        return "Imported " + n + (n == 1 ? " save file" : " save files") + (got.containsKey(ini) ? " and your settings." : ".")
            + (back != null ? " Your previous saves were kept in saves/" + back.getName() + "." : "");
    }

    /* ---- the build ---- */
    Object[] run(List<String> cmd) throws Exception {
        ProcessBuilder pb = new ProcessBuilder(cmd).directory(files).redirectErrorStream(true);
        Map<String, String> e = pb.environment();
        e.put("LD_LIBRARY_PATH", ldpath);
        e.put("TMPDIR", getCacheDir().toString());
        Process p = pb.start();
        p.getOutputStream().close();
        ByteArrayOutputStream bo = new ByteArrayOutputStream();
        InputStream in = p.getInputStream();
        byte[] buf = new byte[8192];
        int n;
        while ((n = in.read(buf)) > 0) bo.write(buf, 0, n);
        return new Object[] { p.waitFor(), bo.toString("UTF-8") };
    }

    void unzipAsset(String name, File dst) throws IOException {
        try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(getAssets().open(name), 1 << 16))) {
            ZipEntry e;
            byte[] buf = new byte[1 << 16];
            while ((e = z.getNextEntry()) != null) {
                File f = new File(dst, e.getName());
                if (!f.getCanonicalPath().startsWith(dst.getCanonicalPath())) continue;
                if (e.isDirectory()) { f.mkdirs(); continue; }
                f.getParentFile().mkdirs();
                try (OutputStream o = new FileOutputStream(f)) { int k; while ((k = z.read(buf)) > 0) o.write(buf, 0, k); }
            }
        }
    }

    boolean build(GameInfo g) throws Exception {
        nld = getApplicationInfo().nativeLibraryDir;
        log(g.title);
        log("device " + Build.MANUFACTURER + " " + Build.MODEL + ", Android " + Build.VERSION.RELEASE + ", "
            + Runtime.getRuntime().availableProcessors() + " cores");

        final File sys = new File(files, "sys");
        File stamp = new File(sys, "stamp");
        long apkTime = apkTime();
        if (!stamp.exists() || stamp.lastModified() < apkTime) {
            long t0 = System.nanoTime();
            unzipAsset("sys.zip", sys);
            new FileOutputStream(stamp).close();
            log("headers unpacked in " + (System.nanoTime() - t0) / 1000000 + " ms");
        }
        /* the compiler's big libraries: unpacked for this build only (removed below; the APK keeps them) */
        final File llvm = new File(files, "llvm");
        delTree(llvm);
        long tl = System.nanoTime();
        unzipAsset("llvm.zip", llvm);
        ldpath = llvm + ":" + nld;
        log("compiler unpacked in " + (System.nanoTime() - tl) / 1000000 + " ms");
        try { return buildWith(g, sys, apkTime); } finally { delTree(llvm); }
    }

    static void delTree(File f) {
        File[] k = f.listFiles();
        if (k != null) for (File c : k) delTree(c);
        f.delete();
    }

    boolean buildWith(GameInfo g, File sys, long apkTime) throws Exception {
        File so = g.lib();
        final File src = new File(files, "src");
        File sstamp = new File(src, "stamp");
        if (!sstamp.exists() || sstamp.lastModified() < apkTime) {
            long t0 = System.nanoTime();
            delTree(src);   /* no file of an older app version stays */
            unzipAsset("src.zip", src);
            new FileOutputStream(sstamp).close();
            log("sources unpacked in " + (System.nanoTime() - t0) / 1000000 + " ms");
        }

        /* the game's code: recompiled from the user's disc, never shipped */
        final boolean changed = g.newDisc().exists();
        File disc = changed ? g.newDisc() : g.disc();
        File gen = new File(src, "gen");
        delTree(gen);
        gen.mkdirs();
        long tr = System.nanoTime();
        final String extra = g.extra;   /* "" = Search for Reptar; else the folder with the game's own code, and recomp.c's name for it */
        Object[] rr = run(extra.isEmpty()
            ? Arrays.asList(nld + "/librecomp_exe.so", disc.toString(), gen.toString(), src + "/tagsites.txt", src + "/regions.txt", src + "/runtime")
            : Arrays.asList(nld + "/librecomp_exe.so", disc.toString(), gen.toString(), src + "/" + extra + "/tagsites.txt", extra));
        log(((String) rr[1]).trim());
        log("recompile rc=" + rr[0] + " in " + (System.nanoTime() - tr) / 1000000 + " ms");
        if ((int) rr[0] != 0) {
            badDisc = ((String) rr[1]).contains("SHA1 mismatch");
            if (badDisc && changed) g.newDisc().renameTo(g.badDisc());   /* the disc from before stays in use */
            return false;
        }
        /* a European disc: compile the runtime moved to that game, with its flags */
        final String rt = new File(gen, "runtime").isDirectory() ? "gen/runtime" : "runtime";
        final List<String> flags = new ArrayList<>();
        try (BufferedReader r = new BufferedReader(new FileReader(new File(gen, "flags.txt")))) {
            for (String l; (l = r.readLine()) != null; ) if (!l.trim().isEmpty()) flags.add(l.trim());
        }

        /* compile list (build.py): generated files at -O1 (huge functions), runtime at -O2 */
        List<String[]> js = new ArrayList<>();
        String[] gl = gen.list(); Arrays.sort(gl);
        for (String n : gl) if (n.endsWith(".c")) js.add(new String[] { "-O1", "gen/" + n });
        String[] rl = new File(src, rt).list(); Arrays.sort(rl);
        for (String n : rl) if (n.endsWith(".c") && !g.skip.contains(n)) js.add(new String[] { "-O2", rt + "/" + n });
        if (!extra.isEmpty()) {
            String[] el = new File(src, extra).list(); Arrays.sort(el);
            for (String n : el) if (n.endsWith(".c")) js.add(new String[] { "-O2", extra + "/" + n });
        }
        /* RetroAchievements: rcheevos (src.zip rcheevos/, MIT), as build.py compiles it */
        final boolean ra = new File(src, "rcheevos/include/rc_client.h").isFile();
        if (ra) for (String d : new String[] { "src/api", "src/client", "src/hash", "src/runtime", "src/util" }) {
            String[] cl = new File(src, "rcheevos/" + d).list();
            if (cl == null) continue;
            Arrays.sort(cl);
            for (String n : cl)
                if (n.endsWith(".c")) js.add(new String[] { "-O2", "rcheevos/" + d + "/" + n });
        }
        /* the Recomp Achievements library + cJSON, on top of rcheevos, as build.py: runtime/rla.c (RecompLauncher's
           achievements) and runtime/ra.c (RetroAchievements through its RetroAchievements part) */
        final boolean rla = ra && new File(src, "rl_achievements/include/rl_achievements.h").isFile()
            && new File(src, "cjson/cJSON.c").isFile();
        if (rla) for (String n : new String[] { "rl_achievements/src/rl_achievements.c", "rl_achievements/src/rl_ra.c",
                                                "rl_achievements/src/rl_ra_http.c", "cjson/cJSON.c" })
            js.add(new String[] { "-O2", n });
        show("Building", BUILDING, 0, "0 / " + js.size());
        final File obj = new File(getCacheDir(), "obj");
        if (obj.isDirectory()) for (File f : obj.listFiles()) f.delete();
        obj.mkdirs();
        int nt = Runtime.getRuntime().availableProcessors();
        log("compiling " + js.size() + " files with " + nt + " threads");
        ExecutorService ex = Executors.newFixedThreadPool(nt);
        final AtomicInteger fails = new AtomicInteger(), done = new AtomicInteger();
        final int njobs = js.size();
        final List<String> objs = Collections.synchronizedList(new ArrayList<String>());
        long T0 = System.nanoTime();
        List<Future<?>> fs = new ArrayList<>();
        for (final String[] j : js) {
            fs.add(ex.submit(new Runnable() { public void run() {
                long s = System.nanoTime();
                File f = new File(src, j[1]);
                File o = new File(obj, (j[1].startsWith("rcheevos/") ? "rcv_" : "") + f.getName() + ".o");
                List<String> cmd = new ArrayList<>(Arrays.asList(nld + "/libclang_exe.so",
                    "--target=aarch64-linux-android24", "--sysroot=" + sys, "-resource-dir=" + sys + "/res", "-fPIC",
                    "-std=c11", "-I", src + "/" + rt, "-I", src + "/gen", "-I", src + "/shaders", "-I", src + "/sdlinc",
                    "-w", "-fwrapv", "-fno-strict-aliasing", j[0], "-DPLAT_POSIX", "-pthread", "-DPLAT_NO_D3D11",
                    "-DPLAT_SDLGPU"));
                if (ra) cmd.addAll(Arrays.asList("-DRA_ENABLED", "-DRC_CLIENT_SUPPORTS_HASH", "-DRC_HASH_NO_ENCRYPTED",
                    "-DRC_HASH_NO_ZIP", "-DRA_SDL_HOST", "-I", src + "/rcheevos/include"));
                if (rla) cmd.addAll(Arrays.asList("-DRLA_ENABLED", "-DRL_ACH_WITH_RA", "-I", src + "/rl_achievements/include",
                    "-I", src + "/cjson"));
                if (!extra.isEmpty()) cmd.addAll(Arrays.asList("-I", src + "/" + extra));
                cmd.addAll(flags);
                cmd.addAll(Arrays.asList("-c", f.toString(), "-o", o.toString()));
                try {
                    Object[] rr = Builder.this.run(cmd);
                    if ((int) rr[0] != 0) { fails.incrementAndGet(); log("  " + f.getName() + " FAILED\n" + rr[1]); }
                    else { objs.add(o.toString()); log("  " + f.getName() + " " + (System.nanoTime() - s) / 1000000 + " ms"); }
                } catch (Exception e) { fails.incrementAndGet(); log("  " + f.getName() + " " + e); }
                int k = done.incrementAndGet();
                show("Building", BUILDING, k * 1000 / njobs, k + " / " + njobs);
            } }));
        }
        for (Future<?> f : fs) f.get();
        ex.shutdown();
        log("compile " + (System.nanoTime() - T0) / 1000000 + " ms, " + fails.get() + " failed");
        if (fails.get() > 0) return false;

        long t1 = System.nanoTime();
        Collections.sort(objs);
        File tmp = new File(g.files, "libmain.so.tmp");
        List<String> ld = new ArrayList<>(Arrays.asList(nld + "/liblld_exe.so", "-flavor", "gnu", "-shared",
            "-soname", "libmain.so", "-z", "max-page-size=16384", "-z", "noexecstack", "--hash-style=gnu",
            "--eh-frame-hdr", "--build-id", "-s", "--no-undefined", "-o", tmp.toString(), sys + "/lib/crtbegin_so.o"));
        ld.addAll(objs);
        ld.addAll(Arrays.asList(nld + "/libSDL3.so", "/system/lib64/libandroid.so", "/system/lib64/liblog.so",
            "/system/lib64/libm.so", "/system/lib64/libdl.so", "/system/lib64/libc.so",
            sys + "/lib/libclang_rt.builtins-aarch64-android.a", sys + "/lib/crtend_so.o"));
        Object[] r = run(ld);
        log("link rc=" + r[0] + " in " + (System.nanoTime() - t1) / 1000000 + " ms" + (((String) r[1]).isEmpty() ? "" : "\n" + r[1]));
        if ((int) r[0] != 0) return false;
        if (!tmp.renameTo(so)) { log("rename failed"); return false; }
        if (changed && !g.newDisc().renameTo(g.disc())) { log("rename failed: " + g.newDisc()); return false; }
        log("libmain.so " + so.length() / 1024 + " KB, total " + (System.nanoTime() - T0) / 1000000 + " ms");
        return true;
    }
}
