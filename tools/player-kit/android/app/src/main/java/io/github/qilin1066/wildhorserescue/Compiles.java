package io.github.qilin1066.wildhorserescue;

import java.io.IOException;
import java.math.BigInteger;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorCompletionService;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.function.Consumer;
import java.util.stream.Collectors;
import java.util.stream.Stream;

// A build's compiles: which are still to be made, and those run, several at once. Nothing of Android's in it, so it
// is tested on a PC (tools/tests/android).
final class Compiles {
    // A program Android ended (SIGKILL), which it does when memory runs short.
    static final class KilledException extends IOException {
        private static final long serialVersionUID = 1;
        KilledException() {
            super("Android stopped the compiler, which it does when memory runs short. Close your other apps, then tap Build game again: what is compiled already is kept.");
        }
    }

    interface Compiler {
        void run(List<String> command) throws IOException, InterruptedException;  // KilledException: ended by Android
    }

    static final class Compile {
        final List<String> command;
        final Path made, object;  // where the compiler writes it, and where it is kept once whole

        Compile(List<String> command, Path made, Path object) {
            this.command = command;
            this.made = made;
            this.object = object;
        }
        boolean done() { return object.toFile().isFile() && object.toFile().length() > 0; }
    }

    private Compiles() {}

    // What every object is made from besides its source: the compiler and its flags, and every header it may include.
    static MessageDigest common(String compiler, List<String> flags, List<Path> includes) throws IOException {
        MessageDigest all;
        try {
            all = MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
        all.update((compiler + "\n" + String.join("\n", flags) + "\n").getBytes(StandardCharsets.UTF_8));
        for (Path folder : includes) {
            List<Path> headers;
            try (Stream<Path> entries = Files.walk(folder)) {
                headers = entries.filter(file -> file.toString().endsWith(".hpp")).sorted().collect(Collectors.toList());
            }
            for (Path header : headers) {
                all.update((folder.relativize(header) + ":" + Files.size(header) + "\n").getBytes(StandardCharsets.UTF_8));
                all.update(Files.readAllBytes(header));
            }
        }
        return all;
    }

    // An object by what it is made from. One made before (by a build that was stopped, or by an earlier version of
    // the app) is used again.
    static String objectName(MessageDigest common, Path source) throws IOException {
        try {
            MessageDigest all = (MessageDigest) common.clone();
            all.update(Files.readAllBytes(source));
            return String.format("%064x.o", new BigInteger(1, all.digest()));
        } catch (CloneNotSupportedException e) {
            throw new IOException(e);
        }
    }

    // Those not made yet; the first that fails stops the rest. Those Android ended for want of memory run again, one
    // at a time.
    static void run(Compiler compiler, List<Compile> all, int jobs, Consumer<String> progress) throws IOException, InterruptedException {
        List<Compile> left = all.stream().filter(compile -> !compile.done()).collect(Collectors.toList());
        if (left.isEmpty()) return;
        List<Compile> killed = pass(compiler, left, jobs, all.size(), progress);
        if (!killed.isEmpty() && jobs > 1) killed = pass(compiler, killed, 1, all.size(), progress);
        if (!killed.isEmpty()) throw new KilledException();
    }

    // The compiles in `compiles` that were ended by Android; `total` files in all, the others done.
    private static List<Compile> pass(Compiler compiler, List<Compile> compiles, int jobs, int total,
            Consumer<String> progress) throws IOException, InterruptedException {
        List<Compile> killed = new ArrayList<>();
        ExecutorService pool = Executors.newFixedThreadPool(jobs);
        try {
            ExecutorCompletionService<Compile> finished = new ExecutorCompletionService<>(pool);
            for (Compile compile : compiles) {
                finished.submit(() -> {
                    try {
                        compiler.run(compile.command);
                        Files.move(compile.made, compile.object, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
                        return null;
                    } catch (KilledException e) {
                        return compile;
                    }
                });
            }
            for (int done = 0; done < compiles.size(); ++done) {
                progress.accept("Compiling: " + (total - compiles.size() + done - killed.size()) + " of " + total + " files done…");
                try {
                    Compile again = finished.take().get();
                    if (again != null) killed.add(again);
                } catch (ExecutionException e) {
                    Throwable cause = e.getCause();
                    if (cause instanceof IOException) throw (IOException) cause;
                    if (cause instanceof InterruptedException) throw (InterruptedException) cause;
                    throw new IOException("Native compilation failed: " + cause, cause);
                }
            }
        } finally {
            // The compilers still running stop (DeviceBuild.run ends them) before the folder they write to goes.
            pool.shutdownNow();
            boolean interrupted = false;
            while (!pool.isTerminated()) {
                try {
                    pool.awaitTermination(1, TimeUnit.MINUTES);
                } catch (InterruptedException e) {
                    interrupted = true;
                }
            }
            if (interrupted) Thread.currentThread().interrupt();
        }
        return killed;
    }

    // Objects of code that has changed since: no longer used.
    static void removeOthers(Path kept, List<Compile> used) throws IOException {
        List<Path> objects = used.stream().map(compile -> compile.object).collect(Collectors.toList());
        try (Stream<Path> entries = Files.list(kept)) {
            for (Path object : entries.filter(file -> !objects.contains(file)).collect(Collectors.toList())) Files.delete(object);
        }
    }

    // Why there isn't room for `bytes` where `free` are left; "" where there is, or where nobody knows.
    static String shortfall(String what, long bytes, long free) {
        if (free <= 0 || bytes <= free) return "";
        return what + " " + megabytes(bytes) + " of free space on this device, and " + megabytes(free) + " are free. Free some, then try again.";
    }

    private static String megabytes(long bytes) { return ((bytes + (1 << 20) - 1) >> 20) + " MB"; }
}
