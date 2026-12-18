import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import java.util.*;
public class Mn extends GhidraScript { public void run() throws Exception {
  Map<String,Integer> h=new TreeMap<>(); InstructionIterator it=currentProgram.getListing().getInstructions(true);
  while(it.hasNext()){Instruction i=it.next(); String m=i.getMnemonicString().replaceFirst("^_",""); h.merge(m,1,Integer::sum);}
  StringBuilder sb=new StringBuilder(); for(var e:h.entrySet()) sb.append(e.getKey()+"="+e.getValue()+" "); println("MN "+sb);
}}
