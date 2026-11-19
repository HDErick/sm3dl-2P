import struct,sys
def f24(v):
    if v==0: return 0.0
    s=-1.0 if v>>23 else 1.0; e=((v>>16)&0x7F)-63; m=v&0xFFFF
    if ((v>>16)&0x7F)==0 and m==0: return 0.0
    return s*(1+m/65536.0)*2.0**e
def draws(path):
    d=open(path,'rb').read(); p=8; out=[]
    reg={}; f=[(0,0,0,0)]*96; st={'idx':0,'wide':0,'buf':[]}
    def uword(w):
        st['buf'].append(w)
        if len(st['buf'])<(4 if st['wide'] else 3): return
        b=st['buf']; st['buf']=[]
        if st['wide']: v=tuple(struct.unpack('<f',struct.pack('<I',b[k]))[0] for k in (3,2,1,0))
        else:
            v=(f24(b[2]&0xFFFFFF), f24(((b[1]&0xFFFF)<<8)|(b[2]>>24)), f24(((b[0]&0xFF)<<16)|(b[1]>>16)), f24(b[0]>>8))
        if st['idx']<96: f[st['idx']]=v; st.setdefault('wr',set()).add(st['idx'])
        st['idx']+=1
    def wr(i,v,mask):
        if i==0x2C0: st['idx']=v&0xFF; st['wide']=v>>31; st['buf']=[]
        elif 0x2C1<=i<=0x2C8: uword(v)
        else: reg[i]=v
        if i in (0x22E,0x22F) and v:
            out.append((reg.get(0x227,0),reg.get(0x228,0),reg.get(0x22A,0),reg.get(0x203,0),reg.get(0x85,0),reg.get(0x2BA,0)&0xFFFF,reg.get(0x107,0)&1,list(f),sorted(st.get('wr',set())),reg.get(0x82,0),{k:reg.get(k,0) for k in (0x80,0x82,0x83,0x85,0x8E,0x92,0x93,0x95,0x96,0x9A,0x9B,0x9D,0x9E,0x100,0x101,0x104,0x107,0x200,0x227,0x228,0x22A,0x25E,0x2BA,0x40,0x6F,0x47,0x4D,0x4E)}))
            st['wr']=set()
    regions=[]
    lists=[]
    while p+8<=len(d):
        t,n=struct.unpack_from('<II',d,p); p+=8
        if t==5: lists.append(d[p+8:p+n])
        if t==7: regions.append((0x1F000000,n,p))
        if t==6:
            base,sz=struct.unpack_from('<II',d,p); regions.append((base,sz,p+8))
        p+=n
    def mem(va,n):
        for base,sz,off in regions:
            if base<=va and va+n<=base+sz: return d[off+va-base:off+va-base+n]
        return None
    def vaddr(pa):
        if 0x20000000<=pa<0x30000000: return pa-0x20000000+0x14000000
        if 0x18000000<=pa<0x18600000: return pa-0x18000000+0x1F000000
        return 0
    def run(buf):
        n=0
        while buf is not None and n<5000:
            n+=1
            words=struct.unpack_from('<%dI'%(len(buf)//4),buf,0)
            i=0; nxt=None
            while i+1<len(words):
                data=words[i]; h=words[i+1]; i+=2
                idn=h&0xFFFF; mask=(h>>16)&0xF; extra=(h>>20)&0xFF; cons=h>>31
                ids=[idn]+[(idn+1+k if cons else idn) for k in range(extra)]
                vals=[data]+list(words[i:i+extra]); i+=extra
                if extra&1: i+=1
                jumped=False
                for a,v in zip(ids,vals):
                    wr(a,v,mask)
                    if a in (0x23C,0x23D):
                        k=a-0x23C
                        nxt=mem(vaddr(reg.get(0x23A+k,0)<<3),reg.get(0x238+k,0)<<3); jumped=True
                if jumped: break
            buf=nxt
    marks=[]
    for l in lists:
        marks.append(len(out)); run(l)
    out.append(marks)
    return out
def frames(path):
    o=draws(path); marks=o.pop()
    # frame = lists 0..3, 4..7
    return o[marks[0]:marks[4]], o[marks[4]:marks[8]] if len(marks)>8 else o[marks[4]:]
if __name__=='__main__':
    a,b=frames(sys.argv[1])
    print(len(a),len(b))
    import pickle; pickle.dump((a,b),open(sys.argv[1]+'.pkl','wb'))
