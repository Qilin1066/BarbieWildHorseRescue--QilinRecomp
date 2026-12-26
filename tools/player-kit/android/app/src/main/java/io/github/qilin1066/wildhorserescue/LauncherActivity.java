package io.github.qilin1066.wildhorserescue;

import android.Manifest;
import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.app.ApplicationExitInfo;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.content.UriPermission;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.graphics.Insets;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.List;

// Import the player's own Xbox disc and build the game on the device.
public final class LauncherActivity extends Activity {
    private static final int IMPORT = 1, EXPORT_LOG = 2, IMPORT_IMAGE = 3, BACK_UP = 4, RESTORE = 5, NOTIFY = 6;
    private static final long STEP = 64L << 20;  // how much is copied between two messages

    // The copy or build under way belongs to the process, not to one activity: Android makes a new activity for
    // some changes (the language, the display's size, a controller connected), which knew nothing of the work and
    // offered to start it again, and the old one crashed the app showing its message. Main thread only.
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static LauncherActivity current;
    private static Thread work;
    private static boolean stoppable, stopping;
    private static CancellationSignal stopSignal;  // Stop, for the app a chosen file is in
    private static boolean shown;                  // the player is looking at this screen
    private static String progress = "", outcome;
    private static String[] unseen;  // a message (title, text) no activity was there to show

    private Button play, stop, choose, chooseImage, log, backUp, restore, remove;
    private ScrollView scroll;
    private TextView status;
    // A picker or the game has been asked for and hasn't covered this screen yet: a second tap opened another.
    private boolean leaving;
    private boolean resumed;

    static File gameFolder(Context context) { return DeviceBuild.importedImage(context, importDestination(context)); }
    private static File importDestination(Context context) {
        File directory = context.getExternalFilesDir(null);
        return new File(directory != null ? directory : context.getFilesDir(), "disc");
    }
    private static boolean complete(File folder) { return new File(folder, "default.xbe").isFile(); }
    private static android.content.SharedPreferences settings(Context context) {
        return context.getSharedPreferences("launcher", MODE_PRIVATE);
    }

