"""payload.bin from ProMote's static hooks build (FAKEMOTE-friiv.app)"""
import struct,sys
d=open(sys.argv[1],'rb').read(); u=lambda o,n=1:struct.unpack_from('>%dI'%n,d,o)
ph=[u(u(0x1c)[0]+32*i,8) for i in range(struct.unpack_from('>H',d,0x2c)[0])]
text,data=[p for p in ph if p[0]==1 and p[2]>=0x13970000]
assert text[2]==text[3]==0x13970000 and data[2]==data[3] and text[4]==text[5] and not (text[4]|data[4]|data[5])&3
assert text[6]>>20==data[6]>>20==15 and text[6]&7==5 and data[6]&7==6 and data[2]+data[5]<=0x139A3000
n=next(p for p in ph if p[0]==4); note=u(n[1],13); assert note[:4]==(0,0x28,6,11) and note[6]==text[2]
i=d.find(b'FKMV'); assert i>=16 and d.count(b'FKMV')==1 and u(i+4)[0]==3; rec,host=u(i+8,2); assert data[2]<=rec<=data[2]+data[5]-80
assert data[2]<=host<data[2]+data[4]-4 and u(data[1]+host-data[2],2)==(0x138b5004,0)
v=text[2]+i-16-text[1]; assert u(i-16)[0]==u(i-8)[0]==0xE51FF004
open('payload.bin','wb').write(struct.pack('>9I',text[2],text[4],data[2],data[4],data[5],v,v+8,rec,host)+struct.pack('>10I',*note[3:])+d[text[1]:text[1]+text[4]]+d[data[1]:data[1]+data[4]])
