// For each RVA arg: print the containing function and the strings it references (function-name hints).
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.data.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;

public class FuncStrings extends GhidraScript {
    @Override
    public void run() throws Exception {
        long base = currentProgram.getImageBase().getOffset();
        Listing listing = currentProgram.getListing();
        ReferenceManager rm = currentProgram.getReferenceManager();
        for (String a : getScriptArgs()) {
            Address addr = toAddr(base + Long.parseLong(a.replace("0x", ""), 16));
            Function f = getFunctionContaining(addr);
            if (f == null) { println("RVA " + a + ": no function"); continue; }
            println("RVA " + a + " in " + f.getName() + " @" + Long.toHexString(f.getEntryPoint().getOffset() - base) + " size " + f.getBody().getNumAddresses());
            int shown = 0;
            for (Address ins : f.getBody().getAddresses(true)) {
                for (Reference r : rm.getReferencesFrom(ins)) {
                    Data d = listing.getDataAt(r.getToAddress());
                    if (d != null && d.hasStringValue()) {
                        println("   str: " + d.getValue());
                        if (++shown >= 8) break;
                    }
                }
                if (shown >= 8) break;
            }
        }
    }
}
