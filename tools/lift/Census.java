import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;
import java.io.*;
import java.util.*;

public class Census extends GhidraScript {
  public void run() throws Exception {
    String out = getScriptArgs().length>0 ? getScriptArgs()[0] : "/tmp/census";
    new File(out).mkdirs();
    // functions
    PrintWriter fw = new PrintWriter(out+"/functions.txt");
    int nf=0, ext=0;
    for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
      if (f.isExternal()) { ext++; continue; }
      nf++;
      fw.println(f.getEntryPoint()+" "+f.getBody().getNumAddresses()+" "+f.getName());
    }
    fw.close();
    // mnemonic histogram
    Map<String,Integer> h = new TreeMap<>();
    int total=0, vfpu=0;
    InstructionIterator it = currentProgram.getListing().getInstructions(true);
    while (it.hasNext()) {
      Instruction i = it.next(); String m = i.getMnemonicString();
      h.merge(m,1,Integer::sum); total++;
    }
    PrintWriter hw = new PrintWriter(out+"/mnemonics.txt");
    for (var e : h.entrySet()) hw.println(e.getKey()+" "+e.getValue());
    hw.close();
    // imports / external symbols
    PrintWriter iw = new PrintWriter(out+"/imports.txt");
    SymbolIterator si = currentProgram.getSymbolTable().getExternalSymbols();
    while (si.hasNext()) { Symbol s = si.next(); iw.println(s.getParentNamespace().getName()+" "+s.getName()); }
    iw.close();
    println("functions="+nf+" external="+ext+" instructions="+total+" distinct_mnemonics="+h.size());
  }
}
