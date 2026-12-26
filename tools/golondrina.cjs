// La Golondrina. Independent drawing in model units (x forward, y port, z up).
// Regenerate from the source tree with node tools/golondrina.cjs. No game files required.
const fs=require('node:fs');
const {sin,cos,sqrt,PI,abs,pow,min,max,floor,hypot}=Math, tau=2*PI;
const add=(a,b)=>a.map((v,i)=>v+b[i]), sub=(a,b)=>a.map((v,i)=>v-b[i]), mul=(a,n)=>a.map(v=>v*n);
const mix=(a,b,t)=>add(a,mul(sub(b,a),t)), dot=(a,b)=>a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
const cross=([x,y,z],[u,v,w])=>[y*w-z*v,z*u-x*w,x*v-y*u],unit=a=>mul(a,1/(hypot(...a)||1)),sat=t=>min(1,max(0,t));
let furled=false;
let seed=333855;
function rng(){seed=(Math.imul(seed,1664525)+1013904223)>>>0;return seed/4294967296}
let points=[],faces=[];
const vid=(p,u=0,v=0)=>points.push([...p,u,v])-1;
const color=(h,k=1)=>[h>>16,(h>>8)&255,h&255].map(t=>t*k);
function tri(a,b,c,h,f=0,k=1){
 const p=points[a],q=points[b],r=points[c];
 const n=unit(cross([q[0]-p[0],q[1]-p[1],q[2]-p[2]],[r[0]-p[0],r[1]-p[1],r[2]-p[2]]));
 faces.push([a,b,c,n,color(h,k),f]);
}
function quad(p,q,r,s,h,f=0,k=1){
 let a=vid(p),b=vid(q),c=vid(r),d=vid(s);tri(a,b,c,h,f,k);tri(a,c,d,h,f,k)
}
function grid(N,M,fn,h,f=0,k=1){
 let a=points.length;
 for(let j=0;j<=M;j++)for(let i=0;i<=N;i++)vid(fn(i/N,j/M),i/N,j/M);
 for(let j=0;j<M;j++)for(let i=0;i<N;i++){
  const p=a+i+(N+1)*j,q=p+1,r=q+N+1,s=r-1;
  tri(p,q,r,h,f,k);tri(p,r,s,h,f,k)
 }
}
function rod(p,q,r,h,r1=r,n=7,caps=false){
 let w=unit(sub(q,p)),s=unit(cross(w,abs(w[2])>.94?[1,0,0]:[0,0,1])),t=cross(s,w);
 let l=points.length;
 for(let i=0;i<n;i++){
   let a=tau*i/n,d=add(mul(s,cos(a)),mul(t,sin(a)));
   vid(add(p,mul(d,r)));vid(add(q,mul(d,r1)));
 }
 for(let i=0;i<n;i++){
  let a=l+i*2,b=l+((i+1)%n)*2;
  tri(a,b,b+1,h);tri(a,b+1,a+1,h);
  if(caps && i>0&&i<n-1){tri(l,a,b,h);tri(l+1,a+1,b+1,h)}
 }
}
function box(x,y,z,a,b,c,h){
 let t=[[x-a*.5,y-b*.5,z],[x+a*.5,y-b*.5,z],[x+a*.5,y+b*.5,z],[x-a*.5,y+b*.5,z]],u=t.map(p=>add(p,[0,0,c]));
 quad(...u,h);quad(...t,h);for(let i=0,j=3;i<4;j=i++)quad(t[i],t[j],u[j],u[i],h)
}
const wood=0xb3662f,lwood=0xce8742,dwood=0x5d301a,tar=0x38211a,gold=0xf5b647,brass=0xc08837,blue=0x17415c,red=0xb32613,rig=0x452a17,hemp=0x976438,linen=0xffebcc,black=0x312c29;
function line(p,q,r=.31,h=rig,sag=0){
 if(!sag)return rod(p,q,r,h,r,4);
 let a=p;
 for(let i=1;i<=9;i++){let b=mix(p,q,i/9);b[2]-=sin(PI*i/9)*sag;rod(a,b,r,h,r,4);a=b}
}
function bevel(fn,r,h,n=36){let a=fn(0);for(let i=1;i<=n;i++){let b=fn(i/n);rod(a,b,r,h,r,6);a=b}}
function ring(p,r,z,h,t=.6,n=16){bevel(u=>add(p,[cos(u*tau)*r,sin(u*tau)*r,z]),t,h,n)}
function ball(p,r,h,sc=[1,1,1]){
 grid(8,6,(u,v)=>add(p,[r*sc[0]*sin(v*PI)*cos(u*tau),r*sc[1]*sin(v*PI)*sin(u*tau),r*sc[2]*cos(v*PI)]),h)
}
function post(x,y,z,z2,r,h,r2=r,n=8){
 rod([x,y,z],[x,y,z2],r,h,r2,n,true)
}
function barrel(x,y,z,r=3.3){
 let h=r*2.6;
 post(x,y,z,z+h*.5,r*.84,wood,r,12);post(x,y,z+h*.5,z+h,r,wood,r*.84,12);
 post(x,y,z+h,z+h+.16,r*.72,lwood);
 for(let t of [.1,.32,.7,.92])post(x,y,z+t*h-.28,z+t*h+.28,r*(.88+.3*min(t,1-t)),black)
}
function crate(x,y,z,d=8){
 box(x,y,z,d,d,d*.88,0x96602c);
 for(let k of [-1,1]){
  box(x+k*d*.44,y,z,d*.12,d+.28,d*.9,lwood);
  box(x,y,z+d*.88,d+.1,.9,.22,lwood);
  box(x,y,z+(k+1)*d*.4,d*1.03,d*1.03,d*.1,lwood)
 }
}
function sailor(x,y,z,h,turn=1){
 for(let side of [-1,1]){
  rod([x+side*1.28,y+side*1.45,z+.3],[x,y+side*.65,z+6.6],.97,0x2d303a,1.3);
  rod([x+1.6,y+side*1.88,z+10.3],[x+2.3,y+side*2.8,z+8],1.22,linen,.95);
  rod([x+2.3,y+side*2.8,z+8],[x+4.4,y+1.3*side,z+7+side*turn],.89,0xe1a16c,.7)
 }
 rod([x,y,z+5.6],[x+1.5,y,z+10.5],1.95,h,2.25,8,true);
 post(x+.2,y,z+6,z+6.7,2.1,dwood);
 ball([x+1.8,y,z+12.1],1.6,0xc58249,[1,.91,1.15]);post(x+1.7,y,z+12.7,z+13.8,1.98,red,1.4);
}
const width=t=>29.5*(.55+.45*sin(t*PI*.97)+.04*sin(t*6)-.595*pow(t,5.6));
const deck=t=>19+12.4*pow(1-t,2.5)+14.4*t**5;
const shape=(t,v,d,e=0)=>{
 let a=1-v, w=width(t)*(1-.19*a*a-.17*pow(v,4)-.06*(1-v)*pow(2*t-1,4));
 return [-105+217*t+a*(11-19*t-8*t**6),d*(w+e),-.8+(deck(t)+.8)*v]
}
function rail(t,d,z=0,e=0){return add(shape(t,1,d,e),[0,0,z])}
function strake(d,v,w,c,e=.15,n=44){
 grid(n,1,(t,s)=>shape(t,v+s*w,d,e),c,1)
}
// Raised quarterdeck and overhanging transom. Stations run from stern to bow.
// The planked supporting structure steps out twice above the waterline.
function highStern(){
 const last=.217, end=-105+217*last;
 function side(u,h,d,e=0){
  const t=u*last,lo=rail(t,1,7);
  const lower=sat((h-7)/10),upper=sat((h-17)/15);
  const flare=lower*lower*(.6+.4*lower),cap=upper*upper;
  const x=lo[0]-(1-u)*(10.5*flare+6*cap+1.5*upper)-1.4*u*upper;
  const y=lo[1]+(6.75-5.3*u)*flare+(3.2-1.6*u)*cap+.58*upper;
  return [x,d*(y+e),deck(t)+h+.65*upper*(1-u)]
 }
 const wall=d=>(u,h,e=0)=>side(u,h,d,e);
 const aft=(u,h,e=0)=>add(mix(side(0,h,-1),side(0,h,1),u),[-e,0,.62*sin(PI*u)]);
 const front=(u,h,e=0)=>add(mix(side(1,h,-1),side(1,h,1),u),[e,0,0]);
 function band(s,h,r,c,e=.38){bevel(u=>s(u,h,e),r,c,26)}
 function panel(s,l,r,h1,h2,c,e,k=1){grid(12,1,(u,v)=>s(l+(r-l)*u,h1+(h2-h1)*v,e),c,1,k)}
 function join(s,u,h,H,r,col,e=.61){bevel(v=>s(u,h+(H-h)*v,e),r,col,7)}
 // Recessed arched cabin windows, leaded lights and projecting lower sills.
 function arch(s,u,r){
  const p=(a,h,b)=>s(u+a*r,h,b);
  const z=19.7,hinge=26.2;
  for(let [fac,e,col] of [[1.32,.42,0x552910],[1.20,.68,0xffcb60],[1,.94,0x152636]]){
   const w=r*fac;
   panel(s,u-w,u+w,z+(1-fac)*2,hinge+.1,col,e);
   grid(16,1,(a,v)=>p(fac*v*cos(PI*a),hinge+fac*3.48*v*sin(PI*a),e),col)
  }
  for(const sign of [-1,1]){
   for(let c=-1;c<=2;c++){
    const a=sign*.198, b=sign*((c+.15)*.71);
    let L=null;
    for(let i=0;i<34;i++){
     let h=z+.22+i*.27,t=a*(h-23.3)+b;
     if(abs(t)<.94&&h<hinge+3.3*sqrt(1-t*t)){
       const q=p(t,h,1.08);
       if(L)rod(L,q,.127,0xc1aa77,.127,4);L=q;
     }else L=null;
    }
   }
  }
  rod(p(0,z,1.11),p(0,29.3,1.11),.245,brass);
  rod(p(-1,hinge,1.11),p(1,hinge,1.11),.19,brass);
  rod(p(-1.36,z-.3,1.21),p(1.36,z-.3,1.21),.7,brass,.7,6,true)
 }
 function gallery(s,n){
  band(s,39.6,1.31,dwood);band(s,40.5,.57,gold);
  for(let i=0;i<=n;i++){
   const a=i/n,b=(i+1)/n;
   if(i<n){
    rod(s(a,41.1,-.28),s(b,48,-.28),.92,lwood);
    rod(s(b,41.1,.28),s(a,48,.28),.92,wood)
   }
   rod(s(a,39.4),s(a,49),1.27,wood,1.02,8,true);
   if(i===0||i===n){
    rod(s(a,48),s(a,51),1.34,dwood,1.14,8,true);
    ball(s(a,51.25),1.6,gold)
   }
  }
  band(s,48.45,1.28,lwood);band(s,49.12,.64,brass)
 }
 for(const s of [wall(-1),wall(1),aft,front]){
  grid(24,22,(u,v)=>s(u,6.45+v*33.55),dwood,1);
  for(let j=0;j<10;j++)panel(s,0,1,7+2.5*j,9.34+2.5*j,[0x9f5327,0xa45b27,0xad6029,0xc47932][j%4],.15,.84+rng()*.18)
  for(const [z,r,c] of [[7.4,1,dwood],[15.54,1.34,dwood],[16.4,.91,brass],[17.6,.68,wood],[31.86,1.15,dwood],[32.54,.56,gold]])band(s,z,r,c);
  panel(s,0,1,32,40,blue,.31);
  const count=s===aft?6:s===front?5:7;
  for(let j=0;j<count;j++){
   const m=(j+.5)/count;
   for(const [a,col,e] of [[.47,gold,.57],[.30,red,.79]]){
     quad(s(m-a/count,36,e),s(m,36+a*6.37,e),s(m+a/count,36,e),s(m,36-a*6.37,e),col);
   }
  }
  if(s===front)continue;
  const num=s===aft?3:4;
  for(let j=0;j<num;j++)arch(s,(j+.5)/num, .231/num);
  for(let i=0;i<=num;i++){
   const u=i/num;
   join(s,u,7.3,15.4,1.5,dwood,.79);
   join(s,u,7.3,15.4,.64,lwood,2.1);
   join(s,u,17,31.5,1.02,wood);
   join(s,u,17,31.5,.34,brass,1.58);
  }
  gallery(s,s===aft?4:5)
 }
 for(let d of [1,-1]){
   // Deep diagonal knees tie the projecting corners of the gallery back to the hull.
   for(let i=0;i<3;i++){
    const u=.022+i*.071;
    const foot=shape(u,.54,d,.95),top=side(.04+.215*i,16.3,d,.94);
    const knee=rail(u-.009,d,7,1.34);
    const at=v=>mix(mix(foot,knee,v),mix(knee,top,v),v);
    bevel(at,1.62,dwood,13);bevel(v=>add(at(v),[0,d*1.35,0]),.6,wood,13);
   }
   // Step down to the low waist of the ship.
   const a=side(1,17,d),b=rail(.286,d,6.78);
   quad(side(1,6.6,d),a,b,rail(.285,d,6.2),wood,1);
   rod(a,b,1.11,brass);rod(add(a,[0,0,-1.7]),add(b,[0,0,-1.5]),.6,dwood);
 }
 // Flush planking over the cabin, small hatch, and a stair opening at the forward rail.
 function top(u,v,dh=0){return add(mix(side(u,40,-1),side(u,40,1),v),[0,0,.65*sin(PI*v)+dh])}
 grid(22,16,(u,v)=>top(u,v),dwood);
 for(let i=0;i<16;i++)grid(24,1,(u,v)=>top(u,(i+.953*v)/16,.22),lwood,1,.78+.22*rng())
 for(let [from,to] of [[0,.58],[.87,1]])gallery((u,h,e)=>front(from+(to-from)*u,h,e),from===0?2:1);
 for(let j=0;j<5;j++)panel(front,.22+j*.045,.262+j*.045,1,14,wood,.55+.03*j);
 for(let h of [3.2,12.4])rod(front(.22,h,.9),front(.445,h,.9),.48,tar);
 ball(front(.392,7,1),.7,brass);
 for(let j=0;j<14;j++){
  const z=deck(last)+38.1-j*2.88;
  box(end+j*1.42,10,z,2.25,10,1.6,lwood);
 }
 for(let y of [5,15]){
   const p=[end-1,y,deck(last)+39.4],q=[end+19.2,y,23];
   rod(p,q,1.04,dwood);
   rod(add(p,[0,0,7.2]),add(q,[0,0,7.2]),.76,lwood);
   for(let t of [0,.5,1])rod(mix(p,q,t),add(mix(p,q,t),[0,0,7.2]),.76,wood)
 }
 // Aft lantern on the centre of the transom.
 let [x,y,z]=aft(.5,49,0);
 post(x,0,z,z+3.6,.85,tar);post(x,0,z+3.3,z+4.4,2.2,brass,2.85);
 post(x,0,z+4.4,z+9,2.28,0xffcf65,2.75,8);
 for(let i=0;i<6;i++)rod([x+2.2*cos(i*PI/3),2.2*sin(i*PI/3),z+4.3],[x+2.82*cos(i*PI/3),2.82*sin(i*PI/3),z+9],.31,tar);
 post(x,0,z+9,z+11.7,3.35,0x8e5322,.61,8);ball([x,0,z+11.72],.9,brass);
 sailor(-96,-12,top(.43,.23)[2],blue);
}
function hull(){
 for(let d of [-1,1]){
  strake(d,0,1,tar,0);
  for(let i=0;i<11;i++){
   let h=i<2?0x48352a:[0xa95d29,0xbc6c2d,0xc0793a,0xb36a2d][i%4];
   for(let j=0;j<9;j++){
    let t0=max(0,(j-(i%3)*.33)/8),t1=min(1,(j+1-(i%3)*.33)/8);
    if(t0>=t1)continue;
    grid(10,1,(x,z)=>shape(t0+.0004+(t1-t0-.0005)*x,(i+.023+z*.91)/11,d,.28),h,1,.92+rng()*.16);
   }
  }
  for(let [v,r,c] of [[.205,1,tar],[.26,.42,lwood],[.534,1.06,dwood],[.59,.48,lwood],[.89,.9,dwood],[.964,.7,brass]])
   bevel(t=>shape(t,v,d,.45),r,c);
  for(let i=0;i<27;i++)for(let v of [.37,.776]){let p=shape((i+.5)/27,v,d,.33);rod(p,add(p,[0,d*.28,0]),.29,black,.33,5,true)}
  for(let v of [.02,.15,.25,.64,.78,.85,.938,.975]){
   bevel(t=>shape(v,.207+.79*t,d,.5),.72,dwood,10)
  }
  grid(54,1,(u,v)=>rail(u,d,6.6*v,.22),blue);
  for(let [v,r,c] of [[0,1.15,dwood],[.7,.58,brass],[6.52,1.1,wood],[7.25,.48,gold]])bevel(t=>rail(t,d,v,.3),r,c,48)
  for(let j=0;j<24;j++){
    let t=(j+.5)/24;
    for(let [size,h,e] of [[1,0xf5ad29,.7],[.59,red,1]]){
     quad(rail(t-size*.0201,d,3.54,e),rail(t,d,3.54+size*2.72,e),rail(t+size*.0201,d,3.54,e),rail(t,d,3.54-size*2.72,e),h);
    }
  }
  grid(56,1,(t,v)=>rail(t,d,v*6.6,-.8),wood,1);
 }
 for(let [t,h] of [[0,0],[1,0]]){
   grid(12,18,(u,v)=>mix(shape(t,v,1),shape(t,v,-1),u),wood,1)
   grid(12,1,(u,v)=>mix(rail(t,1,v*(h+6)),rail(t,-1,v*(h+6)),u),dwood,1);
   for(let z of [0,6,h,h+7])rod(rail(t,-1,z),rail(t,1,z),1,brass)
 }
 // Planked deck, cargo, grated hatch, stairs
 for(let [end,h] of [[1,0]]){
   grid(48,2,(u,v)=>mix(rail(u*end,-1,h),rail(u*end,1,h),v),dwood,1)
   for(let i=0;i<16;i++)grid(40,1,(u,v)=>mix(rail(u*end,-1,h+.25),rail(u*end,1,h+.25),(i+.94*v)/16),lwood,1,.82+rng()*.23)
 }
 highStern();
 box(15,0,20,24,17,1.8,tar);
 for(let i=-5;i<=5;i++)box(15+i*2,0,21.8,1,16,.5,wood);
 for(let i=-3;i<=3;i++)box(15,i*2.3,21.8,24,.98,.5,wood);
 for(let [x,y] of [[36,-10],[34,0],[39,9],[-52,-9],[56,11]])barrel(x,y,deck((x+105)/217));
 for(let [x,y] of [[24,-14],[17,14],[-27,6],[-37,9],[-33,0],[48,-9]])crate(x,y,deck((x+105)/217));
 for(let d of [1,-1]){
   // One small bronze carriage gun on each quarter
   let x=6,y=width((x+105)/217)*.83,z=deck((x+105)/217)+7.32;
   box(x,d*(y-4.2),z-6.8,6.3,10,5.8,dwood);
   for(let i of [-1,1])box(x+i*2.1,d*(y-4),z-3.8,1.5,10,4.4,lwood)
   let p=[x,d*(y-9),z+.96],q=[x,d*(y+6),z+1.73];
   rod(p,q,2.25,0x483e30,1.5,12,true);
   for(let a of [0,.28,.88,.96])rod(mix(p,q,a),mix(p,q,a+.05),2.52-.65*a,brass,2.52-.65*a,10,true)
   rod(q,add(q,[0,d*.2,0]),1.07,0x151619,1.07,10,true)
 }
 sailor(-3,-16,20,0xb8723c);sailor(70,-7,24,red);sailor(-32,14,22,blue)
 // Taffrail, lantern, rudder, cutwater, bowsprit
 rod([-98,0,0],[-105,0,33],2.65,dwood);
 for(let h of [6,16,25])box(-96-h*.2,0,h,9,6,1.3,black);
 bevel(t=>shape(1,t,0),1.86,dwood);
 let p=[81,0,31],q=[166,0,65];
 rod(p,q,2.65,lwood,1,10,true);
 for(let a of [.28,.34,.65,.95])rod(mix(p,q,a),mix(p,q,a+.025),2.98-1.6*a,tar);
 for(let d of [-1,1]){
   line(rail(.92,d,7),q,.46,rig,2.5);
   line(shape(1,.4,0),mix(p,q,.82),.44,rig,1);
   line(shape(.983,.65,d),mix(p,q,.65),.37,rig,1);
   let a=rail(.87,d,-3,2);
   line(add(a,[0,0,10]),a,.85,tar);
   rod(add(a,[1,0,2]),add(a,[-6,0,-10]),.92,black);
   bevel(t=>add(a,[-5+4.8*cos(PI*t),0,-6.5-3.7*sin(PI*t)]),.89,black,10);
   rod(add(a,[-3,0,2]),add(a,[4,0,-2]),1.12,dwood)
 }
}

