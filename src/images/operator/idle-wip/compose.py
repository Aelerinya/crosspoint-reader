# compose.py ORIG ALIGNED OUT x0 y0 x1 y1: OUT = ORIG with the box taken from ALIGNED (its own silhouette + halo).
import sys
from PIL import Image, ImageFilter, ImageDraw
import numpy as np
A=Image.open(sys.argv[1]).convert('RGBA'); B=Image.open(sys.argv[2]).convert('L')
x0,y0,x1,y1=map(int,sys.argv[4:8])
b=np.array(B)<128
# background = white connected to the image border
bgm=Image.fromarray(np.where(b,0,255).astype(np.uint8)).copy(); ImageDraw.floodfill(bgm,(0,0),128); ImageDraw.floodfill(bgm,(297,594),128)
sil=np.array(bgm)!=128
sil=np.array(Image.fromarray((sil*255).astype(np.uint8)).filter(ImageFilter.MaxFilter(9)))>0
out=np.array(A).copy()
reg=np.zeros(b.shape,bool); reg[y0:y1,x0:x1]=True
v=np.where(b,0,255).astype(np.uint8)
for c in range(3): out[...,c]=np.where(reg,v,out[...,c])
out[...,3]=np.where(reg,np.where(sil,255,0),out[...,3])
Image.fromarray(out,'RGBA').save(sys.argv[3])
