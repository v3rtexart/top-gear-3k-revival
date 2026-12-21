import sys
from PIL import Image
def render(d, bpp, cols=32):
    tb=8*bpp; n=len(d)//tb; rows=(n+cols-1)//cols
    im=Image.new('L',(cols*8,rows*8)); px=im.load()
    for t in range(n):
        b=d[t*tb:(t+1)*tb]
        for y in range(8):
            for x in range(8):
                s=7-x; c=0
                for pl in range(bpp):
                    byte=b[(pl//2)*16 + y*2 + (pl&1)]
                    c|=((byte>>s)&1)<<pl
                px[(t%cols)*8+x,(t//cols)*8+y]=c*255//((1<<bpp)-1)
    return im
def mode7(d, w=128):
    h=len(d)//w; im=Image.new('L',(w,h)); im.putdata([(v*37)&255 for v in d[:w*h]]); return im
f,mode,out=sys.argv[1:4]; d=open(f,'rb').read()
im = mode7(d, int(sys.argv[4]) if len(sys.argv)>4 else 128) if mode=='m7' else render(d,int(mode))
im=im.resize((im.width*2,im.height*2)); im.save(out); print(out, im.size)
