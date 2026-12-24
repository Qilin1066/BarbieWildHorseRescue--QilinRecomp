package io.github.qilin1066.wildhorserescue;

import java.io.BufferedInputStream;
import java.io.EOFException;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.UncheckedIOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.List;
import java.util.Locale;
import java.util.stream.Collectors;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipException;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

// The game's saves to and from a zip the player keeps: the runtime's data folder is inside the app, where no file
// manager reaches it, so a new phone or an uninstall lost them. The zip holds partition1 in a folder named as the
// game's data folder, as a PC's qilin folder does, so saves can be moved between a PC and a phone. A zip with
// another recompiled game's folder isn't this game's; one with a bare partition1 is, unless its title ID says not.
final class SaveBackup {
    static final String GAME = "wildhorserescue";
    private static final String TITLE_ID = "5655002a";  // VU-042
    private static final String SAVES = "partition1", KEPT = "partition1.before-restore", STAGED = "partition1.restoring";
    private static final long LIMIT = 1L << 30;  // far above any saves: a wrong or broken zip can't fill the device

    private SaveBackup() {}

    static File data(File files) { return new File(files, "qilin/" + GAME); }  // `files` is the app's own

    // What the game has under partition1 from its first start, saved or not: the title's name and pictures,
    // UDATA/<title ID>/TitleMeta.xbx, TitleImage.xbx and SaveImage.xbx. A save is in a folder of its own there.
    static boolean beforeAnySave(String name) {
        return name.toLowerCase(Locale.ROOT).matches("udata/[0-9a-f]{8}/(titlemeta|titleimage|saveimage)\\.xbx");
    }

    // Whether the game has saved anything.
    static boolean exists(File data) {
        Path saves = new File(data, SAVES).toPath();
        if (!Files.isDirectory(saves)) return false;
        try (Stream<Path> entries = Files.walk(saves)) {
            return entries.anyMatch(file -> Files.isRegularFile(file)
                && !beforeAnySave(saves.relativize(file).toString().replace('\\', '/')));
        } catch (IOException | UncheckedIOException e) {
            return true;  // (the backup itself says what can't be read)
        }
    }

    static void write(File data, OutputStream out) throws IOException {
        Path root = new File(data, SAVES).toPath();
        List<Path> all;
        try (Stream<Path> entries = Files.walk(root)) {
            all = entries.sorted().collect(Collectors.toList());
        }
        try (ZipOutputStream zip = new ZipOutputStream(out)) {
            for (Path file : all) {
                if (file.equals(root)) continue;
                boolean folder = Files.isDirectory(file);
                String name = GAME + "/" + SAVES + "/" + root.relativize(file).toString().replace('\\', '/');
                zip.putNextEntry(new ZipEntry(folder ? name + "/" : name));
                if (!folder) Files.copy(file, zip);
                zip.closeEntry();
            }
        }
    }

    // An entry's path under partition1, wherever that is in the zip ("" for none, or for another game's): a PC's whole
    // data folder zipped has the saves' older copies too (save-history/partition1), which aren't the saves.
    static String underSaves(String name) {
        String path = "/" + name.replace('\\', '/');
        int at = path.indexOf("/" + SAVES + "/");
        if (at < 0 || path.substring(0, at + 1).contains("/save-history/")) return "";
        String under = path.substring(at + SAVES.length() + 2);
        String folder = path.substring(path.lastIndexOf('/', at - 1) + 1, Math.max(at, 0)).toLowerCase(Locale.ROOT);
        if (folder.equals(GAME)) return under;
        String[] parts = under.split("/");
        return parts.length > 1 && parts[1].matches("[0-9A-Fa-f]{8}") && !parts[1].equalsIgnoreCase(TITLE_ID) ? "" : under;
    }

    // The saves in the zip, everything unpacked before the present ones are touched; those are kept as
    // partition1.before-restore.
    static void restore(File data, InputStream in) throws IOException {
        recover(data);
        Path folder = data.toPath(), staged = folder.resolve(STAGED), saves = folder.resolve(SAVES), kept = folder.resolve(KEPT);
        Files.createDirectories(staged);
        try {
            boolean any = false;
            long total = 0;
            byte[] buffer = new byte[1 << 16];
            try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(in))) {
                for (ZipEntry entry = zip.getNextEntry(); entry != null; entry = zip.getNextEntry()) {
                    String name = underSaves(entry.getName());
                    if (name.isEmpty() || entry.isDirectory() || name.endsWith("/")) continue;
                    Path output = staged.resolve(name).normalize();
                    if (!output.startsWith(staged) || output.equals(staged)) throw new IOException("The zip holds an invalid path.");
                    Files.createDirectories(output.getParent());
                    try (OutputStream file = Files.newOutputStream(output)) {
                        for (int size; (size = zip.read(buffer)) != -1;) {
                            total += size;
                            if (total > LIMIT) throw new IOException("The zip is too large to be this game's saves.");
                            file.write(buffer, 0, size);
                        }
                    }
                    any |= !beforeAnySave(name);
                }
            } catch (ZipException | EOFException | IllegalArgumentException e) {  // (the last: a name in no encoding it knows)
                throw new IOException("This zip is damaged, or wasn't copied whole. Copy it to this device again, then choose it. ("
                    + e.getMessage() + ")", e);
            }
            if (!any)
                throw new IOException("There are no saves of this game in this file. Choose a zip made with \"Back up saves\", or one holding the partition1 folder.");
            remove(kept);
            if (Files.exists(saves)) Files.move(saves, kept, StandardCopyOption.ATOMIC_MOVE);
            Files.move(staged, saves, StandardCopyOption.ATOMIC_MOVE);
        } finally {
            recover(data);
        }
    }

    // After a restore that stopped: the saves set aside go back where nothing took their place, its unpacked files go.
    static void recover(File data) throws IOException {
        Path folder = data.toPath(), saves = folder.resolve(SAVES), kept = folder.resolve(KEPT);
        if (Files.exists(kept) && !Files.exists(saves)) Files.move(kept, saves, StandardCopyOption.ATOMIC_MOVE);
        remove(folder.resolve(STAGED));
    }

    private static void remove(Path tree) throws IOException {
        if (!Files.exists(tree)) return;
        List<Path> all;
        try (Stream<Path> entries = Files.walk(tree)) {
            all = entries.collect(Collectors.toList());
        }
        for (int i = all.size() - 1; i >= 0; --i) Files.delete(all.get(i));
    }
}
