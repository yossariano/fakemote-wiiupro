#!/bin/sh
# build.sh FAKEMOTE-friiv.app: hook_bin.h for the plugin (the piece for the boot
# program, and the rest: the hook with ProMote behind it)
set -e
cd "$(dirname "$0")"; T=${DEVKITARM:-${DEVKITPRO:-/opt/devkitpro}/devkitARM}/bin/arm-none-eabi
python3 -I mkpayload.py "$1"
F="-mbig-endian -mcpu=arm926ej-s -marm -mno-unaligned-access -Os -fno-builtin -fno-tree-loop-distribute-patterns -ffreestanding -nostdlib -Wall -Wextra"
# (--use-blx: else calls between ARM and Thumb go by way of jumps with fixed addresses)
$T-gcc $F -mthumb -Wl,--use-blx -T link.ld entry.S hook.c payload.S -o hook.elf
$T-objcopy -O binary hook.elf hook.bin
! $T-nm hook.elf | grep -E '__.*(_from_arm|_from_thumb|veneer)' || exit 1
OWN=$($T-nm hook.elf | awk '$3=="own"{print $1}')
$T-gcc $F -T vc.ld vc.S vc.c -o vc.elf; $T-objcopy -O binary vc.elf vc.bin
VCNIN=$($T-nm vc.elf | awk '$3=="not_nintendont"{print $1}')
$T-gcc $F -Wl,-Ttext=0xFFFF630C boot.S -o boot.elf; $T-objcopy -O binary -j .text boot.elf boot.bin
$T-gcc $F -DWII_VC -Wl,-Ttext=0xFFFF64E4 boot.S -o vcboot.elf; $T-objcopy -O binary -j .text vcboot.elf vcboot.bin
sym() { $T-nm $1 | awk '$3~/^(boot_[abc]|c2w_entry|blob_end)$/{print $3"="$1}'; }
python3 -I - $(sym hook.elf) $(sym boot.elf) <<PY
import sys,struct
S={n:int(v,16) for n,v in (a.split('=') for a in sys.argv[1:])}; HOME=0x139A4000
rd=lambda n:open(n,'rb').read()
b=rd('hook.bin'); vc=rd('vc.bin'); pay=rd('payload.bin'); at=S['blob_end']-HOME; entry=S['c2w_entry']-HOME
assert len(b)%32==0 and len(b)<=0xC000 and b[at:at+len(pay)]==pay and not any(b[at+len(pay):]) and len(vc)%4==0
# (each boot piece ends with three words, for c2w_patch.c to fill in: size, sum, entry)
P={n:rd(n+'.bin') for n in ('boot','vcboot')}
for x in P.values(): assert x[-12:]==struct.pack('>3I',0,0,0x01200000)
assert len(P['boot'])==len(P['vcboot']) # the same but for three addresses: boot_a.. fit both
def arr(n,b):
    w=struct.unpack('>%dI'%(len(b)//4),b); return 'static const uint32_t %s[%d] = {\n'%(n,len(w))+''.join('    '+', '.join('0x%08x'%v for v in w[i:i+6])+',\n' for i in range(0,len(w),6))+'};\n'
own=int('$OWN',16)-HOME; assert own==80
nin=int('$VCNIN',16)-0x01200000; assert vc[nin:nin+4]==b'\0\0\0\1'
# (ProMote's layouts, ../../include/slots.h: the user's go there)
sl=b.find(b'PMSL\0\0\0\3'); assert sl>at and not sl&3 and b.count(b'PMSL')==1
open('hook_bin.h','w').write('/* Made by build.sh */\n#define OWN_AT %d\n#define HOOK_ENTRY %#x\n#define PAYLOAD_AT %#x /* in hook_bin; vc_bin goes before the same one */\n#define SLOTS_AT %#x\n#define VC_NINTENDONT_AT %#x /* in vc_bin */\n'%(own,entry,at,sl,nin)
    +''.join('#define %s %#x\n'%(n.upper(),S[n]-0xFFFF630C) for n in ('boot_a','boot_b','boot_c'))+arr('boot_bin',P['boot'])+arr('vcboot_bin',P['vcboot'])+arr('vc_bin',vc)+arr('hook_bin',b))
print('hook',at,'bytes, with ProMote',len(b),', Wii VC',len(vc),', boot piece',len(P['boot']))
PY
