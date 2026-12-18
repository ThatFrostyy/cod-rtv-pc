import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import java.io.*;
import java.util.*;
public class VDump extends GhidraScript {
  public void run() throws Exception {
    Set<Long> want = new HashSet<>();
    for (String l : new String(java.nio.file.Files.readAllBytes(new File(getScriptArgs()[0]).toPath())).split("\n")) if (!l.isBlank()) want.add(Long.parseLong(l.trim(),16));
    Map<Long,String> out = new TreeMap<>();
    InstructionIterator it = currentProgram.getListing().getInstructions(true);
    while (it.hasNext()) { Instruction i = it.next();
      byte[] b = i.getBytes(); if (b.length != 4) continue;
      long w = ((b[3]&0xffL)<<24)|((b[2]&0xffL)<<16)|((b[1]&0xffL)<<8)|(b[0]&0xffL);  // little endian
      if (want.contains(w) && !out.containsKey(w)) out.put(w, i.toString()); }
    try (PrintWriter p = new PrintWriter(getScriptArgs()[1])) { for (var e : out.entrySet()) p.printf("%08x %s%n", e.getKey(), e.getValue()); }
  }
}
