from run import *
import time
bad=0; t0=time.time()
for s,fs in sets().items():
    for f in fs:
        R=Runner(f); p=prog(R.r)
        if len(sys.argv)>1 and sys.argv[1]=='props' and len(p)>3: continue
        try: R.run(); d=sum(1 for a in range(0,LS,16) if R.cpu.ls[a:a+16]!=R.r.ls1[a:a+16]); msg='ok' if d==0 else 'DIFF %d'%d
        except Exception as e: msg='ERR %s'%e
        if msg!='ok': bad+=1
        print(s,os.path.basename(f),'prog',''.join('%d,'%x for x in p)[:40],'steps',R.cpu.steps,msg,flush=True)
print('bad',bad,'time %.0f'%(time.time()-t0))