    // The Vulkan version the device declares, 0 for none.
    private int vulkanVersion() {
        int version = 0;
        for (FeatureInfo f : getPackageManager().getSystemAvailableFeatures())
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name)) version = Math.max(version, f.version);
        return version;
    }
    private Button button(LinearLayout view, String text, View.OnClickListener pressed) {
        Button button = new Button(this);
        button.setText(Say.it(this, text));
        button.setAllCaps(false);
        button.setOnClickListener(pressed);
        view.addView(button);
        return button;
    }
    // A picker of the system's: a few devices (televisions) have none, which ended the app.
    private void pick(Intent intent, int request) {
        if (leaving) return;
        leaving = true;
        try {
            startActivityForResult(intent, request);
        } catch (ActivityNotFoundException e) {
            leaving = false;
            message("No file picker", "This device has no app to choose files with. Install a file manager that can, then try again.");
        }
    }
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * getResources().getDisplayMetrics().density);
        view.setPadding(pad, pad, pad, pad);
        TextView name = new TextView(this);
        name.setText(getString(R.string.app_name)); name.setTextSize(28);
        name.setTypeface(null, android.graphics.Typeface.BOLD);
        name.setAccessibilityHeading(true); view.addView(name);
        TextView notice = new TextView(this);
        notice.setText(Say.it(this, "Experimental Android build\nAndroid 13+ · ARM64 · Vulkan 1.3"));
        notice.setTextSize(14); notice.setPadding(0, 8, 0, pad); view.addView(notice);
        status = new TextView(this); status.setTextSize(18);
        status.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(status);
        TextView instruction = new TextView(this);
        instruction.setText(Say.it(this, "Choose the folder containing default.xbe and the files from your own USA Xbox disc. "
            + "Or choose its disc image (.iso), which is copied and extracted here: that needs free space for both. "
            + "The game builds on this Android device."));
        instruction.setPadding(0, 8, 0, 12); view.addView(instruction);
        choose = button(view, "Choose game folder", v -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), IMPORT));
        chooseImage = button(view, "Choose disc image", v -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT)
            .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), IMPORT_IMAGE));
        play = button(view, "Play", v -> {
            if (work != null || leaving) return;
            if (!DeviceBuild.ready(this)) { buildGame(); return; }
            leaving = true;
            startGame(80);
        });
        stop = button(view, "Stop", v -> {
            if (work == null || !stoppable || stopping) return;
            stopping = true;
            progress = "Stopping…";
            work.interrupt();
            stopSignal.cancel();
            update();
        });
        button(view, "Setup help", v -> message(getString(R.string.app_name),
            "Import the extracted files or the disc image of your own USA Xbox disc. You can go to another app while it copies and "
            + "builds, but it is quickest with this one open. A build that was stopped goes on where it was. Play it by touch or with a game controller."));
        backUp = button(view, "Back up saves", v -> {
            if (!SaveBackup.exists(SaveBackup.data(getFilesDir()))) { message("No saves yet", "The game has saved nothing on this device."); return; }
            pick(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("application/zip").addCategory(Intent.CATEGORY_OPENABLE)
                .putExtra(Intent.EXTRA_TITLE, SaveBackup.GAME + "-saves.zip"), BACK_UP);
        });
        restore = button(view, "Restore saves", v -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT)
            .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), RESTORE));
        log = button(view, "Save troubleshooting log", v -> {
            if (logs(this).stream().noneMatch(File::isFile)) { message("No log yet", "Build or start the game first."); return; }
            pick(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain").addCategory(Intent.CATEGORY_OPENABLE)
                .putExtra(Intent.EXTRA_TITLE, getString(R.string.qilin_game) + "-troubleshooting.log"), EXPORT_LOG);
        });
        remove = button(view, "Remove the game from this device…", v -> new AlertDialog.Builder(this).setTitle(Say.it(this, "Remove the game?"))
            .setMessage(Say.it(this, "The disc's copy and the build are taken off this device. The saves are kept: "
                + "choose the disc again to play on where you were."))
            .setPositiveButton(Say.it(this, "Remove"), (dialog, which) -> {
                if (gameRunning()) { message("The game is still open", "Quit it first, then remove it."); return; }
                start("Removing the game…", false, "Could not remove the game", null, app -> DeviceBuild.removeGame(app, importDestination(app)));
            })
            .setNegativeButton(Say.it(this, "Cancel"), null).show());
        scroll = new ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        // From Android 15 the screen reaches under the system's bars: the title was under the clock, and the last button
        // under the navigation buttons. (Before, there is nothing left to keep clear of here.)
        scroll.setOnApplyWindowInsetsListener((v, insets) -> {
            Insets bars = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            v.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return WindowInsets.CONSUMED;
        });
        if (Build.VERSION.SDK_INT >= 35) {  // the bars' own icons, white on this light screen
            int dark = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS | WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
            getWindow().getInsetsController().setSystemBarsAppearance(dark, dark);
        }
        current = this;
        update();
        if (unseen != null) {
            String[] text = unseen;
            unseen = null;
            message(text[0], text[1]);
        }
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && getIntent().getBooleanExtra("qilin.selftest", false)) selfTest();
        else tidy();
    }
    @Override protected void onStart() {
        super.onStart();
        shown = true;
        WorkService.seen(this);
    }
    @Override protected void onStop() {
        if (current == this) shown = false;
        super.onStop();
    }
    @Override protected void onResume() {
        super.onResume();
        leaving = false;
        resumed = true;
        update();
        MAIN.postDelayed(this::tellGameExit, 1000);  // (Android notes a process's end a moment after it)
    }
    @Override protected void onPause() {
        play.removeCallbacks(waiting);
        resumed = false;
        super.onPause();
    }
    // A game that has just stopped by itself, said once.
    private void tellGameExit() {
        if (!resumed) return;
        List<ApplicationExitInfo> runs = GameExit.last(this);
        if (runs.isEmpty()) return;
        ApplicationExitInfo run = runs.get(0);
        if (run.getTimestamp() <= settings(this).getLong("exit", 0)) return;
        settings(this).edit().putLong("exit", run.getTimestamp()).apply();
        String text = GameExit.text(run.getReason(), run.getStatus(), run.getImportance());
        if (!text.isEmpty() && System.currentTimeMillis() - run.getTimestamp() < 10 * 60 * 1000) message("The game stopped", text);
    }
    @Override protected void onDestroy() {
        if (current == this) current = null;
        super.onDestroy();
    }

    interface Work {
        void run(Context app) throws Exception;
    }
    // One piece of work at a time, on its own thread; `failure` titles the message if it fails, `done` is said if it
    // doesn't (null: nothing but what the screen then shows).
    private void start(String first, boolean canStop, String failure, String done, Work task) {
        if (work != null) return;
        Context app = getApplicationContext();
        progress = first;
        outcome = null;
        stoppable = canStop;
        stopping = false;
        stopSignal = new CancellationSignal();
        work = new Thread(() -> {
            Exception error = null;
            try {
                task.run(app);
            } catch (Exception e) {
                error = e;
            } catch (OutOfMemoryError e) {
                error = new IOException("The app ran out of memory. Close your other apps, then try again.", e);
            }
            Exception failed = error;
            MAIN.post(() -> finished(app, failure, done, failed));
        }, "launcher-work");
        update();
        scroll.smoothScrollTo(0, 0);  // to its progress and Stop: the button pressed may be a screen below them
        // A copy or a build goes on while the player is in another app (WorkService), and says so.
        if (canStop) {
            if (checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED)
                requestPermissions(new String[] { Manifest.permission.POST_NOTIFICATIONS }, NOTIFY);
            WorkService.begin(app, first);
        }
        work.start();
    }
    private static void finished(Context app, String failure, String done, Exception failed) {
        boolean stopped = stopping;
        work = null;
        stopping = false;
        WorkService.end();
        if (failed != null) android.util.Log.w("QilinLauncher", failure, failed);
        String[] text = failed == null || stopped ? null : new String[] { failure, reason(failed) };
        if (failed == null && !stopped && done != null) outcome = done;
        if (stoppable && !shown && !stopped)
            WorkService.done(app, text != null ? text[0] : app.getString(R.string.app_name), text != null ? text[1] : done);
        if (current == null || current.isFinishing()) {
            if (text != null) unseen = text;
            return;
        }
        current.update();
        if (text != null) current.message(text[0], text[1]);
    }
    private static void say(String value) {
        MAIN.post(() -> {
            if (work == null || stopping) return;
            progress = value;
            WorkService.say(value);
            if (current != null) current.show(value);
        });
    }

    // What is going on, read out by TalkBack when it changes: each new count of a copy's megabytes or a build's files
    // would never let it finish.
    private void show(String english) {
        String text = Say.it(this, english);
        String before = status.getText().toString();
        boolean count = !before.isEmpty() && text.replaceAll("\\d+", "").equals(before.replaceAll("\\d+", ""));
        status.setAccessibilityLiveRegion(count ? View.ACCESSIBILITY_LIVE_REGION_NONE : View.ACCESSIBILITY_LIVE_REGION_POLITE);
        if (!text.equals(before)) status.setText(text);
    }

    private Runnable waiting;  // for the last game's end

    // The game just left takes some seconds to end (its save is written last), and one started in its process
    // meanwhile ended with it: that end is waited for, eight seconds at most.
    private void startGame(int looks) {
        waiting = null;
        if (work != null) { leaving = false; return; }
        play.setEnabled(false);
        if (looks > 0 && gameRunning()) {
            show("The last game is still ending…");
            waiting = () -> startGame(looks - 1);
            play.postDelayed(waiting, 100);
            return;
        }
        startActivity(new Intent(this, GameActivity.class));
    }

    // The files of a chosen folder stay readable while they're copied: Android takes back what a picker gave once this
    // screen is closed (swiped away, say), and the copy going on without it then failed.
    private static void keep(Context app, List<Uri> chosen) {
        for (Uri uri : chosen) {
            try {
                app.getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (SecurityException e) {
                android.util.Log.i("QilinLauncher", "Not kept: " + e.getMessage());  // its app doesn't offer it
            }
        }
    }
    private static void letGo(Context app) {
        for (UriPermission kept : app.getContentResolver().getPersistedUriPermissions())
            app.getContentResolver().releasePersistableUriPermission(kept.getUri(), Intent.FLAG_GRANT_READ_URI_PERMISSION);
    }

    // What an import, a build or a restore Android ended with the app left behind.
    private void tidy() {
        if (work != null) return;
        letGo(this);
        // (A restore the app was closed in the middle of: the saves from before go back.)
        try { SaveBackup.recover(SaveBackup.data(getFilesDir())); }
        catch (IOException e) { message("Could not put the saves back", reason(e)); }
        if (!DeviceBuild.hasLeftovers(this, importDestination(this))) return;
        start("Removing an unfinished copy…", false, "Could not remove an unfinished copy",
            "The last copy or build was cut off when the app was closed. A build goes on where it was; a copy has to be made again.",
            app -> DeviceBuild.removeLeftovers(app, importDestination(app)));
    }
    private void selfTest() {
        start("Self-test…", false, "Self-test", null, app -> {
            String result;
            try {
                DeviceBuild.selfTest(app, LauncherActivity::say);
                result = "SELFTEST OK\n";
            } catch (Exception e) {
                result = "SELFTEST FAILED: " + e + "\n";
            }
            Files.write(DeviceBuild.log(app).toPath(), result.getBytes(StandardCharsets.UTF_8),
                StandardOpenOption.CREATE, StandardOpenOption.APPEND);
            String shown = result.trim();
            MAIN.post(() -> outcome = shown);
        });
    }
    // The game was built here and its disc's copy is on the shared storage, which Android doesn't give now. The app
    // asked for the disc again, as if it had never been there.
    private boolean storageAway() {
        return getExternalFilesDir(null) == null && DeviceBuild.library(this).isFile();
    }
    static final String STORAGE_AWAY = "The device's storage isn't available right now, and the game is on it. If this stays so, restart the device.";
    private void update() {
        boolean busy = work != null;
        for (Button button : new Button[] { choose, chooseImage, log, backUp, restore, remove }) button.setEnabled(!busy);
        stop.setVisibility(busy && stoppable ? View.VISIBLE : View.GONE);
        stop.setEnabled(!stopping);
        // The screen stays on meanwhile: once it is off, Android slows the app and its compilers.
        if (busy) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (busy) { show(progress); play.setEnabled(false); return; }
        int vulkan = vulkanVersion();
        boolean supported = VulkanSupport.enough(vulkan);
        boolean imported = complete(gameFolder(this));
        remove.setVisibility(imported ? View.VISIBLE : View.GONE);
        boolean ready = imported && DeviceBuild.ready(this), away = !imported && storageAway();
        if (away) { choose.setEnabled(false); chooseImage.setEnabled(false); }
        show(!supported ? VulkanSupport.status(vulkan) : outcome != null ? outcome
            : ready ? "Ready to play" : imported ? "Ready to build on this device" : away ? STORAGE_AWAY : "Choose your disc folder to get started");
        choose.setText(Say.it(this, imported ? "Change game folder" : "Choose game folder"));
        play.setText(Say.it(this, ready ? "Play" : "Build game"));
        play.setEnabled(supported && imported);
    }
    private void buildGame() {
        start("Preparing…", true, "Could not build the game", "The game is ready to play.", app -> DeviceBuild.build(app, LauncherActivity::say));
    }
    private void importGame(Uri chosen, Work add) {
        keep(this, List.of(chosen));
        start("Copying the game…", true, "Could not complete the copy", "The game is copied. Next, tap Build game.", app -> {
            try {
                add.run(app);
            } finally {
                letGo(app);
            }
        });
    }
    private static void importFolder(Context app, Uri tree) throws IOException, InterruptedException {
        say("Looking at the chosen folder…");
        // The disc in the chosen folder, or in the one folder inside it that holds default.xbe.
        String root = DocumentTree.discFolder(app.getContentResolver(), tree, DocumentsContract.getTreeDocumentId(tree));
        checkBeforeCopying(app, tree, root);
        DeviceBuild.importImage(app, importDestination(app), "disc.importing", temporary -> {
            DeviceBuild.needSpace(app, temporary.getParentFile(), DocumentTree.size(app.getContentResolver(), tree, root), "The disc's files need");
            DocumentTree.copy(app.getContentResolver(), tree, root, temporary, 0, true, STEP, stopSignal,
                total -> say("Preparing your game… " + (total >> 20) + " MB copied"));
            if (!complete(temporary)) throw new IOException("Choose the extracted Xbox disc folder containing default.xbe.");
            DeviceBuild.checkDisc(app, temporary);
        });
    }
    // The image copied beside the folder it is extracted to (the extractor needs a file it can open by name), then removed.
    private static void importDiscImage(Context app, Uri uri) throws IOException, InterruptedException {
        DeviceBuild.importImage(app, importDestination(app), "disc.importing", temporary -> {
            File image = new File(temporary.getParentFile(), "disc.importing.iso");
            Files.deleteIfExists(image.toPath());  // one a stopped import left
            checkImageBeforeCopying(app, uri);
            try {
                DeviceBuild.needSpace(app, temporary.getParentFile(), DocumentTree.size(app.getContentResolver(), uri), "Copying the disc image here needs");
                DocumentTree.copyFile(app.getContentResolver(), uri, image, STEP, stopSignal,
                    total -> say("Copying the disc image… " + (total >> 20) + " MB copied"));
                say("Extracting the disc image…");
                DeviceBuild.extractDisc(app, image, temporary);
            } finally {
                Files.deleteIfExists(image.toPath());
            }
            if (!complete(temporary))
                throw new IOException("This disc image has no default.xbe, Packages and Video: it isn't the whole disc.");
            DeviceBuild.checkDisc(app, temporary);
        });
    }
    // The same for an image, read where it is: another game's was copied and extracted whole, then refused. One that can't
    // be read a part at a time (some cloud storage), or whose start isn't an Xbox disc's, goes on: the extractor says why.
    private static void checkImageBeforeCopying(Context app, Uri uri) throws IOException, InterruptedException {
        File check = new File(app.getCacheDir(), "disc-check");
        DeviceBuild.clearTree(check.toPath());
        try (android.os.ParcelFileDescriptor file = app.getContentResolver().openFileDescriptor(uri, "r", stopSignal)) {
            if (file == null || file.getStatSize() < 0) return;
            try (java.nio.channels.FileChannel channel = new java.io.FileInputStream(file.getFileDescriptor()).getChannel()) {
                DiscImage disc;
                try {
                    disc = new DiscImage(List.of(channel));
                } catch (DiscImage.NotXboxException e) {
                    return;
                }
                DiscImage.Entry xbe = disc.executable();
                if (xbe == null || xbe.size > 64 << 20) return;
                if (!check.mkdirs()) throw new IOException("Cannot make " + check + ".");
                for (DiscImage.Entry entry : disc.entries)
                    if (entry.folder && entry.path.indexOf('/') < 0 && !new File(check, entry.path).mkdir())
                        throw new IOException("Cannot make " + entry.path + " in " + check + ".");
                disc.copy(xbe, new File(check, "default.xbe").toPath(), copied -> {});
            }
            DeviceBuild.checkDisc(app, check);
        } finally {
            DeviceBuild.clearTree(check.toPath());
        }
    }
    // The disc is checked from its default.xbe before the whole of it (hundreds of MB) is copied:
    // another folder, or another game's disc, is said at once. The check reads default.xbe and
    // that the disc's folders are there, so it is given those (empty) beside a copy of it.
    private static void checkBeforeCopying(Context app, Uri tree, String root) throws IOException, InterruptedException {
        DocumentTree.Entry xbe = null;
        List<String> folders = new ArrayList<>();
        for (DocumentTree.Entry entry : DocumentTree.children(app.getContentResolver(), tree, root, true)) {
            if (entry.folder) folders.add(entry.name);
            else if (entry.name.equalsIgnoreCase("default.xbe")) xbe = entry;
        }
        if (xbe == null) throw new IOException("Choose the extracted Xbox disc folder containing default.xbe.");
        File check = new File(app.getCacheDir(), "disc-check");
        DeviceBuild.clearTree(check.toPath());
        try {
            if (!check.mkdirs()) throw new IOException("Cannot make " + check + ".");
            for (String name : folders)
                if (!new File(check, name).mkdir()) throw new IOException("Cannot make " + name + " in " + check + ".");
            DocumentTree.copyFile(app.getContentResolver(), DocumentsContract.buildDocumentUriUsingTree(tree, xbe.id),
                new File(check, "default.xbe"), STEP, stopSignal, copied -> {});
            DeviceBuild.checkDisc(app, check);
        } finally {
            DeviceBuild.clearTree(check.toPath());
        }
    }

    private void message(String title, String text) {
        // (A copy or build that ends after the player has left the app: a dialog on the closed window ended the app.)
        if (isFinishing() || isDestroyed()) return;
        new AlertDialog.Builder(this).setTitle(Say.it(this, title)).setMessage(Say.it(this, text)).setPositiveButton("OK", null).show();
    }
    // What went wrong, for the player: a full device said as that.
    private static String reason(Exception e) {
        for (Throwable t = e; t != null; t = t.getCause()) {
            String text = String.valueOf(t.getMessage());
            if (text.contains("ENOSPC") || text.contains("No space left") || text.contains("EDQUOT") || text.contains("quota exceeded"))
                return "There isn't enough free space on this device. Free some, then try again.";
        }
        if (LostSource.is(e)) return LostSource.TEXT;
        String text = e.getMessage();
        return text == null || text.isEmpty() ? e.toString() : text;
    }
    // What a report needs, in one file: the build's log, the game's, and the run before's.
    private static List<File> logs(Context app) {
        File data = SaveBackup.data(app.getFilesDir());
        return List.of(DeviceBuild.log(app), new File(data, SaveBackup.GAME + ".log"), new File(data, SaveBackup.GAME + ".old.log"));
    }
    // What a report is asked for first: the app's version, the device, and how the last games ended.
    private static String about(Context app) {
        StringBuilder text = new StringBuilder("==== this device\n");
        try {
            text.append("App ").append(app.getPackageManager().getPackageInfo(app.getPackageName(), 0).versionName).append('\n');
        } catch (PackageManager.NameNotFoundException e) {
            text.append("App version unknown\n");
        }
        ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        app.getSystemService(ActivityManager.class).getMemoryInfo(memory);
        text.append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append(", ").append(Build.SOC_MODEL).append(", Android ")
            .append(Build.VERSION.RELEASE).append(" (").append(Build.VERSION.SDK_INT).append(")\n")
            .append(memory.totalMem >> 20).append(" MB of memory, ").append(memory.availMem >> 20).append(" free; ")
            .append(DeviceBuild.freeSpace(app, app.getFilesDir()) >> 20).append(" MB of storage free\n");
        text.append(DeviceBuild.ready(app) ? "The game is built\n" : complete(gameFolder(app)) ? "The game is not built\n" : "No disc chosen\n");
        for (ApplicationExitInfo run : GameExit.last(app))
            text.append("The game ended ").append(new java.util.Date(run.getTimestamp())).append(": reason ").append(run.getReason())
                .append(", status ").append(run.getStatus()).append(", ").append(run.getDescription()).append('\n');
        return text.append('\n').toString();
    }
    private static void exportLogs(List<File> logs, OutputStream out) throws IOException {
        for (File file : logs) {
            if (!file.isFile()) continue;
            out.write(("==== " + file.getName() + "\n").getBytes(StandardCharsets.UTF_8));
            Files.copy(file.toPath(), out);
            out.write('\n');
        }
    }
    // The chosen file, emptied first ("wt"): one replaced by something shorter kept its old end.
    private static OutputStream openOutput(Context app, Uri uri) throws IOException {
        OutputStream out = app.getContentResolver().openOutputStream(uri, "wt");
        if (out == null) throw new IOException("Cannot write the chosen file.");
        return out;
    }
    private ActivityManager.RunningAppProcessInfo gameProcess() {
        List<ActivityManager.RunningAppProcessInfo> all = getSystemService(ActivityManager.class).getRunningAppProcesses();
        if (all == null) return null;
        for (ActivityManager.RunningAppProcessInfo process : all)
            if (process.processName.endsWith(":game")) return process;
        return null;
    }
    private boolean gameRunning() { return gameProcess() != null; }

    private static InputStream openInput(Context app, Uri uri) throws IOException {
        InputStream in = app.getContentResolver().openInputStream(uri);
        if (in == null) throw new IOException("Cannot open the chosen file.");
        return in;
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        leaving = false;
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        if (work != null) { message("Still busy", "Wait until the current work is done, then choose again."); return; }
        switch (request) {
        case IMPORT:
            importGame(uri, app -> importFolder(app, uri));
            break;
        case IMPORT_IMAGE:
            importGame(uri, app -> importDiscImage(app, uri));
            break;
        case EXPORT_LOG:
            start("Exporting log…", false, "Could not save the log", "The log is saved.", app -> {
                String about = about(app);
                try (OutputStream out = openOutput(app, uri)) { out.write(about.getBytes(StandardCharsets.UTF_8)); exportLogs(logs(app), out); }
            });
            break;
        case BACK_UP:
            start("Backing up your saves…", false, "Could not back up the saves",
                "Your saves are backed up. Keep a copy of the file somewhere other than this device.", app -> {
                // Made here first: a save that can't be read, or no room, would otherwise end the backup after the
                // file chosen, often the last backup, had been emptied for it.
                File made = new File(app.getCacheDir(), "saves.zip");
                try {
                    try (OutputStream out = Files.newOutputStream(made.toPath())) { SaveBackup.write(SaveBackup.data(app.getFilesDir()), out); }
                    try (OutputStream out = openOutput(app, uri)) { Files.copy(made.toPath(), out); }
                } finally {
                    Files.deleteIfExists(made.toPath());
                }
            });
            break;
        case RESTORE:
            new AlertDialog.Builder(this).setTitle(Say.it(this, "Replace the saves on this device?"))
                .setMessage(Say.it(this, "The saves in the file take the place of the ones here. Those are kept until the next restore."))
                .setNegativeButton(Say.it(this, "Cancel"), null)
                .setPositiveButton(Say.it(this, "Restore"), (dialog, which) -> {
                    if (gameRunning()) { message("The game is running", "Leave the game first, then restore your saves."); return; }
                    start("Restoring your saves…", false, "Could not restore the saves",
                        "Your saves are restored. The ones from before are kept until the next restore.", app -> {
                        try (InputStream in = openInput(app, uri)) { SaveBackup.restore(SaveBackup.data(app.getFilesDir()), in); }
                    });
                }).show();
            break;
        default:
            break;
        }
    }
}
