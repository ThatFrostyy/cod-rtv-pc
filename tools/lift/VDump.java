import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.regex.*;
// Writes Ghidra's disassembly of every distinct VFPU word in the lifted code, for tools/run_vfpu_selftest.sh.
// args: <dir with lifted_*.c> <out.txt>
public class VDump extends GhidraScript {
  public void run() throws Exception {
    Set<Long> want = new HashSet<>();
    Pattern word = Pattern.compile("vfpu_exec\\(c, 0x([0-9a-f]+)u\\)");
    try (DirectoryStream<Path> files = Files.newDirectoryStream(Paths.get(getScriptArgs()[0]), "lifted_*.c")) {
      for (Path p : files) for (Matcher m = word.matcher(Files.readString(p)); m.find();) want.add(Long.parseLong(m.group(1),16));
    }
    Map<Long,String> out = new TreeMap<>();
    InstructionIterator it = currentProgram.getListing().getInstructions(true);
    while (it.hasNext()) { Instruction i = it.next();
      byte[] b = i.getBytes(); if (b.length != 4) continue;
      long w = ((b[3]&0xffL)<<24)|((b[2]&0xffL)<<16)|((b[1]&0xffL)<<8)|(b[0]&0xffL);  // little endian
      if (want.contains(w) && !out.containsKey(w)) out.put(w, i.toString()); }
    try (PrintWriter p = new PrintWriter(getScriptArgs()[1])) { for (var e : out.entrySet()) p.printf("%08x %s%n", e.getKey(), e.getValue()); }
  }
}
