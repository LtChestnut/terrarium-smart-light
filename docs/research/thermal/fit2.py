import csv, numpy as np
from scipy.optimize import curve_fit
D=__import__("os").path.dirname(__import__("os").path.abspath(__file__))+"/"
def load(n):
    r=list(csv.DictReader(open(D+n+".csv"))); return np.array([float(x["t_s"]) for x in r]), np.array([float(x["ntc_c"]) for x in r]), [x["host_time"] for x in r]
tb,Tb,hb=load("baseline"); tc,Tc,hc=load("cooldown"); tf,Tf,hf=load("full_100pct"); tw,Tw,hw=load("worst_white100_rgb255")
print("times", hb[0],hb[-1],"|",hf[0],hf[-1],"|",hw[0],hw[-1],"|",hc[0],hc[-1], "cool T0",Tc[0],"Tend",Tc[-1], "n",len(tc))
Tamb=Tb[-5:].mean(); print("Tamb baseline", Tamb)
f1=lambda t,Ta,A,tau: Ta+A*np.exp(-t/tau)
p,c=curve_fit(f1,tc,Tc,p0=[24,55,300]); print("cool 1exp free Ta",p.round(2),np.sqrt(np.diag(c)).round(2),"rms",np.sqrt(np.mean((f1(tc,*p)-Tc)**2)).round(3))
f1a=lambda t,A,tau: Tamb+A*np.exp(-t/tau)
p,c=curve_fit(f1a,tc,Tc,p0=[55,300]); print("cool 1exp Ta fixed",p.round(2),"rms",np.sqrt(np.mean((f1a(tc,*p)-Tc)**2)).round(3))
f2a=lambda t,A1,t1,A2,t2: Tamb+A1*np.exp(-t/t1)+A2*np.exp(-t/t2)
p2,c2=curve_fit(f2a,tc,Tc,p0=[10,60,45,350],maxfev=50000); print("cool 2exp Ta fixed",p2.round(2),np.sqrt(np.diag(c2)).round(2),"rms",np.sqrt(np.mean((f2a(tc,*p2)-Tc)**2)).round(3))
f2=lambda t,Ta,A1,t1,A2,t2: Ta+A1*np.exp(-t/t1)+A2*np.exp(-t/t2)
p3,c3=curve_fit(f2,tc,Tc,p0=[24,10,60,45,350],maxfev=50000); print("cool 2exp Ta free",p3.round(2),np.sqrt(np.diag(c3)).round(2),"rms",np.sqrt(np.mean((f2(tc,*p3)-Tc)**2)).round(3))
# heating fits with taus fixed: T = Tinf + A1 e^-t/t1 + A2 e^-t/t2 (linear LSQ)
def heatfit(t,T,taus):
    X=np.column_stack([np.ones_like(t)]+[np.exp(-t/x) for x in taus]); b,res,_,_=np.linalg.lstsq(X,T,rcond=None)
    return b, np.sqrt(np.mean((X@b-T)**2))
for lab,taus in [("1exp",[curve_fit(f1a,tc,Tc,p0=[55,300])[0][1]]),("2exp",[p2[1],p2[3]])]:
    for n,t,T in [("white100",tf,Tf),("worst",tw,Tw)]:
        b,r=heatfit(t,T,taus); print(lab,n,"Tinf %.1f dT %.1f"%(b[0],b[0]-Tamb),"amps",b[1:].round(1),"rms %.3f"%r)
# tau sensitivity
for tau in [300,350,400,450,500]:
    out=[]
    for n,t,T in [("white100",tf,Tf),("worst",tw,Tw)]:
        b,r=heatfit(t,T,[p2[1],tau]); out.append("%s Tinf %.1f rms %.2f"%(n,b[0],r))
    print("slow tau",tau,out)
