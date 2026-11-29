// Ghidra pre-script: disable the memory-hungry analyzers for a 60 MB game binary.
import ghidra.app.script.GhidraScript;
import java.util.Map;

public class LeanAnalysis extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] off = {
            "Decompiler Parameter ID", "Decompiler Switch Analysis", "Call Convention ID",
            "Aggressive Instruction Finder", "Embedded Media", "Stack", "Non-Returning Functions - Discovered",
            "Windows x86 PE RTTI Analyzer", "Demangler Microsoft", "Create Address Tables",
            "Variadic Function Signature Override", "Condense Filler Bytes", "Function ID",
            "Library Identification", "Shared Return Calls"
        };
        Map<String, String> opts = getCurrentAnalysisOptionsAndValues(currentProgram);
        for (String o : off) {
            if (opts.containsKey(o)) { setAnalysisOption(currentProgram, o, "false"); println("disabled: " + o); }
        }
    }
}
