# rpcmp.py <run>: A, in-between, B side by side with differences; and where the in-between picture equals B although A differs
import sys, numpy as np
from PIL import Image
d='$W/runs/'+sys.argv[1]+'/frames/'
A=Image.open(d+'top_1.png').convert('RGB'); I=Image.open(d+'interp_00001.png').convert('RGB'); B=Image.open(d+'top_2.png').convert('RGB')
a,i,b=[np.asarray(x).astype(int) for x in (A,I,B)]
ab=np.abs(a-b).sum(2); ib=np.abs(i-b).sum(2); ai=np.abs(a-i).sum(2)
mov=ab>40
asB=mov&(ib<=6); asA=mov&(ai<=6)
print('moving px',int(mov.sum()),'in-between equals B there',int(asB.sum()),'equals A',int(asA.sum()),'| mean A-I %.2f I-B %.2f'%(ai.mean(),ib.mean()))
w,h=A.size
m=np.zeros((h,w,3),np.uint8); m[asB]=(255,60,60); m[asA]=(60,60,255)
im=Image.new('RGB',(w*4,h))
for k,x in enumerate((A,I,B,Image.fromarray(m))): im.paste(x,(k*w,0))
im.resize((w*4*2,h*2),Image.NEAREST).save(d+'cmp.png')