function mast(x,b,h,r,c=wood){
 post(x,0,b,h,r,c,.65,12);
 post(x,0,b,h*.71,r*1.1,c,r*.73,12);
 for(let z of [b+1,b+3,b+9,(h+b)*.5,h*.7,h*.72,h-9,h-3]){
  let s=r*1.1*(1-.59*(z-b)/(h-b))+.39;post(x,0,z,z+1.14,s,tar,s,9)
 }
 ball([x,0,h],1.28,brass);
}
function lookout(x,h,r){
 post(x,0,h,h+2,r*.46,dwood,r,14);
 post(x,0,h+2,h+3,r+.3,lwood,r,14);
 for(let j=0;j<14;j++){
  const t=j*tau/14,p=[x+r*cos(t),r*sin(t),h+2];
  rod(p,add(p,[.89*cos(t),.89*sin(t),6]),.53,wood)
 }
 ring([x,0,h],r+.9,8,brass,.71,14);
 ring([x,0,h],r+.36,5,dwood,.4,14)
}
function shrouds(x,z,t,num,space){
 for(let d of [1,-1]){
  let bottom=[],top=[];
  for(let i=0;i<num;i++){
   let f=t-space*i,a=rail(f,d,6,3),b=[x+(.5-i)*.94,d*2.07,z];
   top.push(b);bottom.push(a);
   line(rail(f,d,-9,.8),a,.62,tar);
   rod(rail(f,d,1,1.5),a,.82,dwood);
   ball(a,1.12,tar);ball(mix(a,b,.033),.86,brass);
   line(a,b,i===0||i===num-1?.43:.31,rig)
  }
  rod(add(bottom[0],[1,0,-3]),add(bottom[num-1],[-1,0,-3]),1.25,wood);
  const steps=Math.round((z-bottom[0][2])/4);
  for(let i=1;i<steps;i++){
   const k=i/steps;line(mix(bottom[0],top[0],k),mix(bottom[num-1],top[num-1],k),.207,hemp)
  }
 }
}
function square(x,h,span,drop,tilt,mat){
 const dx=sin(tilt),dy=cos(tilt),top=mat===3;
 let at=(u,v)=>{
   let a=2*u-1,w=span*(1-.12*v+(top?.45:0)*v-.041*sin(PI*v)),loop=sin(PI*v);
   let b=2.3+drop*(.29*loop+.09*v)*(1-.49*a*a)+.52*(.42+.45*loop)*cos(u*PI*22);
   return [x+dx*a*w+b*dy,a*w*dy-b*dx,h-v*drop+v*v*span*.204*(1-a*a)-.56*sin(u*PI)]
 }
 if(!furled)grid(88,40,at,linen,mat);
 const boom=(a)=>[x+dx*a*span+1.81*dy,dy*a*span-dx*1.81,h+.7];
 for(let d of [-1,1]){
  rod(boom(0),boom(d*1.088),span*.017+.54,lwood,.75,9,true);
  line(boom(d*1.05),[x,0,h+(top?14:span*.25)],.38,rig,2.1);
  line(boom(d*1.06),[x-span*.81,-1,h*.61],.24,rig,1.8);
  if(furled){
   const roll=t=>add(boom(d*t),[0,0,-2.8-1.5*sin(PI*t)]);
   bevel(roll,top?2.1:3.35,linen,20);
   for(let j=1;j<=6;j++)rod(roll(j/7-.009),roll(j/7+.009),top?2.45:3.65,hemp);
   line(roll(1),rail(x>0?.565:.246,d,6),.33,rig,2);
   continue;
  }
  let u=(d+1)/2;
  bevel(v=>at(u,v),.52,hemp,24);
  if(top)line(at(u,1),[x+dx*d*64,dy*d*64,162],.43,rig);
  else{
   line(at(u,1),rail(x>0?.565:.246,d,6),.42,rig,1.65);
   line(at(u,1),x>0?[150,0,58]:rail(.794,d,5),.33,hemp,3.8)
  }
 }
 for(let i=0;i<=14;i++)rod(boom(i/7-1-.009),boom(i/7-1+.009),span*.017+.7-abs(i/7-1)*.52,i%3?rig:hemp);
 if(!furled)bevel(u=>at(u,1),.47,hemp);
}
function lateen(){
 let [a,b,c]=[[-139,-15,172],[-47,11,70],[-129,-11,91]];
 const curve=(u,v)=>{
  let p=mix(mix(a,b,u),c,v);
  let belly=sin(PI*(.02+.97*v))*10*sin(PI*(.2+.65*u));
  return add(p,[belly*.45,-belly,9*sin(PI*v)*u-.25])
 };
 if(furled){
  const roll=t=>add(mix(a,b,t),[-2,0,-2]);
  rod(roll(0),roll(1),2.6,linen,3.8,12,true);
  for(let j=1;j<10;j++)rod(roll(j/10-.005),roll(j/10+.005),3+j*.13,hemp);
  c=roll(.54);
 }else grid(42,32,curve,0xf9dfb9,5);
 rod(mix(a,b,-.058),mix(a,b,1.06),1.04,lwood,1.62,9,true);
 for(let j=0;j<15;j++){let u=j/14;rod(mix(a,b,u-.005),mix(a,b,u+.005),1.4+u*.58,rig)}
 if(!furled){bevel(v=>curve(0,v),.46,hemp);bevel(v=>curve(1,v),.44,hemp)}
  line(c,[-120,-19,80],.52,rig,1);line(c,[-121,12,80],.42,rig,1);
  line([-81,0,149],mix(a,b,.16),.45,rig,2);line([-81,0,149],b,.47,rig,3);
  line(mix(a,b,.42),[-81,0,144],.77,rig);return;
}
function banner(x,z){
 const flag=(u,v)=>{let r=u*(1-.275*(1-abs(v*2-1))**1.25);
  return [x-r*73,-3.3*sin(13*r)+sin(21*r+v),z+2*sin(12*r)+.9*r*sin(29*r-v*6)-v*(10+2*r)]};
 grid(70,18,flag,0xd02214,6);
 bevel(v=>flag(.03,v),.54,gold,7)
}
function rigging(){
 mast(-12,20,228,2.81);mast(67,23,145,2.05);mast(-81,64,150,1.73);
 lookout(-12,167,8.7);
 shrouds(-12,167,.411,6,.023);
 shrouds(67,128,.78,4,.023);
  for(const d of [1,-1]){
   const top=[-81,1.9*d,138];
   for(let j=0;j<3;j++){
    const p=[-84-j*5,d*24,69+j*.5];
    line(p,top,.4,rig);ball(p,1.12,tar);
   }
   for(let j=1;j<17;j++)line(mix([-84,d*24,69],top,j/17),mix([-94,d*24,70],top,j/17),.22,hemp);
  }
 line([-12,0,214],[67,0,142],.42,rig,4);
 line([-12,0,171],[67,0,99],.47,rig,1);
 line([-12,0,212],[-81,0,147],.4,rig,5);
 line([-12,0,173],[-81,0,109],.44,rig,2);
 line([67,0,143],[164,0,64],.58,rig,3.2);
 line([67,0,134],[132,0,51],.49,rig,2.6);
 line([-81,0,141],[-119,0,77],.51,rig,2);
 for(let d of [1,-1]){
  line([-12,0,219],[-12,d*8.14,172],.45,rig);
  line([-12,d*7.9,170],rail(.23,d,9),.48,rig,2);
  line([67,0,137],rail(.58,d,6),.42,rig,2);
  line([-12,0,162],rail(.556,d,6),.26,hemp,2.2);
 }
 square(-12,162,65,112,.73,2);square(-12,211,29,39,.73,3);
 square(67,119,41,73,.39,4);lateen();
 banner(-12,227)
}
// A fork-tailed swallow in flight on the main course
function swallowMask(){
 let path=[],res=1024,mask=new Uint8Array(res*res);
 function to(x,y){path.push([x,y])}
 function arc(x,y,a,b,c,d){
  const [u,v]=path.at(-1);
  for(let i=1;i<=16;i++){let t=i/16,s=1-t;to(u*s**3+3*x*t*s*s+3*a*t*t*s+c*t**3,v*s**3+3*y*t*s*s+3*b*t*t*s+d*t**3)}
 }
 to(.892,.455);arc(.82,.43,.815,.386,.75,.418);to(.693,.449);
 arc(.65,.39,.697,.31,.54,.236);
 arc(.48,.2,.34,.142,.224,.108);
 arc(.31,.168,.409,.256,.459,.322);to(.407,.293);to(.485,.365);to(.452,.351);to(.52,.408);to(.493,.402);to(.568,.481);
 arc(.448,.562,.319,.46,.082,.588);arc(.227,.539,.337,.547,.428,.567);
 arc(.337,.622,.243,.686,.108,.745);arc(.273,.699,.419,.611,.541,.576);
 to(.592,.576);to(.54,.65);to(.574,.636);to(.505,.709);to(.533,.697);
 arc(.444,.799,.38,.847,.3,.909);arc(.431,.865,.689,.72,.72,.63);
 arc(.743,.589,.741,.563,.755,.542);arc(.83,.5,.801,.463,.892,.455);
 for(let y=0;y<res;y++){
  let v=y/res,cuts=[];
  for(let j=0;j<path.length-1;j++){
   let [a,b]=path[j],[c,d]=path[j+1];
   if((b>v)!=(d>v))cuts.push(Math.round(res*(a+(v-b)*(c-a)/(d-b))))
  }
  cuts.sort((a,b)=>a-b);
  for(let j=1;j<cuts.length;j+=2)mask.fill(1,y*res+cuts[j-1],y*res+cuts[j]);
 }
 return mask;
}
const glyph=swallowMask(),ctr=[0,0,96],W=360,H=340;
function projection(A,B,C,s,width,height){
 const out=new Float32Array(points.length*3);
 for(let i=0;i<points.length;i++){
  const p=sub(pts[i],ctr);
  out[3*i]=width*.5+dot(A,p)*s;
  out[3*i+1]=height*.5-dot(B,p)*s;
  out[3*i+2]=dot(C,p)
 }
 return out;
}
let pts;
let lamp,eye,shadow;
const sw=2048,sUnit=sw/406;
function raster(proj,w,h,target,sun){
 let depth=new Float32Array(w*h).fill(-1000);
 for(let j=0;j<faces.length;j++){
  const face=faces[j], a=face[0]*3,b=face[1]*3,c=face[2]*3;
  const x0=proj[a],y0=proj[a+1],z0=proj[a+2];
  const dx=proj[b]-x0,dy=proj[b+1]-y0,dz=proj[b+2]-z0;
  const ex=proj[c]-x0,ey=proj[c+1]-y0,ez=proj[c+2]-z0;
  const inv=1/(dx*ey-dy*ex); if(!Number.isFinite(inv))continue;
  const x1=max(0,Math.ceil(x0+min(0,dx,ex))),x2=min(w-1,floor(x0+max(0,dx,ex)));
  const y1=max(0,Math.ceil(y0+min(0,dy,ey))),y2=min(h-1,floor(y0+max(0,dy,ey)));
  if(x2<x1||y2<y1)continue;
  let p=points[face[0]],q=points[face[1]],r=points[face[2]],f=face[5],n=face[3],rgb=face[4],df=dot(n,eye)>0?1:-1;
  let light=dot(n,lamp)*df, up=n[2]*df, cloth=f>=2, direct=cloth?max(light,0)*.62+max(-light,0)*.32:max(light,0)*.78;
  let amb=cloth?.637+.087*up:.625+.136*up;
  let ao=cloth?0:.09*max(0,1-p[2]/33);
  for(let y=y1;y<=y2;y++)for(let x=x1;x<=x2;x++){
   let u=((x-x0)*ey-(y-y0)*ex)*inv;
   if(u<0||u>1)continue;
   let v=((y-y0)*dx-(x-x0)*dy)*inv;
   if(v<0||u+v>1)continue;
   let i=y*w+x,z=z0+dz*u+ez*v;
   if(z<=depth[i])continue;
   depth[i]=z;
   if(!target) continue;
   let t=1-u-v;
   const sx=sun[a]*t+sun[b]*u+sun[c]*v,sy=sun[a+1]*t+sun[b+1]*u+sun[c+1]*v,sz=sun[a+2]*t+sun[b+2]*u+sun[c+2]*v+.28+.16/(.1+abs(light));
   let sid=floor(sy)*sw+floor(sx),lit=0;
   if(shadow[sid]<sz)lit+=.25;
   if(shadow[sid+1]<sz)lit+=.25;
   if(shadow[sid+sw]<sz)lit+=.25;
   if(shadow[sid+sw+1]<sz)lit+=.25;
   let k=amb-ao+direct*(.06+.94*lit)-.105*(1-lit);
   let nr=(rng()+rng()-1),colR=rgb[0],colG=rgb[1],colB=rgb[2];
   if(cloth){
    const U=p[3]*t+q[3]*u+r[3]*v,V=p[4]*t+q[4]*u+r[4]*v;
    let a=(f===5?U*(1-V):U)*(f===2?12:f===3?6:9);
    const seam=a-floor(a),vrow=V*(f===2?5:3);
    k*=1+.062*sin(tau*a+.72)-.024*cos(tau*2*a)+.02*sin(tau*a*4+.38*sin(V*18))+.014*cos(376*U)+.014*sin(V*492);
    if(seam<.049)k*=.642;
    else if(seam<.065)k*=1.11;
    if(vrow%1<.02)k*=.73;
    if(V<.036 || V>.967 || U<.019||U>.981)k*=.88;
    let su=(U-.026)/.79,sv=(V-.045)/.814;
    if(f===2&&su>=0&&sv>=0&&su<1&&sv<1&&glyph[floor(su*1024)+1024*floor(sv*1024)]){
      colR=183;colG=38;colB=19;
      if((su-.787)**2+(sv-.445)**2<.000064)k*=.3;
    }
    k=.925*k+nr*.186-.016+.013*cos(U*65+V*1.7);
   } else {
    let X=p[0]*t+q[0]*u+r[0]*v,Z=p[2]*t+q[2]*u+r[2]*v;
    k+=nr*.14;
    if(f===1)k+=.067*sin(9*Z+1.6*sin(.27*X)+sin(22*Z))+.035*sin(16*Z+.5*X);
    if(Z<5.4)k*=.82+.18*Z/5.4;
   }
   let ii=i*4;
   target[ii]=colR*k+3*(1-lit);target[ii+1]=colG*k*(.98+.03*(1-lit))+3*(1-lit);target[ii+2]=colB*k*(.96+.12*(1-lit))+7*(1-lit)+4;
   target[ii+3]=f===6?254:255;
  }
 }
 return depth
}
function draw(i,s=4){
 let a=i*PI/8,R=[cos(a),sin(a),0],B=[-.5*sin(a),.5*cos(a),sqrt(.75)];
 eye=cross(R,B);lamp=unit(add(mul(R,.49),add(mul(B,.47),mul(eye,.61))));
 let N=unit(cross([0,0,1],lamp)),T=cross(lamp,N);
 const sun=projection(N,T,lamp,sUnit,sw,sw);
 shadow=raster(sun,sw,sw);
 let w=W*s,h=H*s,pix=new Uint8ClampedArray(w*h*4),proj=projection(R,B,eye,s,w,h);
 const depth=raster(proj,w,h,pix,sun);
 // Each heading has the three built-in zoom groups. The icon is a separate square crop.
 function frame(scale,icon=false){
  const width=Math.round(W*scale),height=Math.round(H*scale);
  let left=width,right=0,top=height,bottom=0;
  let rgba=new Uint8Array(width*height*4);
  for(let y=0;y<height;y++)for(let x=0;x<width;x++){
   const x0=Math.round(x*w/width),x1=Math.round((x+1)*w/width);
   const y0=Math.round(y*h/height),y1=Math.round((y+1)*h/height);
   let count=0,r=0,g=0,b=0,z=0,flags=0;
   for(let yy=y0;yy<y1;yy++)for(let xx=x0;xx<x1;xx++){
    const p=yy*w+xx, a=pix[4*p+3];
    if(!a)continue;
    count++; r+=pix[4*p]; g+=pix[4*p+1]; b+=pix[4*p+2]; z+=depth[p];
    if(a===254)flags++;
   }
   if(!count || count < (x1-x0)*(y1-y0)*(.105+.105*scale))continue;
   left=min(left,x); right=max(right,x); top=min(top,y); bottom=max(bottom,y);
   const p=(y*width+x)*4;
   // Negative camera distance, in the engine's signed depth units. A zero red byte
   // marks a pennant pixel, followed by its brightness and a nonzero marker.
   rgba[p]=max(1,Math.round(r/count)); rgba[p+1]=Math.round(g/count); rgba[p+2]=Math.round(b/count);
   if(flags>count/2 && !icon){rgba[p+1]=rgba[p];rgba[p]=0;rgba[p+2]=1}
   rgba[p+3]=max(-128,min(127,Math.round(-(z/count+48)/2.2-.5)))&255;
  }
  let fw=right-left+1,fh=bottom-top+1;
  if(icon){
   if(fw>58||fh>58)throw Error('icon crop');
   left-=floor((58-fw)/2);top-=floor((58-fh)/2);fw=fh=58;
  }
  const header=Buffer.alloc(8);
  [fw,fh,Math.round(width/2)-left,Math.round(height*(.5+96*sqrt(.75)/H))-top]
   .forEach((value,i)=>header.writeUInt16LE(value,i*2));
  // A run has 1..128 pixels. Only opaque runs (bit 7) store RGB and signed Z.
  const bytes=[];
  let run=-1, prev=-1;
  for(let y=top;y<top+fh;y++)for(let x=left;x<left+fw;x++){
   const p=(y*width+x)*4;
   const opaque=x>=0&&x<width&&y>=0&&y<height&&(rgba[p]||rgba[p+2])?128:0;
   if(opaque!==prev||(bytes[run]&127)===127){
    run=bytes.length;bytes.push(opaque);prev=opaque;
   }else bytes[run]++;
   if(opaque)bytes.push(rgba[p],rgba[p+1],rgba[p+2],rgba[p+3]);
  }
  return Buffer.concat([header,Buffer.from(bytes)]);
 }
 for(const scale of [1,.5,20/84])frames.push(frame(scale));
 if(i===1&&!furled)icon=frame(.18,true);
}

const frames=[];
let icon;
for(furled of [true,false]){
 seed=333855; points=[]; faces=[]; hull(); rigging(); pts=points.map(p=>p.slice(0,3));
 // Engine heading 0 points NE, 2 points east.
 for(let k=0;k<16;k++)draw(k-2);
}
frames.push(icon);
let offsets=Buffer.alloc(frames.length*4), length=offsets.length;
frames.forEach((f,i)=>{offsets.writeUInt32LE(length,4*i);length+=f.length});
fs.writeFileSync(require('node:path').join(__dirname,'../data/effects/golondrina.bin'),Buffer.concat([offsets,...frames]));
