import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.pcode.*;
import ghidra.program.model.address.*;
public class PcodeDump extends GhidraScript {
  void dump(Instruction ins) {
    println(ins.getAddress()+"  "+ins);
    for (PcodeOp op : ins.getPcode()) println("      "+op);
  }
  public void run() throws Exception {
    Listing L = currentProgram.getListing();
    String[] want = getScriptArgs();
    for (String w : want) {
      Address a = toAddr(Long.parseLong(w,16));
      Instruction ins = L.getInstructionAt(a);
      for (int i=0;i<12 && ins!=null;i++) { dump(ins); ins = ins.getNext(); }
      println("-----");
    }
    // find first lv.q, vtfm4.q, a jr with non-ra, mfc1, c.lt.s sample
    String[] seek={"lv.q","vtfm4.q","vdot.t","jalr","mfv","bc1t","cvt.w.s","vcmp.s","clz","ext"};
    InstructionIterator it = L.getInstructions(true);
    java.util.Set<String> seen=new java.util.HashSet<>();
    while (it.hasNext()) { Instruction i=it.next(); String m=i.getMnemonicString();
      for (String s:seek) if (m.equals(s) && seen.add(s)) { println("=== sample "+s); dump(i);} 
      if (m.equals("jr") && !i.toString().contains("ra") && seen.add("jr_other")) {println("=== sample jr other"); dump(i);} }
  }
}
