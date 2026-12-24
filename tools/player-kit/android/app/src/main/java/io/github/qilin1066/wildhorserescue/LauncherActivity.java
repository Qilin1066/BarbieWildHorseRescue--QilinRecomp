package io.github.qilin1066.wildhorserescue;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;

// Import the player's extracted Xbox disc and build the game on the device.
public final class LauncherActivity extends Activity {
    private static final int IMPORT = 1, EXPORT_LOG = 2, IMPORT_IMAGE = 3, BACK_UP = 4, RESTORE = 5;
    private static volatile boolean restoring;  // by this app's process, whichever activity began it
    private Button play, choose, chooseImage, log, backUp, restore;
    private boolean copying, building;
    private TextView status;
    static File gameFolder(Context context) {
        return DeviceBuild.importedImage(context, importDestination(context));
    }
    private static File importDestination(Context context) {
        File directory = context.getExternalFilesDir(null);
        return new File(directory != null ? directory : context.getFilesDir(), "disc");
    }

    private static boolean complete(File folder) {
        return new File(folder, "default.xbe").isFile();
    }
    private boolean hasVulkan13() {
        for (FeatureInfo f : getPackageManager().getSystemAvailableFeatures())
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name) && f.version >= 0x00403000) return true;
        return false;
    }
    private String title() { return getString(R.string.app_name); }
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * getResources().getDisplayMetrics().density);
        view.setPadding(pad, pad, pad, pad);
        TextView name = new TextView(this);
        name.setText(title()); name.setTextSize(28);
        name.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(name);
        TextView notice = new TextView(this);
        notice.setText("Experimental Android build\nAndroid 13+ · ARM64 · Vulkan 1.3");
        notice.setTextSize(14); notice.setPadding(0, 8, 0, pad); view.addView(notice);
        status = new TextView(this); status.setTextSize(18);
        status.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(status);
        TextView instruction = new TextView(this);
        instruction.setText("Choose the folder containing default.xbe and the files from your own USA Xbox disc. "
            + "Or choose its disc image (.iso), which is copied and extracted here: that needs free space for both. "
            + "The game builds on this Android device.");
        instruction.setPadding(0, 8, 0, 12); view.addView(instruction);
        choose = new Button(this); choose.setAllCaps(false); view.addView(choose);
        choose.setOnClickListener(v -> startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), IMPORT));
        chooseImage = new Button(this); chooseImage.setText("Choose disc image"); chooseImage.setAllCaps(false); view.addView(chooseImage);
        chooseImage.setOnClickListener(v -> startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
            .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), IMPORT_IMAGE));
        play = new Button(this); play.setText("Play"); play.setAllCaps(false); view.addView(play);
        play.setOnClickListener(v -> {
            if (DeviceBuild.ready(this)) startActivity(new Intent(this, GameActivity.class));
            else buildGame();
        });
        Button help = new Button(this);
        help.setText("Setup help");
        view.addView(help);
        help.setOnClickListener(v -> message(getString(R.string.app_name),
            "Import the extracted files or the disc image of your own USA Xbox disc. Keep the app open while it copies and builds. Connect a game controller to play."));
        backUp = new Button(this); backUp.setText("Back up saves"); backUp.setAllCaps(false); view.addView(backUp);
        backUp.setOnClickListener(v -> {
            if (!SaveBackup.exists(SaveBackup.data(getFilesDir()))) { message("No saves yet", "The game has saved nothing on this device."); return; }
            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("application/zip")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, SaveBackup.GAME + "-saves.zip"), BACK_UP);
        });
        restore = new Button(this); restore.setText("Restore saves"); restore.setAllCaps(false); view.addView(restore);
        restore.setOnClickListener(v -> startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
            .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), RESTORE));
        // (One the app was closed in the middle of: the saves from before go back.)
        if (!restoring) try { SaveBackup.recover(SaveBackup.data(getFilesDir())); }
            catch (IOException e) { message("Could not put the saves back", reason(e)); }
        log = new Button(this); log.setText("Save troubleshooting log"); log.setAllCaps(false); view.addView(log);
        log.setOnClickListener(v -> {
            boolean any = false;
            for (File file : logFiles()) any |= file.isFile();
            if (!any) { message("No log yet", "Start the game first."); return; }
            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
                .addCategory(Intent.CATEGORY_OPENABLE)
                .putExtra(Intent.EXTRA_TITLE, getString(R.string.qilin_game) + "-troubleshooting.log"), EXPORT_LOG);
        });
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        update();
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && getIntent().getBooleanExtra("qilin.selftest", false)) selfTest();
    }
    private void selfTest() {
        building = true; update();
        new Thread(() -> {
            String result;
            try {
                DeviceBuild.selfTest(this, value -> runOnUiThread(() -> status.setText(value)));
                result = "SELFTEST OK\n";
            } catch (Exception e) {
                result = "SELFTEST FAILED: " + e + "\n";
            }
            try {
                java.nio.file.Files.write(DeviceBuild.log(this).toPath(), result.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                    java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
            } catch (IOException ignored) {}
            String shown = result.trim();
            runOnUiThread(() -> { building = false; update(); status.setText(shown); });
        }, "self-test").start();
    }
    // What a report needs, in one file: the game's log, the run before's, and the build's. (Only
    // the build's was saved once there was one, so never the game's after a build.)
    private File[] logFiles() {
        String game = getString(R.string.qilin_game);
        File data = new File(getFilesDir(), "qilin/" + game);
        return new File[] { new File(data, game + ".log"), new File(data, game + ".old.log"), DeviceBuild.log(this) };
    }
    private void update() {
        choose.setEnabled(!copying && !building);
        chooseImage.setEnabled(!copying && !building);
        // The screen stays on meanwhile: once it is off, Android slows or stops the app and its compilers.
        if (copying || building) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        log.setEnabled(!copying && !building);
        backUp.setEnabled(!copying && !building);
        restore.setEnabled(!copying && !building);
        if (copying || building) { play.setEnabled(false); return; }
        boolean supported = hasVulkan13();
        boolean imported = complete(gameFolder(this));
        boolean ready = imported && DeviceBuild.ready(this);
        status.setText(!supported ? "This device needs a Vulkan 1.3 driver to play."
            : ready ? "Ready to play" : imported ? "Ready to build on this device" : "Choose your disc folder to get started");
        choose.setText(imported ? "Change game folder" : "Choose game folder");
        play.setText(ready ? "Play" : "Build game");
        play.setEnabled(supported && imported);
    }
    private void buildGame() {
        if (building || copying) return;
        building = true;
        update();
        new Thread(() -> {
            try {
                DeviceBuild.build(this, value -> runOnUiThread(() -> status.setText(value)));
                runOnUiThread(() -> { building = false; update(); });
            } catch (Exception e) {
                runOnUiThread(() -> {
                    building = false;
                    update();
                    message("Could not build the game", reason(e));
                });
            }
        }, "game-build").start();
    }

    private void message(String title, String text) {
        new AlertDialog.Builder(this).setTitle(title).setMessage(text).setPositiveButton("OK", null).show();
    }
    // The game has a process of its own, which can still be there behind this one.
    private boolean gameRunning() {
        List<ActivityManager.RunningAppProcessInfo> all = getSystemService(ActivityManager.class).getRunningAppProcesses();
        if (all != null)
            for (ActivityManager.RunningAppProcessInfo process : all)
                if (process.processName.endsWith(":game")) return true;
        return false;
    }
    // What went wrong, for the player: a full device said as that.
    private static String reason(Exception e) {
        for (Throwable t = e; t != null; t = t.getCause()) {
            String text = String.valueOf(t.getMessage());
            if (text.contains("ENOSPC") || text.contains("No space left"))
                return "There isn't enough free space on this device. Free some, then try again.";
        }
        String text = e.getMessage();
        return text == null || text.isEmpty() ? e.toString() : text;
    }
    // The image copied beside the folder it is extracted to (the extractor needs a file it can open by name), then removed.
    private void importDiscImage(Uri uri, File folder) throws IOException, InterruptedException {
        File image = new File(folder.getParentFile(), "disc.importing.iso");
        java.nio.file.Files.deleteIfExists(image.toPath());  // one a stopped import left
        try {
            DocumentTree.copyFile(getContentResolver(), uri, image, 64L << 20,
                total -> runOnUiThread(() -> status.setText("Copying the disc image… " + (total >> 20) + " MB copied")));
            runOnUiThread(() -> status.setText("Extracting the disc image…"));
            DeviceBuild.extractDisc(this, image, folder);
        } finally {
            java.nio.file.Files.deleteIfExists(image.toPath());
        }
    }
    private long copyTree(Uri tree, String id, File into, long copied) throws IOException {
        return DocumentTree.copy(getContentResolver(), tree, id, into, copied, true, 64L << 20,
            total -> runOnUiThread(() -> status.setText("Preparing your game… " + (total >> 20) + " MB copied")));
    }
    // The disc is checked from its default.xbe before the whole of it (hundreds of MB) is copied:
    // another folder, or another game's disc, is said at once. The check reads default.xbe and
    // that the disc's folders are there, so it is given those (empty) beside a copy of it.
    private void checkBeforeCopying(Uri tree, String root) throws IOException, InterruptedException {
        DocumentTree.Entry xbe = null;
        List<String> folders = new ArrayList<>();
        for (DocumentTree.Entry entry : DocumentTree.children(getContentResolver(), tree, root, true)) {
            if (entry.folder) folders.add(entry.name);
            else if (entry.name.equalsIgnoreCase("default.xbe")) xbe = entry;
        }
        if (xbe == null) throw new IOException("Choose the extracted Xbox disc folder containing default.xbe.");
        File check = new File(getCacheDir(), "disc-check");
        DeviceBuild.clearTree(check.toPath());
        try {
            if (!check.mkdirs()) throw new IOException("Cannot make " + check + ".");
            for (String name : folders)
                if (!new File(check, name).mkdir()) throw new IOException("Cannot make " + name + " in " + check + ".");
            DocumentTree.copyFile(getContentResolver(), tree, xbe, new File(check, "default.xbe"), 0, Long.MAX_VALUE,
                copied -> {}, new byte[1 << 20]);
            DeviceBuild.checkDisc(this, check);
        } finally {
            DeviceBuild.clearTree(check.toPath());
        }
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (copying) return;
        Uri uri = data.getData();
        if (request == RESTORE) {
            new AlertDialog.Builder(this).setTitle("Replace the saves on this device?")
                .setMessage("The saves in the file take the place of the ones here. Those are kept until the next restore.")
                .setNegativeButton("Cancel", null)
                .setPositiveButton("Restore", (dialog, which) -> {
                    if (gameRunning()) message("The game is running", "Leave the game first, then restore your saves.");
                    else if (!copying && !building) work(request, uri);
                }).show();
            return;
        }
        work(request, uri);
    }
    private void work(int request, Uri uri) {
        copying = true; update();
        status.setText(request == EXPORT_LOG ? "Exporting log…" : request == BACK_UP ? "Backing up your saves…"
            : request == RESTORE ? "Restoring your saves…" : "Copying the game…");
        restoring = request == RESTORE;
        new Thread(() -> {
            try {
                if (request == IMPORT_IMAGE) {
                    DeviceBuild.importImage(this, importDestination(this), "disc.importing", temporary -> {
                        importDiscImage(uri, temporary);
                        if (!complete(temporary))
                            throw new IOException("This disc image has no default.xbe, Packages and Video: it isn't the whole disc.");
                        DeviceBuild.checkDisc(this, temporary);
                    });
                } else if (request == IMPORT) {
                    // The disc in the chosen folder, or in the one folder inside it that holds default.xbe.
                    String root = DocumentTree.discFolder(getContentResolver(), uri, DocumentsContract.getTreeDocumentId(uri));
                    checkBeforeCopying(uri, root);
                    DeviceBuild.importImage(this, importDestination(this), "disc.importing", temporary -> {
                        copyTree(uri, root, temporary, 0);
                        if (!complete(temporary))
                            throw new IOException("Choose the extracted Xbox disc folder containing default.xbe.");
                        DeviceBuild.checkDisc(this, temporary);
                    });
                } else if (request == BACK_UP) {
                    // Made here first: a save that can't be read, or no room, would otherwise end the backup after the
                    // file chosen, often the last backup, had been emptied for it.
                    File made = new File(getCacheDir(), "saves.zip");
                    try {
                        try (OutputStream out = new FileOutputStream(made)) { SaveBackup.write(SaveBackup.data(getFilesDir()), out); }
                        try (OutputStream out = getContentResolver().openOutputStream(uri, "wt")) {
                            if (out == null) throw new IOException("Cannot write the chosen file.");
                            java.nio.file.Files.copy(made.toPath(), out);
                        }
                    } finally {
                        java.nio.file.Files.deleteIfExists(made.toPath());
                    }
                } else if (request == RESTORE) {
                    try (InputStream in = getContentResolver().openInputStream(uri)) {
                        if (in == null) throw new IOException("Cannot open the chosen file.");
                        SaveBackup.restore(SaveBackup.data(getFilesDir()), in);
                    } finally {
                        restoring = false;
                    }
                } else if (request == EXPORT_LOG) {
                    try (OutputStream out = getContentResolver().openOutputStream(uri)) {
                        if (out == null) throw new IOException("Cannot write the log.");
                        byte[] buffer = new byte[65536];
                        for (File file : logFiles()) {
                            if (!file.isFile()) continue;
                            out.write(("==== " + file.getName() + " (" + new java.util.Date(file.lastModified()) + ") ====\n")
                                .getBytes(java.nio.charset.StandardCharsets.UTF_8));
                            try (InputStream in = new FileInputStream(file)) {
                                for (int n; (n = in.read(buffer)) != -1;) out.write(buffer, 0, n);
                            }
                            out.write('\n');
                        }
                    }
                }
                runOnUiThread(() -> {
                    copying = false; update();
                    if (request == BACK_UP) message("Your saves are backed up", "Keep a copy of the file somewhere other than this device.");
                    if (request == RESTORE) message("Your saves are restored", "The ones from before are kept until the next restore.");
                });
            } catch (Exception e) {
                runOnUiThread(() -> { copying = false; update(); message("Could not complete the copy", reason(e)); });
            }
        }, "disc-copy").start();
    }
}
