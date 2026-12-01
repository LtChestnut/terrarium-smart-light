import csv, numpy as np
import matplotlib; matplotlib.use("Agg"); import matplotlib.pyplot as plt
D=__import__("os").path.dirname(__import__("os").path.abspath(__file__))+"/"
hs=lambda h: sum(int(v)*m for v,m in zip(h.split(":"),(3600,60,1)))
def load(n):
    r=list(csv.DictReader(open(D+n+".csv"))); return np.array([float(x["t_s"]) for x in r]), np.array([float(x["ntc_c"]) for x in r]), np.array([hs(x["host_time"]) for x in r],float)
runs=[("baseline","Off (baseline)","#257de0"),("full_100pct","White 100 %","#f47230"),("worst_white100_rgb255","White 100 % + RGB full","#00b894"),("cooldown","Cool-down, all off","#f2a600")]
Tamb=24.03; t1,t2=119.9,397.9
H0=load("baseline")[2][0]
fig,ax=plt.subplots(figsize=(9,5)); fig.patch.set_facecolor("white")
for n,lab,c in runs:
    t,T,h=load(n); x=(h-H0)/60
    ax.plot(x,T,color=c,lw=2,label=lab)
    if n in("full_100pct","worst_white100_rgb255"):
        X=np.column_stack([np.ones_like(t),np.exp(-t/t1),np.exp(-t/t2)]); b=np.linalg.lstsq(X,T,rcond=None)[0]
        te=np.linspace(0,2400,300); xe=x[0]+te/60
        ax.plot(xe,b[0]+b[1]*np.exp(-te/t1)+b[2]*np.exp(-te/t2),color="#6b6b6b",lw=1,ls="--")
        ax.text(xe[-1]+0.3,b[0],f"{b[0]:.0f} °C\n(extrapolated)",fontsize=8,color="#333",va="center")
    if n=="cooldown":
        te=t; ax.plot(x,Tamb+17.45*np.exp(-te/t1)+38.7*np.exp(-te/t2),color="#6b6b6b",lw=1,ls="--")
for y,l in [(60,"firmware derate start 60 °C"),(85,"85 °C: pixel / X5R / USB-C rating, test cutoff")]:
    ax.axhline(y,color="#9c9c9c",lw=1,ls=":"); ax.text(36,y-2.8,l,fontsize=8,color="#555")
ax.set_xlabel("time (min)"); ax.set_ylabel("NTC RT1 (°C)")
ax.set_title("Bare board in free air, no heatsink, 2026-12-01 (dashed: two-time-constant fits)",fontsize=10)
for s in ("top","right"): ax.spines[s].set_visible(False)
ax.grid(alpha=0.25); ax.legend(fontsize=8,frameon=False,loc="lower right"); ax.set_xlim(0,58); ax.set_ylim(15,95)
fig.tight_layout(); fig.savefig(D+"thermal_test.png",dpi=120)
