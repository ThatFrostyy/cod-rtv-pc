import ghidra.app.script.GhidraScript;
import ghidra.program.model.mem.*;
import ghidra.program.model.reloc.*;
import java.util.*;

public class Blocks extends GhidraScript {
  public void run() throws Exception {
    println("imagebase="+currentProgram.getImageBase()+" lang="+currentProgram.getLanguageID());
    for (MemoryBlock b : currentProgram.getMemory().getBlocks())
      println(String.format("%-28s %s-%s init=%b", b.getName(), b.getStart(), b.getEnd(), b.isInitialized()));
    RelocationTable rt = currentProgram.getRelocationTable();
    println("relocs="+rt.getSize());
    Map<Integer,Integer> types=new TreeMap<>(); int n=0;
    for (Iterator<Relocation> it=rt.getRelocations(); it.hasNext();) { Relocation r=it.next(); types.merge(r.getType(),1,Integer::sum); if(n++<6) println("  "+r.getAddress()+" type="+r.getType()+" status="+r.getStatus()+" vals="+Arrays.toString(r.getValues())); }
    println("types="+types);
  }
}
