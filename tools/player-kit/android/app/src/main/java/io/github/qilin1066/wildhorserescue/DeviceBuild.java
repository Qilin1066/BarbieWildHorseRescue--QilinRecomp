package io.github.qilin1066.wildhorserescue;

import android.app.ActivityManager;
import android.content.Context;
import android.os.storage.StorageManager;
import android.util.Log;
import java.io.BufferedInputStream;
import java.io.File;
import java.io.IOException;
import java.io.InterruptedIOException;
import java.io.RandomAccessFile;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.FileVisitResult;
import java.nio.file.LinkOption;
import java.nio.file.NoSuchFileException;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.List;
import java.util.UUID;
import java.util.function.Consumer;
import java.util.stream.Collectors;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import org.json.JSONException;
import org.json.JSONObject;

final class DeviceBuild {
    private static final String FULL = "No space left on device";
    private static final int BUILD_SPACE_MB = 2048;  // games.sh's build_space_mb

    // The CPU the app's libraries were installed for: ARM64 on a phone, x86_64 in CI's emulator
    // (the self-test APK). Everything the build compiles and links is for that CPU. Read from where
    // the system put the libraries (lib/arm64 or lib/x86_64), not from os.arch, which is the
    // device's own: an x86_64 device running the ARM64 app translated (a Chromebook, an emulator
    // with ARM translation) built for x86_64 with ARM64 tools and a kit for ARM64.
    private static boolean x86_64(Context context) {
        return new File(context.getApplicationInfo().nativeLibraryDir).getName().equals("x86_64");
    }
    private static String triple(Context context) {
        return x86_64(context) ? "x86_64-linux-android" : "aarch64-linux-android";
    }

    private DeviceBuild() {}

    static File tool(Context context, String name) {
        return new File(context.getApplicationInfo().nativeLibraryDir, "lib" + name + ".so");
    }

    static boolean installed(Context context) { return context.getPackageName().endsWith(".device"); }

    static File log(Context context) { return new File(context.getFilesDir(), "device-build.log"); }

    private static Path work(Context context) {
        return context.getDir("recompile", Context.MODE_PRIVATE).toPath();
    }

    static File library(Context context) { return work(context).resolve("libmain.so").toFile(); }

    private static String kitId(Context context) {
        File apk = new File(context.getApplicationInfo().sourceDir);
        return apk.getPath() + ":" + apk.length() + ":" + apk.lastModified();
    }

    private static String inputId(Context context) throws IOException {
        String selection = imageSelection(context);
        String apk = kitId(context);
        if (!selection.isEmpty()) apk += ":" + selection;
        File disc = DeviceRecipe.identityFile(context);
        return apk + ":" + disc.length() + ":" + disc.lastModified();
    }

    private static String readText(Path file) throws IOException {
        return new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
    }

    private static void writeText(Path file, String contents) throws IOException {
        Files.write(file, contents.getBytes(StandardCharsets.UTF_8));
    }

    // On the storage itself, not only in memory: a phone whose battery ends then still has it.
    private static void toStorage(Path file) throws IOException {
        try (FileChannel written = FileChannel.open(file, StandardOpenOption.WRITE)) {
            written.force(true);
        }
    }

    // Everything in a copy of the game.
    private static void allToStorage(Path root) throws IOException {
        List<Path> files;
        try (Stream<Path> all = Files.walk(root)) {
            files = all.filter(Files::isRegularFile).collect(Collectors.toList());
        }
        for (Path file : files) toStorage(file);
    }

    // What `complete` says: what the library was made from, and its size. One cut short (the battery ended just after
    // the build) counted as built, and the game ended as it started.
    private static String receipt(String input, File library) { return input + ":" + library.length(); }

    static boolean ready(Context context) {
        if (!installed(context)) return true;
        try {
            File built = library(context);
            return DeviceRecipe.identityFile(context).exists() && built.isFile() && built.length() > 0 &&
                   readText(work(context).resolve("complete")).equals(receipt(inputId(context), built));
        } catch (IOException e) {
            return false;
        }
    }

