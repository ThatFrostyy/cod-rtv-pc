import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.lang.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.pcode.*;
import java.io.*;
import java.nio.file.*;
import java.util.*;

public class Lift extends GhidraScript {
  static final long STUB_LO = 0x08810000L + 0x2b7904, STUB_HI = 0x08810000L + 0x2b80bc;
  Language lang; Listing L; FunctionManager fm;
  Set<Long> ptrTargets = new HashSet<>();
  Set<Long> funcEntries = new HashSet<>();
  int errors = 0;
  Map<String,Integer> errKinds = new TreeMap<>();

  void err(String k) { errors++; errKinds.merge(k,1,Integer::sum); }

  static String T(int sz)  { return sz==1?"u8": sz==2?"u16": sz==4?"u32": sz==8?"u64":"BADSZ"; }
  static String S(int sz)  { return sz==1?"s8": sz==2?"s16": sz==4?"s32": sz==8?"s64":"BADSZ"; }

  boolean isVfpuMn(String m) {
    return m.startsWith("v")||m.startsWith("lv")||m.startsWith("sv")||m.startsWith("mfv")||m.startsWith("mtv")||m.startsWith("bv");
  }
  static String mn(Instruction i) { return i.getMnemonicString().replaceFirst("^_",""); }
  static boolean isSlot(Instruction i) { return i.getMnemonicString().startsWith("_"); }

  // ---- varnode access ----
  Set<String> temps = new TreeSet<>();
  String regName(Varnode v) {
    Register r = lang.getRegister(v.getAddress(), v.getSize());
    return r==null? null : r.getName();
  }
  // returns C lvalue base for a register: e.g. c->r[4]
  String regBase(long off) {
    if (off < 0x80) return "c->r["+(off/4)+"]";
    if (off == 0x3000) return "c->hi";
    if (off == 0x3004) return "c->lo";
    if (off == 0x1210) return "c->fcsr";
    if (off >= 0x1000 && off < 0x1080) {
      // float regs: ghidra offsets are swapped per 8-byte pair; resolve by name
      return null;
    }
    return null;
  }
  Map<Long,String> fregByOff = new HashMap<>();
  String regExpr(Varnode v) {
    long off = v.getOffset();
    String base = regBase(off & ~3L);
    if (base == null && off >= 0x1000 && off < 0x1080) base = fregByOff.get(off & ~3L);
    if (base == null) { err("reg@"+Long.toHexString(off)); return "BADREG"; }
    return base;
  }
  String rd(Varnode v) {
    if (v.isConstant()) {
      long k = v.getOffset(); int sz = v.getSize();
      if (sz==8) return "((u64)0x"+Long.toHexString(k)+"ull)";
      long m = sz==4?0xffffffffL: sz==2?0xffffL:0xffL; k &= m;
      return "(("+T(sz)+")0x"+Long.toHexString(k)+"u)";
    }
    if (v.isUnique()) { String n = tmp(v); return n; }
    if (v.isRegister()) {
      String b = regExpr(v); int sz = v.getSize(); int sh = (int)(v.getOffset() & 3)*8;
      String e = b;
      if (sh != 0) e = "("+b+" >> "+sh+")";
      if (sz==4) return "(u32)"+e;
      return "(("+T(sz)+")"+e+")";
    }
    err("varnode-kind"); return "BADVN";
  }
  Map<Long,Integer> uniq = new HashMap<>();   // per-instruction: unique offset -> size written
  String uname(long off) { String n = "t"+Long.toHexString(off); temps.add("u64 "+n); return n; }
  String tmp(Varnode v) {   // read view of a unique varnode
    long off = v.getOffset(); int sz = v.getSize();
    for (Map.Entry<Long,Integer> e : uniq.entrySet()) {
      long o = e.getKey(); int osz = e.getValue();
      if (off >= o && off + sz <= o + osz) {
        String n = uname(o); long sh = (off - o) * 8;
        String x = sh == 0 ? n : "("+n+" >> "+sh+")";
        return "(("+T(sz)+")"+x+")";
      }
    }
    return "(("+T(sz)+")"+uname(off)+")";
  }
  String wr(Varnode v, String expr) {
    int sz = v.getSize();
    if (v.isUnique()) {
      long off = v.getOffset(); String n = uname(off); Integer prev = uniq.get(off);
      if (prev != null && prev > sz) { long m = sz==1?0xffL: sz==2?0xffffL: 0xffffffffL;
        return n+" = ("+n+" & ~(u64)0x"+Long.toHexString(m)+"ull) | (u64)("+T(sz)+")("+expr+");"; }
      uniq.put(off, sz);
      return n+" = (u64)("+T(sz)+")("+expr+");";
    }
    if (v.isRegister()) {
      long off = v.getOffset();
      if ((off & ~3L) == 0) return "(void)("+expr+");"; // $zero
      String b = regExpr(v);
      if (sz==4 && (off&3)==0) return b+" = (u32)("+expr+");";
      int sh = (int)(off&3)*8; long m = (sz==2?0xffffL:0xffL) << sh;
      return b+" = ("+b+" & 0x"+Long.toHexString(~m & 0xffffffffL)+"u) | ((u32)("+T(sz)+")("+expr+") << "+sh+");";
    }
    err("wr-kind"); return "BADWR;";
  }
  String f(Varnode v) { return "bf("+rd(v)+")"; }          // read as float
  String wf(Varnode o, String fe) { return wr(o, "fb("+fe+")"); }

