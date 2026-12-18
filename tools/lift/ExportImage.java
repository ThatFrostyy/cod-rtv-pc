import ghidra.app.script.GhidraScript;
import ghidra.program.model.mem.*;
import ghidra.program.model.address.*;
import ghidra.program.model.reloc.*;
import java.io.*;
import java.util.*;

public class ExportImage extends GhidraScript {
  public void run() throws Exception {
    String out = getScriptArgs()[0];
    int size = 0x3d9df8;
    byte[] img = new byte[size];
    Memory mem = currentProgram.getMemory();
    for (MemoryBlock b : mem.getBlocks()) {
      if (!b.isInitialized() || b.getStart().getAddressSpace() != currentProgram.getAddressFactory().getDefaultAddressSpace()) continue;
      long s = b.getStart().getOffset(), n = b.getSize();
      if (s + n > size) continue;
      byte[] tmp = new byte[(int)n]; b.getBytes(b.getStart(), tmp);
      System.arraycopy(tmp, 0, img, (int)s, (int)n);
    }
    try (FileOutputStream fo = new FileOutputStream(out+"/image_base0.bin")) { fo.write(img); }
    List<long[]> rl = new ArrayList<>();
    for (Iterator<Relocation> it = currentProgram.getRelocationTable().getRelocations(); it.hasNext();) {
      Relocation r = it.next(); rl.add(new long[]{r.getAddress().getOffset(), r.getType()});
    }
    rl.sort((a,b)->Long.compare(a[0],b[0]));
    try (PrintWriter pw = new PrintWriter(out+"/relocs.txt")) { for (long[] r : rl) pw.println(r[0]+" "+r[1]); }
    println("wrote image "+size+" bytes, "+rl.size()+" relocs");
  }
}
