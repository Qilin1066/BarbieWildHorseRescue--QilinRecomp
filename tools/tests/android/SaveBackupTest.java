package io.github.qilin1066.wildhorserescue;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

// The Android app's save backup, on a PC with no Android: compile it with SaveBackup.java, then
// java -cp <classes> io.github.qilin1066.wildhorserescue.SaveBackupTest <empty folder>.
final class SaveBackupTest {
    private static void same(String what, Object got, Object want) {
        if (!got.equals(want)) throw new AssertionError(what + ": got [" + got + "], want [" + want + "]");
    }
    private static byte[] zip(String... names) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(bytes)) {
            for (String name : names) {
                zip.putNextEntry(new ZipEntry(name));
                zip.write(name.getBytes());
                zip.closeEntry();
            }
        }
        return bytes.toByteArray();
    }
    private static String refused(File data, byte[] zip) {
        try (InputStream in = new ByteArrayInputStream(zip)) {
            SaveBackup.restore(data, in);
            return "";
        } catch (IOException e) {
            return e.getMessage();
        }
    }

    public static void main(String[] arguments) throws Exception {
        same("a backup's entry", SaveBackup.underSaves("wildhorserescue/partition1/UDATA/x"), "UDATA/x");
        same("a PC's folder", SaveBackup.underSaves("qilin\\wildhorserescue\\partition1\\UDATA\\x"), "UDATA/x");
        same("a bare one", SaveBackup.underSaves("partition1/UDATA/5655002A/x"), "UDATA/5655002A/x");
        same("another game's", SaveBackup.underSaves("roadrage/partition1/UDATA/45410013/x"), "");
        same("an older copy", SaveBackup.underSaves("wildhorserescue/save-history/partition1/x/1.bin"), "");
        same("another file", SaveBackup.underSaves("notes.txt"), "");

        File data = SaveBackup.data(new File(arguments[0]));
        Path title = Files.createDirectories(data.toPath().resolve("partition1/UDATA/5655002a"));
        Files.writeString(title.resolve("TitleMeta.xbx"), "x");
        same("only started", SaveBackup.exists(data), false);
        Path save = Files.createDirectories(title.resolve("0001")).resolve("A.SAV");
        Files.writeString(save, "backed up");
        same("saved", SaveBackup.exists(data), true);
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        SaveBackup.write(data, out);
        byte[] backup = out.toByteArray();
        Files.writeString(save, "since");
        same("restored", refused(data, backup), "");
        same("the backup's save", Files.readString(save), "backed up");
        Path kept = data.toPath().resolve("partition1.before-restore");
        same("the one before kept", Files.readString(kept.resolve("UDATA/5655002a/0001/A.SAV")), "since");

        same("not a zip", refused(data, "not a zip".getBytes()).startsWith("There are no saves of this game"), true);
        same("another game", refused(data, zip("roadrage/partition1/UDATA/45410013/A.SAV")).startsWith("There are no saves of this game"), true);
        same("cut short", refused(data, Arrays.copyOf(backup, new String(backup, java.nio.charset.StandardCharsets.ISO_8859_1).indexOf("A.SAV") + 8))
            .startsWith("This zip is damaged"), true);
        same("cut off after a file", refused(data, Arrays.copyOf(backup, new String(backup, java.nio.charset.StandardCharsets.ISO_8859_1).indexOf("PK\1\2"))).startsWith("This zip is damaged"), true);
        same("a path outside", refused(data, zip("wildhorserescue/partition1/../../x")), "The zip holds an invalid path.");
        same("the save untouched", Files.readString(save), "backed up");

        // The app ended with the saves set aside and the new ones not in place yet.
        Files.move(kept, data.toPath().resolve("older"));
        Files.move(data.toPath().resolve("partition1"), kept);
        Files.createDirectory(data.toPath().resolve("partition1.restoring"));
        SaveBackup.recover(data);
        same("the saves put back", Files.readString(save), "backed up");
        same("nothing left over", Files.exists(data.toPath().resolve("partition1.restoring")), false);
        System.out.println("SaveBackup: ok");
    }
}
