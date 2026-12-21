import sys
d=open(sys.argv[1],'rb').read()
print("size",len(d), "copier hdr" if len(d)%1024==512 else "no copier hdr")
for name,base in (("LoROM",0x7FC0),("HiROM",0xFFC0)):
    h=d[base:base+32]
    title=h[:21].decode('ascii','replace')
    mode,ctype,rsz,ramsz,region,dev,ver=h[21],h[22],h[23],h[24],h[25],h[26],h[27]
    cc=int.from_bytes(h[28:30],'little'); ck=int.from_bytes(h[30:32],'little')
    print(f"{name}: '{title}' map={mode:02X} type={ctype:02X} rom={1<<rsz if rsz<16 else rsz}KB ram={ramsz} region={region} dev={dev:02X} ver={ver} chk={ck:04X} comp={cc:04X} ok={(cc^ck)==0xFFFF}")
    vec=d[base+32:base+64]
    v=[int.from_bytes(vec[i:i+2],'little') for i in range(0,32,2)]
    print("  native NMI=%04X IRQ=%04X | emu RESET=%04X NMI=%04X"%(v[5],v[7],v[14],v[13]))
s=sum(d)&0xFFFF; print("computed checksum %04X"%s)
