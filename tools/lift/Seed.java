import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import java.nio.file.*;
public class Seed extends GhidraScript {
  public void run() throws Exception {
    int ok=0, bad=0;
    for (String l : Files.readAllLines(Paths.get(getScriptArgs()[0]))) {
      if (l.isBlank()) continue;
      Address a = toAddr(Long.parseLong(l.trim(),16));
      if (disassemble(a)) { if (createFunction(a,null)!=null) ok++; else bad++; } else bad++;
    }
    println("seeded ok="+ok+" failed="+bad);
  }
}
