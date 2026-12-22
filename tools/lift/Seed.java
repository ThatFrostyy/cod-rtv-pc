import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.symbol.*;
import java.nio.file.*;
// Prepares the flat image for analysis. Switch jumps get their targets first: when Ghidra has to find a table
// itself it sometimes misses it, and every case then looks like a separate function.
// args: <function entries> <switch jumps, one "jump target target..." per line>
public class Seed extends GhidraScript {
  public void run() throws Exception {
    for (String l : Files.readAllLines(Paths.get(getScriptArgs()[1]))) {
      String[] f = l.split(" ");
      Address jump = toAddr(Long.parseLong(f[0],16));
      disassemble(jump);
      for (int i=1;i<f.length;i++) {
        Address target = toAddr(Long.parseLong(f[i],16));
        disassemble(target);
        getInstructionAt(jump).addMnemonicReference(target, RefType.COMPUTED_JUMP, SourceType.USER_DEFINED);
      }
    }
    int ok=0, bad=0;
    for (String l : Files.readAllLines(Paths.get(getScriptArgs()[0]))) {
      if (l.isBlank()) continue;
      Address a = toAddr(Long.parseLong(l.trim(),16));
      disassemble(a);
      if (getInstructionAt(a)!=null && createFunction(a,null)!=null) ok++; else bad++;
    }
    println("seeded ok="+ok+" failed="+bad);
  }
}
