import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.address.*;
public class Dis extends GhidraScript {
  public void run() throws Exception {
    String[] a = getScriptArgs();
    long s = Long.parseLong(a[0], 16), e = Long.parseLong(a[1], 16);
    Listing l = currentProgram.getListing();
    Address ad = toAddr(s);
    while (ad.getOffset() <= e) {
      Instruction i = l.getInstructionAt(ad);
      if (i == null) { println(ad + ": <none>"); ad = ad.add(4); continue; }
      println(ad + ": " + i);
      ad = ad.add(i.getLength());
    }
  }
}
