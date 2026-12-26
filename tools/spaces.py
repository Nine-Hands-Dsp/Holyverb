#!/usr/bin/env python3
"""Prepare Source/RealSpaces.h : le debut de reverberation de deux lieux reels (modes HALL et ROOM).

   python3 tools/spaces.py <dossier des mesures .wav (48 kHz)> Source/RealSpaces.h

Mesures : bibliotheque OpenAIR (www.openairlib.net), Audiolab, University of York, licence Creative Commons Attribution 4.0
(auteurs et adresses dans CREDITS.txt). Fichiers d'origine, a convertir en 48 kHz stereo :
   church-patrington.wav        ortf_s1r1.wav
   stairwell-york.wav           stairwell_ortf.wav

Traitement : son direct retire, couleur du haut-parleur de mesure corrigee, reflexions isolees adoucies, image elargie
dans les graves et les mediums, gauche et droite au meme niveau, fondu vers le champ tardif du moteur. Reglages (couleur, fondus, niveaux) dans spaces_eq.json."""
import sys, json, os, numpy as np, scipy.signal as ss, soundfile as sf
FS=48000
SPACES=[ # nom, fichier, debut (ms) fondu d'entree (ms), duree naturelle (s), fin : debut et fin du fondu (ms)
 dict(id='hall',file='church-patrington.wav',cut=4.6,fade=2.0,t60=1.88,w0=30,w1=150,place="St Patrick's Church, Patrington"),
 dict(id='room',file='stairwell-york.wav',cut=2.2,fade=0.9,t60=1.02,w0=14,w1=64,place='Stairway, University of York')]
def minphase(f,db,n=4096):
    F=np.fft.rfftfreq(n,1/FS); g=np.interp(np.log2(np.maximum(F,10)),np.log2(f),db); L=g/20*np.log(10)
    c=np.fft.irfft(L); c[1:n//2]*=2; c[n//2+1:]=0; h=np.fft.irfft(np.exp(np.fft.rfft(c)))[:n//2]; h[n//4:]*=np.cos(np.linspace(0,np.pi/2,n//4)); return h
def soften(x,lim,t60):
    """reflexions isolees : jamais plus de lim dB au-dessus de la droite de decroissance du champ diffus, les deux cotes ensemble"""
    if not lim: return x
    e=(x**2).sum(1); t=np.arange(len(e))/FS; n=int(.0012*FS)|1; w=np.hanning(n+2)[1:-1]; w/=w.sum()
    a=ss.fftconvolve(e,w,'same'); z=(t>.030)&(t<.160); r=np.median((a*10**(6*t/t60))[z])*1.25*10**(-6*t/t60)
    g=np.minimum(1,np.sqrt(r*10**(lim/10)/np.maximum(a,1e-30))); k=np.hanning(int(.0016*FS)|1); return x*np.minimum(ss.fftconvolve(np.pad(g,40,mode='edge'),k/k.sum(),'same')[40:-40],1)[:,None]
def widen(x,w1):
    """largeur : dans les graves et les mediums, la prise de son du lieu est presque mono ; le cote remonte au niveau du centre, energie inchangee dans chaque bande"""
    c=np.array([40,50,63,80,100,125,160,200,250,315,400,500,630,800,1000,1250,1600,2000,2500,3150,4000,5000,6300,8000,10000,12500,16000,20000.]); n=1<<16
    m=.5*(x[:,0]+x[:,1]); d=.5*(x[:,0]-x[:,1]); w=np.ones(len(x)); k=int(w1*48); w[k:]=0; f=np.fft.rfftfreq(n,1/FS)
    P=[np.abs(np.fft.rfft(v*w,n))**2 for v in (m,d)]; b=[np.array([p[(f>=a/2**.25)&(f<a*2**.25)].sum() for a in c]) for p in P]      # demi-octave
    r=b[1]/b[0]; R=np.maximum(r,10**(np.interp(np.log2(c),np.log2([63,125,250,500,1000]),[-6,-3.3,-1.2,-.2,0])/10))
    gm=10*np.log10((1+r)/(1+R)); gd=10*np.log10(R*(1+r)/(r*(1+R))); m,d=[ss.fftconvolve(v,minphase(c,g))[:len(x)] for v,g in ((m,gm),(d,gd))]
    return np.stack([m+d,m-d],1)
def build(src,eq=None,window=True,over={}):
    out=[]
    for s in SPACES:
        s={**s,**over.get(s['id'],{})}
        h,fs=sf.read(os.path.join(src,s['file']),always_2d=True); assert fs==FS
        m=np.abs(h).max(1); on=int(np.argmax(m>.12*m.max())); a=on+int(s['cut']*48); b=int(s['fade']*48)
        x=h[a:a+int(.6*FS)].copy(); x[:b]*=(.5-.5*np.cos(np.pi*(np.arange(b)+.5)/b))[:,None]
        if eq and s['id'] in eq: g=minphase(*map(np.array,eq[s['id']])); x=np.stack([ss.fftconvolve(x[:,c],g)[:len(x)] for c in (0,1)],1)
        x=widen(soften(x,s.get('lim',0),s['t60']),s['w1'])
        if window:
            n1=int(s['w1']*48); t=np.arange(n1)/48; q=np.clip((t-s['w0'])/(s['w1']-s['w0']),0,1); x=x[:n1]*np.cos(q*np.pi/2)[:,None]
        else: x=x[:int(.45*FS)]
        n=int(s['w1']*48); e=(x[:n]**2).sum(0); x=x*np.sqrt(e.mean()/e)[None,:]            # gauche et droite au meme niveau
        x*=s.get('gain',1.0); out.append((s,x))
    return out
def write(path,spaces,comment=''):
    t='// Fichier produit par tools/spaces.py : debut de reverberation de deux lieux reels (48 kHz, 16 bits).\n// Mesures sous licence Creative Commons Attribution 4.0, credits et modifications dans CREDITS.txt.\n#pragma once\n#include <cstdint>\n\nnamespace holyverb { namespace realspaces {\n\nstruct Data { const int16_t* left; const int16_t* right; int length; float scale, t60; };   // t60 : duree naturelle du lieu (s)\nconstexpr int count = %d;\n\n'%len(spaces)
    rows=[]
    rng=np.random.default_rng(5); rng.random(43200)      # memes tables de HALL et ROOM que la version 1.11
    for s,x in spaces:
        pk=np.abs(x).max(); q=pk/32700
        for c,n in ((0,'L'),(1,'R')):
            v=np.clip(np.round(x[:,c]/q+(rng.random(len(x))-rng.random(len(x)))*.5),-32767,32767).astype(int)
            t+='// %s\ninline constexpr int16_t %s%s[%d] = {\n'%(s['place'],s['id'],n,len(v)); 
            t+='\n'.join(','.join(map(str,v[i:i+24]))+',' for i in range(0,len(v),24))+'\n};\n\n'
        rows.append('{ %sL, %sR, %d, %.6ef, %.3ff }'%(s['id'],s['id'],len(x),q,s['t60']))
    t+='inline const Data& data (int i)\n{\n    static const Data d[count] = {\n        '+',\n        '.join(rows)+' };\n    return d[i];\n}\n\n} }\n'
    open(path,'w').write(t)
if __name__=='__main__':
    here=os.path.dirname(os.path.abspath(__file__)); e=json.load(open(os.path.join(here,'spaces_eq.json'))) if os.path.exists(os.path.join(here,'spaces_eq.json')) else {}
    write(sys.argv[2],build(sys.argv[1],e.get('eq'),True,e.get('over',{})))
