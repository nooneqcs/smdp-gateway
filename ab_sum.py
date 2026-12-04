import re,glob,sys,os,statistics
pfx=sys.argv[1]
def col(tag):
    v=[];pb=[];seen=set()
    for f in (glob.glob(f"/tmp/rx25_{pfx}_{tag}*.out")+
              glob.glob(f"/tmp/ab_{pfx}/*{pfx}_{tag}*.out")):
        b=os.path.basename(f)
        if b in seen: continue          # 原件/副本同名，只算一次
        seen.add(b)
        t=open(f,errors='ignore').read()
        v += [float(m.group(1)) for m in re.finditer(r"us/tick=([0-9.]+)",t)]
        pb+= [float(m.group(1)) for m in re.finditer(r"pkt/burst=([0-9.]+)",t)]
    return v,pb
a,apb=col("a"); b,bpb=col("b")
def f(nm,v):
    if not v: return f"{nm}: (no data)"
    sd=statistics.stdev(v) if len(v)>1 else 0.0
    return f"{nm}: n={len(v)} mean={statistics.mean(v):.4f} min={min(v):.4f} max={max(v):.4f} sd={sd:.4f}"
print(f("A",a)); print(f("B",b))
if a and b:
    ma,mb=statistics.mean(a),statistics.mean(b); dl=(mb-ma)/ma*100
    print(f"delta(B-A) = {dl:+.2f}%  ({'A faster' if dl>0 else 'B faster'})")
if apb and bpb:
    print(f"pkt/burst: A={statistics.mean(apb):.2f} B={statistics.mean(bpb):.2f}")
