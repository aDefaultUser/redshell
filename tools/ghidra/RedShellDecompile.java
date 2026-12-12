// Export the functions in RedShell's linked PowerPC image using Broadway instruction semantics.
//@category RedShell

import java.math.BigInteger;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.*;
import java.util.concurrent.atomic.AtomicInteger;

import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileOptions;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSet;
import ghidra.program.model.listing.FlowOverride;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.FunctionManager;
import ghidra.program.model.pcode.JumpTable;
import ghidra.program.model.symbol.SourceType;
import ghidra.util.task.TaskMonitor;

public class RedShellDecompile extends GhidraScript {
    private record Work(Function function, Path file) {}
    private final List<Work> pending = new ArrayList<>();
    private final AtomicInteger next = new AtomicInteger();
    private final AtomicInteger completed = new AtomicInteger();
    private final ConcurrentLinkedQueue<String> failed = new ConcurrentLinkedQueue<>();

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        Path dir = Path.of(args[0]);
        int workers = Integer.parseInt(args[1]);
        Files.createDirectories(dir.resolve("raw"));
        List<String> rows = Files.readAllLines(dir.resolve("functions.tsv"));
        FunctionManager functions = currentProgram.getFunctionManager();
        // On PAL the startup routine loads the small-data bases into r2 and r13.
        if (getInt(toAddr(0x8000628cL)) == 0x3c408038 && getInt(toAddr(0x80006290L)) == 0x6042efa0 &&
            getInt(toAddr(0x80006294L)) == 0x3da08038 && getInt(toAddr(0x80006298L)) == 0x61adcc00) {
            setBase("r2", 0x8038efa0L);
            setBase("r13", 0x8038cc00L);
        }
        List<String> globals = Files.readAllLines(dir.resolve("globals.tsv"));
        for (String row : globals.subList(1, globals.size())) {
            String[] fields = row.split("\t");
            Address address = toAddr(Long.parseLong(fields[0], 16));
            if (currentProgram.getMemory().contains(address)) {
                createLabel(address, fields[1], true, SourceType.IMPORTED);
            }
        }
        for (String row : rows.subList(1, rows.size())) {
            String[] fields = row.split("\t");
            Address entry = toAddr(Long.parseLong(fields[0], 16));
            Address end = toAddr(Long.parseLong(fields[1], 16) - 1);
            AddressSet body = new AddressSet(entry, end);
            Function f = functions.getFunctionAt(entry);
            if (f == null) {
                f = functions.createFunction(fields[3], entry, body, SourceType.IMPORTED);
            } else {
                if (!f.getName().equals(fields[3])) f.setName(fields[3], SourceType.IMPORTED);
                if (!f.getBody().equals(body)) f.setBody(body);
            }
            Path file = dir.resolve("raw").resolve(fields[0] + ".c");
            pending.add(new Work(f, file));
        }
        AddressSet branches = new AddressSet();
        List<String> calls = Files.readAllLines(dir.resolve("tailcalls.tsv"));
        for (String row : calls.subList(1, calls.size())) {
            branches.add(toAddr(Long.parseLong(row.split("\t")[0], 16)));
        }
        if (!branches.isEmpty()) {
            DisassembleCommand cmd = new DisassembleCommand(branches, null, false);
            cmd.enableCodeAnalysis(false);
            if (!cmd.applyTo(currentProgram, monitor)) throw new IllegalStateException(cmd.getStatusMsg());
            for (Address branch : branches.getAddresses(true)) {
                Instruction ins = getInstructionAt(branch);
                if (ins == null || !ins.getFlowType().isJump()) {
                    throw new IllegalStateException("Missing tail branch at " + branch);
                }
                ins.setFlowOverride(FlowOverride.CALL_RETURN);
            }
        }
        println("Applied " + branches.getNumAddresses() + " tail calls");
        int installed = 0;
        List<String> switches = Files.readAllLines(dir.resolve("switches.tsv"));
        for (String row : switches.subList(1, switches.size())) {
            String[] fields = row.split("\t");
            Address branch = toAddr(Long.parseLong(fields[0], 16));
            Function owner = functions.getFunctionContaining(branch);
            if (owner == null) continue;
            ArrayList<Address> targets = new ArrayList<>();
            for (int i = 1; i < fields.length; ++i) {
                targets.add(toAddr(Long.parseLong(fields[i], 16)));
            }
            // Do not add edges to a different function for ambiguous table bounds.
            if (targets.stream().allMatch(owner.getBody()::contains)) {
                new JumpTable(branch, targets, true, 0).writeOverride(owner);
                ++installed;
            }
        }
        println("Applied " + installed + " of " + (switches.size() - 1) + " switch tables");
        println("Prepared " + pending.size() + " functions");
        ExecutorService pool = Executors.newFixedThreadPool(workers);
        try {
            List<Future<Void>> jobs = new ArrayList<>();
            for (int i = 0; i < workers; ++i) jobs.add(pool.submit(this::decompile));
            for (Future<Void> job : jobs) job.get();
        } finally {
            pool.shutdownNow();
        }
        Files.write(dir.resolve("failures.tsv"), failed);
        println("Export complete: " + completed.get() + " decompiled, " + failed.size() + " failed");
        if (!failed.isEmpty()) throw new IllegalStateException("See failures.tsv");
    }

    private void setBase(String register, long value) throws Exception {
        currentProgram.getProgramContext().setValue(currentProgram.getRegister(register),
            toAddr(0x80000000L), toAddr(0x817fffffL), BigInteger.valueOf(value));
    }

    private Void decompile() throws Exception {
        DecompInterface decompiler = new DecompInterface();
        try {
            DecompileOptions options = new DecompileOptions();
            options.grabFromProgram(currentProgram);
            decompiler.setOptions(options);
            decompiler.toggleSyntaxTree(false);
            decompiler.toggleCCode(true);
            if (!decompiler.openProgram(currentProgram)) throw new IllegalStateException(decompiler.getLastMessage());
            for (int i; (i = next.getAndIncrement()) < pending.size();) {
                monitor.checkCancelled();
                Work item = pending.get(i);
                DecompileResults result = decompiler.decompileFunction(item.function(), 60, TaskMonitor.DUMMY);
                if (!result.decompileCompleted() || result.getDecompiledFunction() == null) {
                    failed.add(item.function().getEntryPoint() + "\t" + result.getErrorMessage());
                    continue;
                }
                String code = result.getDecompiledFunction().getC();
                Path temp = item.file().resolveSibling(item.file().getFileName() + ".tmp");
                Files.writeString(temp, code);
                Files.move(temp, item.file(), StandardCopyOption.REPLACE_EXISTING);
                int n = completed.incrementAndGet();
                if (n % 1000 == 0) println(n + " of " + pending.size());
            }
        } finally {
            decompiler.dispose();
        }
        return null;
    }
}
