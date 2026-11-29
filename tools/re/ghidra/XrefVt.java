// For each string given in script args: find referencing functions, then data references to those
// functions (vtable slots). Output: lines "STR ... FUNC ... REF ...".
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.*;
import ghidra.program.model.symbol.*;

public class XrefVt extends GhidraScript {
    @Override
    public void run() throws Exception {
        Memory mem = currentProgram.getMemory();
        ReferenceManager rm = currentProgram.getReferenceManager();
        FunctionManager fm = currentProgram.getFunctionManager();
        long base = currentProgram.getImageBase().getOffset();
        java.util.List<String> list = new java.util.ArrayList<>();
        for (String a0 : getScriptArgs()) {
            if (a0.startsWith("@")) list.addAll(java.nio.file.Files.readAllLines(java.nio.file.Paths.get(a0.substring(1))));
            else list.add(a0);
        }
        for (String s : list) {
            if (s.isBlank()) continue;
            byte[] pat = (s + "\0").getBytes("ASCII");
            Address a = mem.findBytes(currentProgram.getMinAddress(), pat, null, true, monitor);
            while (a != null) {
                println("STR " + s + " @rva " + Long.toHexString(a.getOffset() - base));
                for (Reference r : rm.getReferencesTo(a)) {
                    Function f = fm.getFunctionContaining(r.getFromAddress());
                    if (f == null) { println("  ref from " + r.getFromAddress() + " (no function)"); continue; }
                    long fr = f.getEntryPoint().getOffset() - base;
                    println("  FUNC " + f.getName() + " rva " + Long.toHexString(fr));
                    for (Reference fr2 : rm.getReferencesTo(f.getEntryPoint())) {
                        MemoryBlock b = mem.getBlock(fr2.getFromAddress());
                        Function caller = fm.getFunctionContaining(fr2.getFromAddress());
                        println("    REF from rva " + Long.toHexString(fr2.getFromAddress().getOffset() - base) + " block " + (b == null ? "?" : b.getName())
                            + " type " + fr2.getReferenceType() + (caller != null ? " in " + caller.getName() + " rva " + Long.toHexString(caller.getEntryPoint().getOffset() - base) : ""));
                    }
                }
                a = mem.findBytes(a.add(1), pat, null, true, monitor);
            }
        }
    }
}

