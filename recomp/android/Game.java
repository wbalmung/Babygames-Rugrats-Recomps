package recomp.rugrats;

import android.app.ActivityManager;
import android.content.Intent;
import android.os.Bundle;
import android.system.Os;
import java.io.File;
import java.io.FileOutputStream;
import org.libsdl.app.SDLActivity;

/* SDL's activity, running SDL_main from the libmain.so the Builder made for one game, in the app's private files folder.
   Extra "game" = which one (Builder.GameInfo.id; none = Search for Reptar). It runs in a process of its own (":game",
   manifest): a game never shares its memory with the app's menu or with another game, and ends with its process.
   files/running names the game that process runs, for Builder.
   Test: extra "env" = "NAME=value;NAME=value" sets environment variables first (RUGRATS_TEST and such). */
public class Game extends SDLActivity {
    private String id = "reptar";

    /* a game's folder below the app's: Search for Reptar keeps the top one, as before there was a second game */
    static File dir(File top, String id) { return id.equals("reptar") ? top : new File(top, id); }

    @SuppressWarnings("deprecation")
    @Override protected void onCreate(Bundle b) {
        Intent in = getIntent();
        String g = in.getStringExtra("game"), title = in.getStringExtra("title");
        if (g != null && g.matches("[a-z0-9]{1,16}")) id = g;
        try (FileOutputStream o = new FileOutputStream(new File(getFilesDir(), "running"))) { o.write(id.getBytes("US-ASCII")); }
        catch (Exception e) { }
        File ext = getExternalFilesDir(null);
        if (ext != null) try { Os.setenv("RUGRATS_HOME", dir(ext, id).toString(), true); } catch (Exception e) { }
        String env = in.getStringExtra("env");
        if (env != null) for (String kv : env.split(";")) {
            int i = kv.indexOf('=');
            if (i > 0) try { Os.setenv(kv.substring(0, i), kv.substring(i + 1), true); } catch (Exception e) { }
        }
        if (title != null) setTaskDescription(new ActivityManager.TaskDescription(title));   /* the name in the recent apps */
        super.onCreate(b);
    }
    @Override protected String[] getLibraries() { return new String[] { "SDL3" }; }
    @Override protected String getMainSharedObject() { return new File(dir(getFilesDir(), id), "libmain.so").toString(); }
}
