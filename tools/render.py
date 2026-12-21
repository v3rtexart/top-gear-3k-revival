import sys
from PIL import Image
def tiles4bpp(data, cols=16, pal=None):
    n=len(data)//32; rows=(n+cols-1)//cols
    img=Image.new('RGB',(cols*8,rows*8))
    px=img.load()
    for t in range(n):
        b=data[t*32:(t+1)*32]
        for y in range(8):
            p0,p1,p2,p3=b[y*2],b[y*2+1],b[16+y*2],b[16+y*2+1]
            for x in range(8):
                s=7-x
                c=((p0>>s)&1)|(((p1>>s)&1)<<1)|(((p2>>s)&1)<<2)|(((p3>>s)&1)<<3)
                px[(t%cols)*8+x,(t//cols)*8+y]=pal[c] if pal else (c*17,c*17,c*17)
    return img
def palette(data):
    out=[]
    for i in range(0,len(data)-1,2):
        w=data[i]|data[i+1]<<8
        out.append(((w&31)*255//31,((w>>5)&31)*255//31,((w>>10)&31)*255//31))
    return out
if __name__=='__main__':
    mode,inp,outp=sys.argv[1:4]
    d=open(inp,'rb').read()
    if mode=='tiles':
        im=tiles4bpp(d, int(sys.argv[4]) if len(sys.argv)>4 else 16)
    else:
        pl=palette(d); n=len(pl); cols=16
        im=Image.new('RGB',(cols*12,((n+cols-1)//cols)*12))
        for i,c in enumerate(pl):
            for y in range(12):
                for x in range(12): im.putpixel(((i%cols)*12+x,(i//cols)*12+y),c)
    im=im.resize((im.width*2,im.height*2),Image.NEAREST); im.save(outp); print(outp,im.size)
