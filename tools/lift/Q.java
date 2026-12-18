import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
public class Q extends GhidraScript { public void run() throws Exception {
  for (String s : getScriptArgs()) { Address a = toAddr(Long.parseLong(s,16)); Function fn = getFunctionContaining(a); Instruction i = getInstructionAt(a);
    println("Q "+s+" ins="+(i==null?"NONE":i.toString())+" func="+(fn==null?"none":fn.getEntryPoint()+"+"+(a.getOffset()-fn.getEntryPoint().getOffset())+" size="+fn.getBody().getNumAddresses())); } } }
