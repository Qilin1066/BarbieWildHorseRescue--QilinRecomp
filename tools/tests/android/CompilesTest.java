package io.github.qilin1066.wildhorserescue;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;

// The Android app's compiles, on a PC with no Android: CompilesTest <empty folder> (run.sh beside it).
final class CompilesTest {
    private static void check(boolean good, String what) {
        if (!good) throw new AssertionError(what);
    }

    private static List<Compiles.Compile> compiles(Path root, Path kept, String header, String... sources) throws IOException {
        Path include = Files.createDirectories(root.resolve("include"));
        Files.writeString(include.resolve("guest.hpp"), header);
        List<Compiles.Compile> all = new ArrayList<>();
        for (String text : sources) {
            Path source = Files.writeString(root.resolve("source-" + all.size()), text), made = root.resolve("made-" + all.size());
            all.add(new Compiles.Compile(List.of(made.toString()), made,
                kept.resolve(Compiles.objectName(Compiles.common("zig", List.of("-O2"), List.of(include)), source))));
        }
        return all;
    }

    public static void main(String[] arguments) throws Exception {
        Path root = Files.createDirectories(Path.of(arguments[0])), kept = Files.createDirectories(root.resolve("objects"));
        AtomicInteger ran = new AtomicInteger();
        Compiles.Compiler good = command -> { ran.incrementAndGet(); Files.writeString(Path.of(command.get(0)), "object"); };
        List<Compiles.Compile> all = compiles(root, kept, "one", "a", "b", "c");
        Compiles.run(good, all, 2, text -> {});
        check(ran.getAndSet(0) == 3 && all.stream().allMatch(Compiles.Compile::done), "all compiled");
        Compiles.run(good, compiles(root, kept, "one", "a", "changed", "c"), 2, text -> {});
        check(ran.getAndSet(0) == 1, "only the changed one compiled");
        all = compiles(root, kept, "two", "a", "b", "c");
        Compiles.run(good, all, 2, text -> {});
        check(ran.getAndSet(0) == 3, "another header compiles all again");
        Compiles.removeOthers(kept, all);
        check(kept.toFile().list().length == 3, "those no longer used are gone");

        // One Android ends beside others is made again alone; one it ends alone too is said as what it is.
        List<Compiles.Compile> more = compiles(root, kept, "three", "a", "b", "c", "d");
        List<String> once = new ArrayList<>();
        Compiles.run(command -> {
            synchronized (once) {
                if (command.get(0).endsWith("1") && !once.contains("killed")) { once.add("killed"); throw new Compiles.KilledException(); }
            }
            good.run(command);
        }, more, 3, text -> {});
        check(more.stream().allMatch(Compiles.Compile::done), "made again alone");
        String said = "";
        try {
            Compiles.run(command -> { throw new Compiles.KilledException(); }, compiles(root, kept, "four", "a", "b"), 2, text -> {});
        } catch (Compiles.KilledException e) {
            said = e.getMessage();
        }
        check(said.contains("memory runs short"), "killed again: " + said);
        said = "";
        List<Compiles.Compile> five = compiles(root, kept, "five", "a", "b");
        try {
            Compiles.run(command -> {
                if (command.get(0).endsWith("1")) throw new IOException("wrong");
                good.run(command);
            }, five, 1, text -> {});
        } catch (IOException e) {
            said = e.getMessage();
        }
        check(said.equals("wrong") && five.get(0).done(), "a compiler's error: " + said);

        check(Compiles.shortfall("It needs", 5 << 20, 3 << 20).startsWith("It needs 5 MB of free space on this device, and 3 MB are free."), "too little room");
        check(Compiles.shortfall("It needs", 5, 5).isEmpty() && Compiles.shortfall("It needs", 5, 0).isEmpty(), "room, or unknown");
        check(VulkanSupport.enough(0x00403000) && !VulkanSupport.enough(0x00402000), "Vulkan 1.3");
        check(VulkanSupport.status(0x00401000).contains("Vulkan 1.1"), "the version it has");
        System.out.println("Compiles: ok");
    }
}
