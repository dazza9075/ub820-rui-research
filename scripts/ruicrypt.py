import subprocess, sys
def ecb_enc(key,b16):
    return subprocess.run(["openssl","enc","-e","-aes-128-ecb","-K",key.hex(),"-nopad"],input=b16,capture_output=True).stdout[:16]
def cbc(key,data,dec):
    op="-d" if dec else "-e"
    return subprocess.run(["openssl","enc",op,"-aes-128-cbc","-K",key.hex(),"-iv","00"*16,"-nopad"],input=data,capture_output=True).stdout
def decrypt(key,enc):
    n=len(enc); full=(n//16)*16; rem=n-full
    pt=cbc(key,enc[:full],True)
    if rem:
        ks=ecb_enc(key,enc[full-16:full]); pt+=bytes(a^b for a,b in zip(enc[full:],ks[:rem]))
    return pt
def encrypt(key,pt):
    n=len(pt); full=(n//16)*16; rem=n-full
    ct=cbc(key,pt[:full],False)
    if rem:
        ks=ecb_enc(key,ct[-16:]); ct+=bytes(a^b for a,b in zip(pt[full:],ks[:rem]))
    return ct
if __name__=="__main__":
    mode,keyhex,inf,outf=sys.argv[1],sys.argv[2],sys.argv[3],sys.argv[4]
    key=bytes.fromhex(keyhex); data=open(inf,"rb").read()
    out=decrypt(key,data) if mode=="dec" else encrypt(key,data)
    open(outf,"wb").write(out); print(f"{mode}: {len(data)}->{len(out)} bytes -> {outf}")
