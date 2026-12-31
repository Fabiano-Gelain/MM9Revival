// Ghidra headless script: decompile every function of the current program into one text file.
// Usage (via tools/ghidra/decomp.cmd): analyzeHeadless <projdir> <proj> -import <pe> -postScript DecompAll.java <out.c>
// Each function starts with a line "//== <entry VA> <name> size=<bytes>" so the output can be grepped by address.
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.program.model.listing.Function;
import java.io.PrintWriter;

public class DecompAll extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        String out = args.length > 0 ? args[0] : currentProgram.getName() + ".c";
        // Optional args[1]: text file of hex VAs (one per line, '#' comments) for entry points the auto-analysis
        // missed, e.g. functions stored only as immediates in a table.
        java.util.List<String> extra = new java.util.ArrayList<>();
        if (args.length > 1 && new java.io.File(args[1]).exists()) {
            for (String line : java.nio.file.Files.readAllLines(java.nio.file.Paths.get(args[1]))) {
                String t = line.replaceAll("#.*", "").trim();
                if (!t.isEmpty()) extra.add(t.split("\\s+")[0]);
            }
        }
        for (String s : extra) {
            ghidra.program.model.address.Address a = toAddr(Long.parseLong(s.replace("0x", ""), 16));
            if (getFunctionAt(a) == null) {
                disassemble(a);
                Function old = getFunctionContaining(a);
                if (old != null && !old.getEntryPoint().equals(a)) {
                    removeFunction(old);
                }
                createFunction(a, null);
            }
        }
        DecompInterface ifc = new DecompInterface();
        ifc.openProgram(currentProgram);
        int n = 0;
        try (PrintWriter w = new PrintWriter(out, "UTF-8")) {
            for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
                if (monitor.isCancelled()) break;
                w.printf("//== %s %s size=%d%n", f.getEntryPoint(), f.getName(), f.getBody().getNumAddresses());
                DecompileResults r = ifc.decompileFunction(f, 60, monitor);
                if (r != null && r.decompileCompleted()) {
                    w.println(r.getDecompiledFunction().getC());
                } else {
                    w.println("// decompile failed");
                }
                n++;
            }
        }
        println("DecompAll: " + n + " functions -> " + out);
    }
}