  int entryJumps = 0;
  String lab(long a) { return "L_"+Long.toHexString(a); }

  // body of a single instruction. emits C lines into sb. returns true if control may fall through.
  boolean liftIns(Instruction ins, StringBuilder sb, Set<Long> labelsNeeded, Set<Long> body, Set<Long> bodyTargets, boolean[] usedFallThrough) throws Exception {
    PcodeOp[] ops = ins.getPcode();
    long A = ins.getAddress().getOffset();
    uniq.clear();
    // detect jr ra with vfpu partial-store slot
    for (PcodeOp op : ops) if (op.getOpcode()==PcodeOp.CALLOTHER) {
      String nm = lang.getUserDefinedOpName((int)op.getInput(0).getOffset());
      if (nm.startsWith("vfpu")) {
        if (!mn(ins).equals("jr")) { err("vfpu-in-slot:"+mn(ins)); sb.append("    /* VFPU in slot of "+mn(ins)+" unsupported */\n"); return true; }
        Instruction slot = ins.getNext();
        sb.append("    vfpu_exec(c, 0x"+Long.toHexString(word(slot))+"u);\n    return;\n");
        return false;
      }
    }
    // collect which op indices are branch targets inside the instruction
    Set<Integer> relTargets = new HashSet<>();
    for (int i=0;i<ops.length;i++) {
      PcodeOp op = ops[i];
      if ((op.getOpcode()==PcodeOp.BRANCH||op.getOpcode()==PcodeOp.CBRANCH) && op.getInput(0).isConstant())
        relTargets.add(i + (int)op.getInput(0).getOffset());
    }
    boolean falls = true;
    for (int i=0;i<=ops.length;i++) {
      if (relTargets.contains(i)) sb.append("  P"+Long.toHexString(A)+"_"+i+":;\n");
      if (i==ops.length) break;
      PcodeOp op = ops[i]; Varnode o = op.getOutput(); Varnode[] in = op.getInputs();
      String s = null;
      switch (op.getOpcode()) {
        case PcodeOp.COPY: s = wr(o, rd(in[0])); break;
        case PcodeOp.INT_ADD: s = wr(o, rd(in[0])+" + "+rd(in[1])); break;
        case PcodeOp.INT_SUB: s = wr(o, rd(in[0])+" - "+rd(in[1])); break;
        case PcodeOp.INT_MULT: s = wr(o, rd(in[0])+" * "+rd(in[1])); break;
        case PcodeOp.INT_AND: s = wr(o, rd(in[0])+" & "+rd(in[1])); break;
        case PcodeOp.INT_OR:  s = wr(o, rd(in[0])+" | "+rd(in[1])); break;
        case PcodeOp.INT_XOR: s = wr(o, rd(in[0])+" ^ "+rd(in[1])); break;
        case PcodeOp.INT_NEGATE: s = wr(o, "~"+rd(in[0])); break;
        case PcodeOp.INT_2COMP: s = wr(o, "-"+rd(in[0])); break;
        case PcodeOp.INT_LEFT:  s = wr(o, "SHL"+bits(in[0])+"("+rd(in[0])+", "+rd(in[1])+")"); break;
        case PcodeOp.INT_RIGHT: s = wr(o, "SHR"+bits(in[0])+"("+rd(in[0])+", "+rd(in[1])+")"); break;
        case PcodeOp.INT_SRIGHT:s = wr(o, "SRA"+bits(in[0])+"("+rd(in[0])+", "+rd(in[1])+")"); break;
        case PcodeOp.INT_ZEXT:  s = wr(o, rd(in[0])); break;
        case PcodeOp.INT_SEXT:  s = wr(o, "("+S(o.getSize())+")("+S(in[0].getSize())+")"+rd(in[0])); break;
        case PcodeOp.INT_EQUAL:    s = wr(o, rd(in[0])+" == "+rd(in[1])); break;
        case PcodeOp.INT_NOTEQUAL: s = wr(o, rd(in[0])+" != "+rd(in[1])); break;
        case PcodeOp.INT_LESS:      s = wr(o, rd(in[0])+" < "+rd(in[1])); break;
        case PcodeOp.INT_LESSEQUAL: s = wr(o, rd(in[0])+" <= "+rd(in[1])); break;
        case PcodeOp.INT_SLESS:      s = wr(o, "("+S(in[0].getSize())+")"+rd(in[0])+" < ("+S(in[1].getSize())+")"+rd(in[1])); break;
        case PcodeOp.INT_SLESSEQUAL: s = wr(o, "("+S(in[0].getSize())+")"+rd(in[0])+" <= ("+S(in[1].getSize())+")"+rd(in[1])); break;
        case PcodeOp.BOOL_NEGATE: s = wr(o, "!"+rd(in[0])); break;
        case PcodeOp.INT_DIV:  s = wr(o, "UDIV"+bits(in[0])+"("+rd(in[0])+", "+rd(in[1])+")"); break;
        case PcodeOp.INT_REM:  s = wr(o, "UREM"+bits(in[0])+"("+rd(in[0])+", "+rd(in[1])+")"); break;
        case PcodeOp.INT_SDIV: s = wr(o, "SDIV"+bits(in[0])+"("+rd(in[0])+", "+rd(in[1])+")"); break;
        case PcodeOp.INT_SREM: s = wr(o, "SREM"+bits(in[0])+"("+rd(in[0])+", "+rd(in[1])+")"); break;
        case PcodeOp.SUBPIECE: s = wr(o, "SHR"+bits(in[0])+"("+rd(in[0])+", "+(in[1].getOffset()*8)+")"); break;
        case PcodeOp.LZCOUNT:  s = wr(o, "CLZ32("+rd(in[0])+")"); break;
        case PcodeOp.FLOAT_ADD:  s = wf(o, f(in[0])+" + "+f(in[1])); break;
        case PcodeOp.FLOAT_SUB:  s = wf(o, f(in[0])+" - "+f(in[1])); break;
        case PcodeOp.FLOAT_MULT: s = wf(o, f(in[0])+" * "+f(in[1])); break;
        case PcodeOp.FLOAT_DIV:  s = wf(o, f(in[0])+" / "+f(in[1])); break;
        case PcodeOp.FLOAT_NEG:  s = wf(o, "-"+f(in[0])); break;
        case PcodeOp.FLOAT_ABS:  s = wf(o, "fabsf("+f(in[0])+")"); break;
        case PcodeOp.FLOAT_SQRT: s = wf(o, "sqrtf("+f(in[0])+")"); break;
        case PcodeOp.FLOAT_EQUAL:     s = wr(o, f(in[0])+" == "+f(in[1])); break;
        case PcodeOp.FLOAT_LESS:      s = wr(o, f(in[0])+" < "+f(in[1])); break;
        case PcodeOp.FLOAT_LESSEQUAL: s = wr(o, f(in[0])+" <= "+f(in[1])); break;
        case PcodeOp.FLOAT_INT2FLOAT: s = wf(o, "(float)("+S(in[0].getSize())+")"+rd(in[0])); break;
        case PcodeOp.FLOAT_TRUNC: s = wr(o, "F2I_TRUNC("+f(in[0])+")"); break;
        case PcodeOp.FLOAT_FLOOR: s = wf(o, "floorf("+f(in[0])+")"); break;
        case PcodeOp.FLOAT_CEIL:  s = wf(o, "ceilf("+f(in[0])+")"); break;
        case PcodeOp.FLOAT_ROUND: s = wf(o, "nearbyintf("+f(in[0])+")"); break;
        case PcodeOp.LOAD:  s = wr(o, "LD"+(o.getSize()*8)+"("+rd(in[1])+")"); break;
        case PcodeOp.STORE: s = "ST"+(in[2].getSize()*8)+"("+rd(in[1])+", "+rd(in[2])+");"; break;
        case PcodeOp.BRANCH: {
          if (in[0].isConstant()) { s = "goto P"+Long.toHexString(A)+"_"+(i+(int)in[0].getOffset())+";"; }
          else s = branchTo(in[0].getOffset(), body, labelsNeeded);
          falls = false; break;
        }
        case PcodeOp.CBRANCH: {
          String cond = rd(in[1]);
          if (in[0].isConstant()) s = "if ("+cond+") goto P"+Long.toHexString(A)+"_"+(i+(int)in[0].getOffset())+";";
          else s = "if ("+cond+") { "+branchTo(in[0].getOffset(), body, labelsNeeded)+" }";
          break;
        }
        case PcodeOp.BRANCHIND: {
          StringBuilder d = new StringBuilder("{ u32 tgt = "+rd(in[0])+"; switch (tgt) {");
          for (long t : bodyTargets) { d.append(" case 0x"+Long.toHexString(t)+"u: goto "+lab(t)+";"); labelsNeeded.add(t); }
          d.append(" default: call_ind(c, tgt); return; } }");
          s = d.toString(); falls = false; break;
        }
        case PcodeOp.CALL: {
          long t = in[0].getOffset();
          if (t>=STUB_LO && t<STUB_HI) s = "hle_stub(c, 0x"+Long.toHexString(t)+"u);";
          else if (funcEntries.contains(t)) s = "f_"+String.format("%08x",t)+"(c);";
          else { err("call-nonfunc"); s = "guest_bad_call(c, 0x"+Long.toHexString(t)+"u);"; }
          break;
        }
        case PcodeOp.CALLIND: s = "call_ind(c, "+rd(in[0])+");"; break;
        case PcodeOp.RETURN: s = "return;"; falls = false; break;
        case PcodeOp.CALLOTHER: {
          String nm = lang.getUserDefinedOpName((int)in[0].getOffset());
          if (nm.equals("cacheOp")) s = "/* cache */;";
          else if (nm.equals("trap")) s = "guest_trap(c, 0x"+Long.toHexString(A)+"u);";
          else { err("userop:"+nm); s = "/* UNSUPPORTED userop "+nm+" */;"; }
          break;
        }
        default: err("op:"+op.getMnemonic()); s = "/* UNSUPPORTED "+op.getMnemonic()+" */;";
      }
      sb.append("    ").append(s).append("\n");
    }
    return falls;
  }
  static String bits(Varnode v) { return String.valueOf(v.getSize()*8); }
  long word(Instruction i) throws Exception { byte[] b = i.getBytes(); return ((b[3]&0xffL)<<24)|((b[2]&0xffL)<<16)|((b[1]&0xffL)<<8)|(b[0]&0xffL); }

