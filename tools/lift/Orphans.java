import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import java.nio.file.*;
public class Orphans extends GhidraScript {
  public void run() throws Exception {
    int added=0, inside=0, fail=0;
    for (String l : Files.readAllLines(Paths.get(getScriptArgs()[0]))) {
      if (l.isBlank()) continue;
      Address a = toAddr(Long.parseLong(l.trim(),16));
      if (getFunctionContaining(a) != null) { inside++; continue; }
      if (disassemble(a) && createFunction(a,null)!=null) added++; else fail++;
    }
    println("orphan ptr targets: added="+added+" insideExisting="+inside+" failed="+fail);
    println("total functions="+currentProgram.getFunctionManager().getFunctionCount());
  }
}
