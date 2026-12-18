import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.pcode.*;
import ghidra.program.model.lang.*;
import java.util.*;
public class Survey extends GhidraScript {
  public void run() throws Exception {
    Language lang = currentProgram.getLanguage();
    Map<String,Integer> ops=new TreeMap<>(), uops=new TreeMap<>(), regs=new TreeMap<>(), uopMn=new TreeMap<>();
    Map<Integer,Integer> usz=new TreeMap<>(), rsz=new TreeMap<>();
    InstructionIterator it = currentProgram.getListing().getInstructions(true);
    int n=0;
    while (it.hasNext()) {
      Instruction ins = it.next(); String mn = ins.getMnemonicString().replaceFirst("^_","");
      boolean vfpu = mn.startsWith("v")||mn.startsWith("lv")||mn.startsWith("sv")||mn.startsWith("mfv")||mn.startsWith("mtv")||mn.startsWith("bv");
      if (vfpu) continue;
      for (PcodeOp op : ins.getPcode()) {
        ops.merge(op.getMnemonic(),1,Integer::sum);
        if (op.getOpcode()==PcodeOp.CALLOTHER) {
          String name = lang.getUserDefinedOpName((int)op.getInput(0).getOffset());
          uops.merge(name,1,Integer::sum); uopMn.merge(name+" <- "+mn,1,Integer::sum);
        }
        List<Varnode> vs = new ArrayList<>(Arrays.asList(op.getInputs())); if (op.getOutput()!=null) vs.add(op.getOutput());
        for (Varnode v : vs) {
          if (v.isRegister()) { Register r = lang.getRegister(v.getAddress(), v.getSize()); String nm = r!=null? r.getName() : "UNK@"+Long.toHexString(v.getOffset())+"/"+v.getSize(); regs.merge(nm+"@"+Long.toHexString(v.getOffset())+"/"+v.getSize(),1,Integer::sum); }
          else if (v.isUnique()) usz.merge(v.getSize(),1,Integer::sum);
        }
      }
    }
    println("OPS "+ops); println("USERS "+uops); println("USERMN "+uopMn); println("UNIQUE_SIZES "+usz);
    StringBuilder sb=new StringBuilder(); for (var e:regs.entrySet()) sb.append(e.getKey()).append("=").append(e.getValue()).append(" "); println("REGS "+sb);
  }
}