  String branchTo(long t, Set<Long> body, Set<Long> labelsNeeded) {
    if (body.contains(t)) { labelsNeeded.add(t); return "goto "+lab(t)+";"; }
    if (t>=STUB_LO && t<STUB_HI) return "hle_stub(c, 0x"+Long.toHexString(t)+"u); return;";
    if (funcEntries.contains(t)) return "f_"+String.format("%08x",t)+"(c); return;";
    err("branch-outside-nofunc"); return "guest_bad_call(c, 0x"+Long.toHexString(t)+"u); return;";
  }


  boolean isStub(long t) { return t>=STUB_LO && t<STUB_HI; }
  Instruction insAt(long t) {
    Address a = toAddr(t);
    Instruction i = L.getInstructionAt(a);
    if (i == null) { try { disassemble(a); } catch (Exception e) {} i = L.getInstructionAt(a); }
    return i;
  }
  void closure(TreeMap<Long,Instruction> code, long entry) {
    boolean grew = true; int rounds = 0;
    while (grew && rounds++ < 4) {
      grew = false;
      ArrayDeque<Instruction> work = new ArrayDeque<>(code.values());
      while (!work.isEmpty()) {
        Instruction ins = work.poll();
        List<Long> next = new ArrayList<>();
        ghidra.program.model.symbol.FlowType ft = ins.getFlowType();
        if (!ft.isCall()) for (Address f : ins.getFlows()) next.add(f.getOffset());
        Address fa = ins.getFallThrough(); if (fa != null) next.add(fa.getOffset());
        for (long t : next) {
          if (code.containsKey(t) || funcEntries.contains(t) || isStub(t)) continue;
          Instruction ti = insAt(t); if (ti == null) continue;
          code.put(t, ti); work.add(ti); grew = true;
        }
      }
      // switch-table targets that live inside this function's address span but were never reached
      if (!code.isEmpty()) {
        long lo = code.firstKey(), hi = code.lastKey();
        for (long t : ptrTargets) {
          if (t < lo || t > hi || code.containsKey(t) || funcEntries.contains(t)) continue;
          Instruction ti = insAt(t); if (ti == null) continue;
          code.put(t, ti); grew = true;
        }
      }
    }
  }
  void prepassCallTargets() throws Exception {
    for (int round=0; round<6; round++) {
      Set<Long> missing = new TreeSet<>();
      for (Instruction i : L.getInstructions(true)) {
        if (!i.getFlowType().isCall()) continue;
        for (Address f : i.getFlows()) { long t = f.getOffset(); if (!funcEntries.contains(t) && !isStub(t) && t != 0) missing.add(t); }
      }
      if (missing.isEmpty()) return;
      for (long t : missing) {
        Address a = toAddr(t);
        if (L.getInstructionAt(a) == null) disassemble(a);
        if (L.getInstructionAt(a) != null && createFunction(a, null) != null) funcEntries.add(t);
        else funcEntries.add(t); // still treat as entry to avoid infinite loop
      }
      println("prepass: added call-target functions: "+missing.size());
    }
  }