    private static boolean kitComplete(Context context, Path kit) {
        return presentFile(kit.resolve("runtime.a")) && presentFile(kit.resolve("builtins.a")) &&
               presentFile(kit.resolve("sysroot/usr/lib").resolve(triple(context)).resolve("33/crtbegin_so.o")) &&
               Files.isDirectory(kit.resolve("sysroot/usr/include/c++/v1")) &&
               Files.isDirectory(kit.resolve("clang/include")) && Files.isDirectory(kit.resolve("include"));
    }

    private static boolean presentFile(Path path) {
        File file = path.toFile();
        return file.isFile() && file.length() > 0;
    }

    private static void unpack(Context context, Path kit) throws IOException {
        Path marker = kit.resolve("apk-version");
        String version = kitId(context);
        if (presentFile(marker) && readText(marker).equals(version) && kitComplete(context, kit)) return;
        // An interrupted extraction or an APK update can leave files the new kit no longer supplies.
        clearTree(kit);
        try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(
                context.getAssets().open("device-kit.zip")))) {
            for (ZipEntry entry = zip.getNextEntry(); entry != null; entry = zip.getNextEntry()) {
                if (Thread.currentThread().isInterrupted()) throw new InterruptedIOException("Stopped.");
                Path output = kit.resolve(entry.getName()).normalize();
                if (!output.startsWith(kit) || output.equals(marker) || output.equals(kit))
                    throw new IOException("Invalid path in the compiler kit");
                if (entry.isDirectory()) Files.createDirectories(output);
                else {
                    Files.createDirectories(output.getParent());
                    Files.copy(zip, output, StandardCopyOption.REPLACE_EXISTING);
                }
            }
        }
        if (!kitComplete(context, kit)) throw new IOException("The compiler kit is incomplete. Reinstall the app.");
        writeText(marker, version);
    }

    static void run(Context context, Path directory, String stage, List<String> args)
            throws IOException, InterruptedException {
        // The self-test APK runs each program under its tracer (selftest-trace.c): a call the system
        // call filter refuses is named in the log.
        File tracer = tool(context, "qilin_trace");
        if (BuildConfig.DEBUG && tracer.exists()) {
            List<String> traced = new ArrayList<>(args);
            traced.add(0, tracer.getPath());
            args = traced;
        }
        ProcessBuilder process = new ProcessBuilder(args);
        process.directory(directory.toFile());
        process.environment().put("TMPDIR", directory.toString());
        // An app has no home folder; zig's compiler wants one, and its caches, somewhere it can write.
        String home = context.getFilesDir().getPath();
        process.environment().put("HOME", home);
        process.environment().put("ZIG_GLOBAL_CACHE_DIR", home + "/zig-cache");
        process.environment().put("ZIG_LOCAL_CACHE_DIR", home + "/zig-cache");
        process.redirectErrorStream(true);
        process.redirectOutput(ProcessBuilder.Redirect.appendTo(log(context)));
        Files.write(log(context).toPath(), ("\n" + stage + "\n").getBytes(StandardCharsets.UTF_8),
            StandardOpenOption.CREATE, StandardOpenOption.APPEND);
        Process child;
        try {
            child = process.start();
        } catch (IOException e) {
            throw new IOException(stage + " could not start: " + e.getMessage(), e);
        }
        try {
            int code = child.waitFor();
            if (code == 128 + 9) throw new Compiles.KilledException();
            // (The compiler says why in the log only: a full device looked like a fault in the game.)
            if (code != 0 && logTail(context).contains(FULL)) throw new IOException(FULL);
            if (code != 0) throw new IOException(stage + " failed (" + code + "). See the build log.");
        } catch (InterruptedException e) {
            child.destroyForcibly();
            // Keep the job directory and lock until the native process has actually stopped.
            for (;;) {
                try {
                    child.waitFor();
                    break;
                } catch (InterruptedException repeated) {
                    e.addSuppressed(repeated);
                }
            }
            Thread.currentThread().interrupt();
            throw e;
        }
    }

    private static String logTail(Context context) {
        try (RandomAccessFile file = new RandomAccessFile(log(context), "r")) {
            byte[] end = new byte[(int) Math.min(file.length(), 16384)];
            file.seek(file.length() - end.length);
            file.readFully(end);
            return new String(end, StandardCharsets.UTF_8);
        } catch (IOException e) {
            return "";
        }
    }

    // Other apps' caches count as free in Android's settings, but are removed only for an app that asks: a device
    // with room by its own count was refused, or was full halfway.
    static long freeSpace(Context context, File folder) {
        long now = folder.getUsableSpace();
        try {
            StorageManager storage = context.getSystemService(StorageManager.class);
            return Math.max(now, storage.getAllocatableBytes(storage.getUuidForPath(folder)));
        } catch (IOException | RuntimeException e) {
            Log.w("QilinImport", "Android doesn't say how much can be freed", e);
            return now;
        }
    }

    // Said before gigabytes are copied or an hour's work is begun, not when the device is full.
    static void needSpace(Context context, File folder, long bytes, String what) throws IOException {
        String missing = Compiles.shortfall(what, bytes, freeSpace(context, folder));
        if (!missing.isEmpty()) throw new IOException(missing);
        if (folder.getUsableSpace() >= bytes) return;
        try {
            StorageManager storage = context.getSystemService(StorageManager.class);
            storage.allocateBytes(storage.getUuidForPath(folder), bytes);
        } catch (IOException | RuntimeException e) {
            Log.w("QilinImport", "Android didn't make room", e);  // the copy itself says if the device fills
        }
    }

    interface Before { void run() throws IOException; }

    private static final int PAUSE = Integer.getInteger("qilin.pause", 5000);  // (shorter in tools/tests/android)

    // `run` for a step a build can't do without: one Android ended is started again a little later, twice at most.
    // `before` clears what the one before had begun to write.
    static void runAgain(Context context, Path directory, String stage, List<String> args, Before before)
            throws IOException, InterruptedException {
        for (int left = 2;; --left) {
            before.run();
            try {
                run(context, directory, stage, args);
                return;
            } catch (Compiles.KilledException e) {
                if (left == 0) throw e;
                Files.write(log(context).toPath(), (stage + ": ended by Android; again\n").getBytes(StandardCharsets.UTF_8), StandardOpenOption.APPEND);
                Thread.sleep(PAUSE);
            }
        }
    }

    // An empty folder for a program to write to.
    static void emptyFolder(Path folder) throws IOException {
        clearTree(folder);
        Files.createDirectories(folder);
    }

    // The recompiler, with what it said as the error: `identify`'s message, or an error's line. The player was
    // only told "Disc check failed (3). See the build log." for another game's or release's disc.
    static void runQilin(Context context, Path directory, String stage, List<String> args, Before before)
            throws IOException, InterruptedException {
        try {
            runAgain(context, directory, stage, args, before);
        } catch (IOException e) {
            String said = lastWords(context, stage);
            throw said.isEmpty() ? e : new IOException(said, e);
        }
    }

    private static String lastWords(Context context, String stage) {
        try {
            String said = "";
            for (String line : readText(log(context).toPath()).split("\n")) {
                if (line.equals(stage)) said = "";  // (an earlier run's)
                else if (line.startsWith("{")) said = new JSONObject(line).optString("message", said);
                else if (line.startsWith("qilin: error: ")) said = line.substring("qilin: error: ".length());
            }
            return said;
        } catch (IOException | JSONException e) {
            return "";
        }
    }

    static void checkDisc(Context context, File disc) throws IOException, InterruptedException {
        DeviceRecipe.checkDisc(context, work(context), disc);
    }

    static void extractDisc(Context context, File image, File folder) throws IOException, InterruptedException {
        DeviceRecipe.extract(context, work(context), image, folder);
    }

    interface LockedOperation {
        void run() throws IOException, InterruptedException;
    }

    private static void withBuildLock(Path root, LockedOperation operation) throws IOException, InterruptedException {
        try (FileChannel channel = FileChannel.open(root.resolve("build.lock"),
                StandardOpenOption.CREATE, StandardOpenOption.WRITE);
             FileLock lock = channel.tryLock()) {
            if (lock == null) throw new IOException("A build or game import is already running.");
            operation.run();
        } catch (OverlappingFileLockException e) {
            throw new IOException("A build or game import is already running.", e);
        }
    }

    private static String imageSelection(Context context) throws IOException {
        try {
            String selection = readText(work(context).resolve("image-selection"));
            if (!selection.matches("[01]:[0-9a-f-]{36}")) throw new IOException("Invalid imported game selection.");
            return selection;
        } catch (NoSuchFileException e) {
            return "";  // An image installed before imports used two destinations.
        }
    }

    private static Path imagePath(File original, String selection) {
        Path primary = original.toPath();
        return selection.startsWith("1:") ? primary.resolveSibling(".qilin-alternate").resolve(primary.getFileName()) : primary;
    }

    static File importedImage(Context context, File original) {
        try {
            return imagePath(original, imageSelection(context)).toFile();
        } catch (IOException e) {
            Log.w("QilinImport", "Cannot read the imported game selection", e);
            return work(context).resolve("unavailable-image").toFile();
        }
    }

    interface ImportCopy {
        void copy(File temporary) throws IOException, InterruptedException;
    }

    // What an import or a build that Android ended with the app left behind: a disc image's copy alone is gigabytes,
    // and stayed until the next image was imported.
    private static List<Path> leftovers(Context context, File original) throws IOException {
        Path root = work(context);
        String other = imageSelection(context).startsWith("1:") ? "0:" : "1:";
        List<Path> all = new ArrayList<>(List.of(root.resolve("job"), root.resolve("selftest"), root.resolve("image-selection.pending"),
            imagePath(original, other)));
        for (String place : List.of("0:", "1:"))
            for (String name : List.of("disc.importing", "disc.importing.iso")) all.add(imagePath(original, place).resolveSibling(name));
        all.removeIf(file -> Files.notExists(file, LinkOption.NOFOLLOW_LINKS));
        return all;
    }

    static boolean hasLeftovers(Context context, File original) {
        try {
            return !leftovers(context, original).isEmpty();
        } catch (IOException e) {
            return false;
        }
    }

    static void removeLeftovers(Context context, File original) throws IOException, InterruptedException {
        withBuildLock(work(context), () -> {
            for (Path file : leftovers(context, original)) clearTree(file);
        });
    }

    static void importImage(Context context, File original, String stagingName, ImportCopy copy)
            throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(root, () -> {
            String selection = imageSelection(context);
            Path active = imagePath(original, selection);
            String nextSelection = (selection.startsWith("1:") ? "0:" : "1:") + UUID.randomUUID();
            Path next = imagePath(original, nextSelection);
            Path staged = next.resolveSibling(stagingName);
            Path receipt = root.resolve("image-selection.pending");
            Files.createDirectories(next.getParent());
            clearTree(staged);
            clearTree(next);

            boolean copied = false;
            try {
                copy.copy(staged.toFile());
                if (!Files.isDirectory(staged) && !presentFile(staged))
                    throw new IOException("The game copy is empty or missing.");
                allToStorage(staged);  // before the copy in use now is removed
                Files.move(staged, next, StandardCopyOption.ATOMIC_MOVE);
                copied = true;
                writeText(receipt, nextSelection);
                toStorage(receipt);
                Files.move(receipt, root.resolve("image-selection"), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } catch (IOException | InterruptedException | RuntimeException error) {
                discardFailedImport(staged, error);
                discardFailedImport(receipt, error);
                if (copied) discardFailedImport(next, error);
                throw error;
            }
            try {
                clearTree(active);
            } catch (IOException e) {
                Log.w("QilinImport", "Cannot remove the previous game copy", e);
            }
        });
    }

    // Takes the disc's copy and the build off this device, to free its storage. The saves (files/qilin) stay, and the
    // same disc chosen again finds them.
    static void removeGame(Context context, File original) throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(root, () -> {
            // (The build's receipt first: cut off part way, what is left isn't taken for a game that is ready.)
            for (String built : List.of("complete", "libmain.so", "job", "objects")) clearTree(root.resolve(built));
            clearTree(imagePath(original, "0:"));
            clearTree(imagePath(original, "1:"));
            Files.deleteIfExists(root.resolve("image-selection"));
        });
    }

    private static void discardFailedImport(Path file, Exception failure) {
        try {
            clearTree(file);
        } catch (IOException error) {
            failure.addSuppressed(error);
        }
    }

    static void build(Context context, Consumer<String> progress) throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(root, () -> {
            if (!ready(context)) buildLocked(context, root, progress);
        });
    }

    static void clearTree(Path root) throws IOException {
        if (Files.notExists(root, LinkOption.NOFOLLOW_LINKS)) return;
        Files.walkFileTree(root, new SimpleFileVisitor<Path>() {
            @Override public FileVisitResult visitFile(Path file, BasicFileAttributes attributes) throws IOException {
                Files.delete(file);
                return FileVisitResult.CONTINUE;
            }

            @Override public FileVisitResult postVisitDirectory(Path directory, IOException error) throws IOException {
                if (error != null) throw error;
                Files.delete(directory);
                return FileVisitResult.CONTINUE;
            }
        });
    }

    private static final class BuildJob implements AutoCloseable {
        private final Path stage;

        BuildJob(Path stage) throws IOException {
            clearTree(stage);
            this.stage = Files.createDirectory(stage);
        }

        @Override public void close() throws IOException {
            clearTree(stage);
        }
    }

    // How many files to compile at once: most take less than 800 MB (one that Android ends for want of memory is
    // made again alone, Compiles.run), and two of the processor's cores stay free for the system.
    private static int compileJobs(Context context, int files) {
        ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        context.getSystemService(ActivityManager.class).getMemoryInfo(memory);
        long room = Math.min(memory.availMem / (800L << 20), Runtime.getRuntime().availableProcessors() - 2);
        return (int) Math.max(1, Math.min(room, files));
    }

    private static List<String> compileCommand(Context context, Path kit, Path generated, Path source, Path object) {
        final String abi = triple(context), platform = abi + "33";
        Path include = kit.resolve("sysroot/usr/include");
        List<String> compile = new ArrayList<>(List.of(tool(context, "qilin_clang").getPath(), "clang", "--target=" + platform,
            "-std=c++23", "-O2", "-DNDEBUG", "-fPIC", "-ffp-contract=off", "-w", "-nostdinc",
            "-isystem", include.resolve("c++/v1").toString(),
            "-isystem", kit.resolve("clang/include").toString(),
            "-isystem", include.resolve(abi).toString(), "-isystem", include.toString(),
            "-I", kit.resolve("include").toString(), "-I", generated.toString()));
        compile.addAll(DeviceRecipe.compilerFlags());
        compile.addAll(List.of("-c", source.toString(), "-o", object.toString()));
        return compile;
    }

    // The sources compiled and linked with the runtime into libmain.so in the stage folder: the same
    // steps for the game's generated code and for the self-test. The objects are kept in `kept`.
    private static Path compileAndLink(Context context, Path kit, Path stage, Path generated, List<Path> sources, Path kept,
            Consumer<String> progress) throws IOException, InterruptedException {
        String clang = tool(context, "qilin_clang").getPath();
        final String abi = triple(context);
        final boolean x86 = x86_64(context);
        Path compiler = kit.resolve("compiler-id"), none = new File("").toPath();  // (package-android.py's)
        List<String> flags = compileCommand(context, none, none, none, none);
        MessageDigest common = Compiles.common(presentFile(compiler) ? readText(compiler) : kitId(context),
            flags.subList(1, flags.size()), List.of(kit.resolve("include"), generated));
        Files.createDirectories(kept);
        List<Compiles.Compile> compiles = new ArrayList<>();
        for (Path source : sources) {
            Path made = stage.resolve("chunk-" + compiles.size() + ".o");
            compiles.add(new Compiles.Compile(compileCommand(context, kit, generated, source, made), made,
                kept.resolve(Compiles.objectName(common, source))));
        }
        Compiles.run(command -> run(context, stage, "Native compilation", command), compiles, compileJobs(context, compiles.size()), progress);
        progress.accept("Linking the game runtime…");
        Path abiLib = kit.resolve("sysroot/usr/lib").resolve(abi);
        Path apiLib = abiLib.resolve("33");
        Path output = stage.resolve("libmain.so");
        List<String> link = new ArrayList<>(List.of(clang, "ld.lld", "-m", x86 ? "elf_x86_64" : "aarch64linux",
            "-shared", "--no-undefined", "--eh-frame-hdr"));
        if (!x86) link.add("--fix-cortex-a53-843419");
        link.addAll(List.of("-z", "now", "-z", "relro", "-z", "max-page-size=16384", "-soname", "libmain.so",
            "-o", output.toString(), apiLib.resolve("crtbegin_so.o").toString()));
        for (Compiles.Compile compile : compiles) link.add(compile.object.toString());
        link.addAll(List.of("--whole-archive", kit.resolve("runtime.a").toString(),
            "--no-whole-archive", "-L" + apiLib, "-L" + abiLib,
            "-landroid", "-llog", "-lOpenSLES", "--start-group", "-l:libc++_static.a",
            "-l:libc++abi.a", "-l:libunwind.a", kit.resolve("builtins.a").toString(),
            "--end-group", "-ldl", "-lm", "-lc", apiLib.resolve("crtend_so.o").toString()));
        try {
            runAgain(context, stage, "Native linker", link, () -> Files.deleteIfExists(output));
        } catch (IOException e) {
            // One of them may be damaged: the next build makes them all again. (Not for want of memory or room.)
            if (!(e instanceof Compiles.KilledException) && !FULL.equals(e.getMessage())) clearTree(kept);
            throw e;
        }
        Compiles.removeOthers(kept, compiles);
        return output;
    }

    // The toolchain on this device, end to end, on a program that isn't the game: the recompiler and
    // the compiler started from this app's process (Android's system call filter applies to it, not
    // to a debugging shell's), then the kit's stand-in for the generated code (link_check.cpp, which
    // CI also links) compiled and linked with the runtime as a build does it. CI runs it in an
    // emulator (a debug APK, LauncherActivity's qilin.selftest extra); no game data is needed.
    static void selfTest(Context context, Consumer<String> progress) throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(root, () -> {
            writeText(log(context).toPath(), "Self-test\n");
            Path kit = root.resolve("kit");
            unpack(context, kit);
            try (BuildJob job = new BuildJob(root.resolve("selftest"))) {
                run(context, job.stage, "Self-test compiler version", List.of(tool(context, "qilin_clang").getPath(), "version"));
                run(context, job.stage, "Self-test recompiler version", List.of(tool(context, "qilin_lift").getPath(), "--version"));
                Path generated = Files.createDirectory(job.stage.resolve("generated"));
                Path source = generated.resolve("link_check.cpp");
                Files.copy(kit.resolve("selftest/link_check.cpp"), source);
                Path output = compileAndLink(context, kit, job.stage, generated, List.of(source), job.stage.resolve("objects"), progress);
                if (Files.size(output) == 0) throw new IOException("The self-test linked an empty library.");
            }
        });
    }

    private static void buildLocked(Context context, Path root, Consumer<String> progress)
            throws IOException, InterruptedException {
        Path kit = root.resolve("kit");
        Path done = root.resolve("complete");
        String input = inputId(context);
        writeText(log(context).toPath(), "Preparing the game on this device\n");
        File disc = DeviceRecipe.input(context);
        // (Its folder first: found at the app's next start, it says that the build was cut off.)
        try (BuildJob job = new BuildJob(root.resolve("job"))) {
            progress.accept("Checking your game image…");
            checkDisc(context, disc);
            progress.accept("Preparing compiler files…");
            unpack(context, kit);
            needSpace(context, root.toFile(), (long) BUILD_SPACE_MB << 20, "Building the game needs");
            Path stage = job.stage;
            Path generated = Files.createDirectory(stage.resolve("generated"));
            progress.accept("Recompiling your game image…");
            DeviceRecipe.generate(context, disc, kit, stage, generated);
            List<Path> sources;
            try (Stream<Path> entries = Files.walk(generated)) {
                sources = entries.filter(file -> file.toString().endsWith(".cpp")).sorted()
                    .collect(Collectors.toList());
            }
            if (sources.size() < 2) throw new IOException("The recompiler did not generate game code.");
            Path output = compileAndLink(context, kit, stage, generated, sources, root.resolve("objects"), progress);
            if (!input.equals(inputId(context))) throw new IOException("The game image changed during compilation.");
            toStorage(output);  // (before it is read-only)
            if (Files.size(output) == 0 || !output.toFile().setReadOnly())
                throw new IOException("Could not make the game runtime read-only.");
            Path receipt = stage.resolve("complete");
            writeText(receipt, receipt(input, output.toFile()));
            toStorage(receipt);
            Files.deleteIfExists(done);
            Files.move(output, library(context).toPath(), StandardCopyOption.REPLACE_EXISTING,
                StandardCopyOption.ATOMIC_MOVE);
            Files.move(receipt, done, StandardCopyOption.ATOMIC_MOVE);
        }
    }
}
