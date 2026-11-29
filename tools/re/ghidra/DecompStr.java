// Decompiles the functions that reference each string given (file of lines via @path). Prints C to the log.
import ghidra.app.decompiler.*;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.*;
import ghidra.program.model.symbol.*;
import java.util.*;

public class DecompStr extends GhidraScript {
    @Override
    public void run() throws Exception {
        println("DecompStr start");
        try { body(); } catch (Throwable t) { println("FAIL " + t); for (StackTraceElement e : t.getStackTrace()) println("  at " + e); }
    }
    private void body() throws Exception {
        List<String> list = new ArrayList<>();
        for (String a : getScriptArgs()) {
            if (a.startsWith("@")) list.addAll(java.nio.file.Files.readAllLines(java.nio.file.Paths.get(a.substring(1))));
            else list.add(a);
        }
        DecompInterface di = new DecompInterface();
        di.openProgram(currentProgram);
        long base = currentProgram.getImageBase().getOffset();
        Set<Function> done = new HashSet<>();
        for (String s : list) {
            if (s.isBlank()) continue;
            Function direct = null;
            if (s.startsWith("rva:")) {
                direct = getFunctionContaining(toAddr(base + Long.parseLong(s.substring(4), 16)));
            }
            List<Function> fs = new ArrayList<>();
            if (direct != null) fs.add(direct);
            else {
                Address a = currentProgram.getMemory().findBytes(currentProgram.getMinAddress(), (s + "\0").getBytes("ASCII"), null, true, monitor);
                if (a == null) { println("NOSTR " + s); continue; }
                for (Reference r : currentProgram.getReferenceManager().getReferencesTo(a)) {
                    Function f = getFunctionContaining(r.getFromAddress());
                    if (f != null) fs.add(f);
                }
            }
            for (Function f : fs) {
                if (!done.add(f)) continue;
                DecompileResults res = di.decompileFunction(f, 120, monitor);
                println("=== " + s + " -> " + f.getName() + " rva " + Long.toHexString(f.getEntryPoint().getOffset() - base));
                if (res.decompileCompleted()) println(res.getDecompiledFunction().getC());
                else println("decompile failed: " + res.getErrorMessage());
            }
        }
    }
}