  public void run() throws Exception {
    String[] a = getScriptArgs();
    String outDir = a[0]; int nfiles = Integer.parseInt(a[1]);
    lang = currentProgram.getLanguage(); L = currentProgram.getListing(); fm = currentProgram.getFunctionManager();
    for (Register r : lang.getRegisters()) {
      String n = r.getName();
      if (n.matches("f\\d+") && r.getBitLength()==32) fregByOff.put((long)r.getOffset(), "c->f["+n.substring(1)+"]");
    }
    for (String l : Files.readAllLines(Paths.get(a[2]))) if (!l.isBlank()) ptrTargets.add(Long.parseLong(l.trim(),16));
    for (Function fn : fm.getFunctions(true)) funcEntries.add(fn.getEntryPoint().getOffset());
    if (a.length > 3) for (String l : Files.readAllLines(Paths.get(a[3]))) { if (l.isBlank()) continue; long t = Long.parseLong(l.trim(),16);
      Address ad = toAddr(t); if (L.getInstructionAt(ad) == null) disassemble(ad);
      if (!funcEntries.contains(t)) { if (createFunction(ad, null) != null) {} funcEntries.add(t); } }
    prepassCallTargets();
    // Data-referenced code addresses that no function body reaches (accessors/callbacks Ghidra never discovered) become functions.
    for (int round = 0; round < 4; round++) {
      Set<Long> covered = new HashSet<>();
      for (Function fn : fm.getFunctions(true)) {
        long e = fn.getEntryPoint().getOffset(); TreeMap<Long,Instruction> cd = new TreeMap<>();
        Instruction e0 = insAt(e); if (e0 != null) cd.put(e, e0); closure(cd, e); covered.addAll(cd.keySet());
      }
      int added = 0;
      for (long t : new TreeSet<>(ptrTargets)) {
        if (covered.contains(t) || funcEntries.contains(t)) continue;
        Address ad = toAddr(t); if (L.getInstructionAt(ad) == null) disassemble(ad);
        if (L.getInstructionAt(ad) == null) continue;
        createFunction(ad, null); funcEntries.add(t); added++;
      }
      println("orphan ptr-target functions added: "+added);
      if (added == 0) break;
      prepassCallTargets();
    }
    List<Function> funcs = new ArrayList<>();
    for (Function fn : fm.getFunctions(true)) { funcs.add(fn); funcEntries.add(fn.getEntryPoint().getOffset()); }
    funcs.sort(Comparator.comparingLong(fn->fn.getEntryPoint().getOffset()));
    PrintWriter[] out = new PrintWriter[nfiles];
    for (int i=0;i<nfiles;i++) { out[i]=new PrintWriter(new BufferedWriter(new FileWriter(outDir+"/lifted_"+i+".c"),1<<20)); out[i].println("#include \"gen_funcs.h\""); }
    long totalIns = 0; int nf = 0;
    for (Function fn : funcs) {
      long entry = fn.getEntryPoint().getOffset();
      TreeMap<Long,Instruction> code = new TreeMap<>();
      { Instruction e0 = insAt(entry); if (e0 != null) code.put(entry, e0); }
      closure(code, entry);
      Set<Long> body = code.keySet();
      List<Instruction> list = new ArrayList<>(code.values());
      Set<Long> bodyTargets = new TreeSet<>();
      for (long t : ptrTargets) if (body.contains(t) && t != entry) bodyTargets.add(t);
      Set<Long> labels = new TreeSet<>();
      StringBuilder sb = new StringBuilder(); temps.clear();
      for (int k=0;k<list.size();k++) {
        Instruction ins = list.get(k); long A = ins.getAddress().getOffset();
        StringBuilder isb = new StringBuilder();
        boolean falls;
        String m = mn(ins);
        if (isVfpuMn(m) && !m.startsWith("bv")) {
          isb.append("    vfpu_exec(c, 0x"+Long.toHexString(word(ins))+"u);\n"); falls = true;
        } else if (m.startsWith("bv")) {
          // VFPU conditional branch with delay slot (likely forms skip slot when not taken)
          Instruction slot = ins.getNext();
          boolean likely = m.endsWith("l");
          long tgt = ins.getFlows()[0].getOffset();
          isb.append("    { int cc = vfpu_branch_cond(c, 0x"+Long.toHexString(word(ins))+"u);\n");
          StringBuilder ss = new StringBuilder(); if (isVfpuMn(mn(slot))) ss.append("    vfpu_exec(c, 0x"+Long.toHexString(word(slot))+"u);\n"); else liftIns(slot, ss, labels, body, bodyTargets, null);
          if (likely) isb.append("      if (cc) {\n"+ss+"      }\n"); else isb.append(ss.toString());
          isb.append("      if (cc) { "+branchTo(tgt, body, labels)+" } }\n"); falls = true;
        } else {
          falls = liftIns(ins, isb, labels, body, bodyTargets, null);
        }
        if (k==0 || labels.contains(A) || true) { /* labels decided after */ }
        sb.append("  /*").append(Long.toHexString(A)).append(" ").append(m).append("*/ ").append("A_").append(Long.toHexString(A)).append(":\n").append(isb);
        if (falls) {
          Address ft = ins.getFallThrough();
          long fta = ft==null ? A+4 : ft.getOffset();
          long nextA = (k+1<list.size()) ? list.get(k+1).getAddress().getOffset() : -1;
          if (fta != nextA) {
            if (body.contains(fta)) { labels.add(fta); sb.append("    goto "+lab(fta)+";\n"); }
            else sb.append("    "+branchTo(fta, body, labels)+"\n");
          }
        }
        totalIns++;
      }
      // finalize: convert A_ markers to real labels only where needed
      String body_s = sb.toString();
      StringBuilder fin = new StringBuilder();
      long firstA = -1; labels.add(entry);
      for (String line : body_s.split("\n", -1)) {
        int ix = line.indexOf("A_");
        if (line.startsWith("  /*") && ix > 0 && line.endsWith(":")) {
          long addr = Long.parseLong(line.substring(ix+2, line.length()-1), 16);
          if (firstA < 0) firstA = addr;
          if (labels.contains(addr)) fin.append("  "+lab(addr)+":;\n");
          continue;
        }
        fin.append(line).append("\n");
      }
      PrintWriter w = out[nf % nfiles]; nf++;
      w.println("void f_"+String.format("%08x",entry)+"(CPU* c) {");
      w.println("  FN_ENTER(0x"+Long.toHexString(entry)+"u);");
      for (String t : temps) w.println("  "+t+";");
      if (firstA >= 0 && firstA != entry) { w.println("  goto "+lab(entry)+";   /* body has blocks below the entry */"); entryJumps++; }
      w.print(fin);
      w.println("}");
    }
    for (PrintWriter w : out) w.close();
    try (PrintWriter h = new PrintWriter(outDir+"/gen_funcs.h")) {
      h.println("#include \"rtv_rt.h\"");
      for (Function fn : funcs) h.println("void f_"+String.format("%08x",fn.getEntryPoint().getOffset())+"(CPU* c);");
    }
    try (PrintWriter h = new PrintWriter(outDir+"/gen_table.c")) {
      h.println("#include \"gen_funcs.h\"");
      h.println("const FuncEntry g_func_table[] = {");
      for (Function fn : funcs) h.println("  {0x"+Long.toHexString(fn.getEntryPoint().getOffset())+"u, f_"+String.format("%08x",fn.getEntryPoint().getOffset())+"},");
      h.println("};\nconst unsigned g_func_table_n = "+funcs.size()+";");
    }
    println("entry-jumps="+entryJumps+" LIFT functions="+funcs.size()+" instructions="+totalIns+" errors="+errors+" kinds="+errKinds);
  }
}
