// The parts of a browser that Dead West uses. The game's own code runs unchanged on top.
globalThis.window=globalThis;globalThis.parent=globalThis
globalThis.console={error:e=>report(String(e)+' '+(e&&e.stack||'')),log:e=>report(String(e))}
globalThis.devicePixelRatio=2
globalThis.matchMedia=()=>({matches:false})
globalThis.performance={now:()=>clock.now}
const clock={now:0,epoch:wallClock()},listeners={},frames=new Map();let nextFrame=0
Date.now=()=>Math.floor(clock.epoch+clock.now)
globalThis.requestAnimationFrame=f=>{frames.set(++nextFrame,f);return nextFrame}
globalThis.cancelAnimationFrame=k=>frames.delete(k)
globalThis.addEventListener=(k,f)=>{listeners[k]=f}
globalThis.removeEventListener=k=>{delete listeners[k]}
globalThis.postMessage=()=>{}
globalThis.localStorage={getItem:readPrefs,setItem:(k,v)=>savePrefs(String(v))}
globalThis.Event=class{constructor(type){this.type=type}}
globalThis.ResizeObserver=class{observe(){}disconnect(){}}
globalThis.atob=s=>s // only the sound samples, which the host knows by name
class Element{
 constructor(){this.style={};this.dataset={};this.clientWidth=360;this.clientHeight=764}
 append(){}replaceChildren(){}setAttribute(){}focus(){}setPointerCapture(){}dispatchEvent(){}
 getBoundingClientRect(){return {left:0,top:0,width:360,height:764}}
}
class Canvas extends Element{
 constructor(){super();this.w=300;this.h=150;this.ctx=null}
 get width(){return this.w} set width(v){this.w=v|0;if(this.ctx)this.ctx.resize(this.w,this.h)}
 get height(){return this.h} set height(v){this.h=v|0;if(this.ctx)this.ctx.resize(this.w,this.h)}
 getContext(kind,options){
  if(!this.ctx){
   const visible=options?.alpha===false
   this.ctx=newContext(this.w,this.h,visible);this.ctx.canvas=this
   if(visible)globalThis.screenCanvas=this
  }
  return this.ctx
 }
}
globalThis.ImageData=class{
 constructor(a,b,c){if(typeof a==='number'){this.width=a;this.height=b;this.data=new Uint8ClampedArray(a*b*4)}else{this.data=a;this.width=b;this.height=c}}
}
globalThis.wrapContext=proto=>{
 proto.createImageData=(w,h)=>new ImageData(w,h)
 proto.getImageData=function(x,y,w,h){const i=new ImageData(w,h);this.getPixels(i,x,y);return i}
}
wrapContext(Object.getPrototypeOf(newContext(1,1,false)))
globalThis.Image=class{
 set src(url){const name=url.slice(url.lastIndexOf(',')+1);[this.width,this.height,this.ctx]=decodeArt(name)}
 decode(){return Promise.resolve()}
}
globalThis.document={hidden:false,body:new Element(),createElement:t=>t==='canvas'?new Canvas():new Element(),
 addEventListener:(k,f)=>{listeners[k]=f},removeEventListener:k=>{delete listeners[k]}}
globalThis.WebAssembly={compile:()=>Promise.resolve({}),Instance:class{constructor(){startEngine();this.exports=engine}}}
// Called by the host.
globalThis.host={
 touch(kind,x,y){
  const f=screenCanvas['onpointer'+kind]
  if(f)f({isPrimary:true,button:0,pointerId:1,pointerType:'touch',clientX:x,clientY:y,preventDefault(){}})
 },
 step(now){clock.now=now;const run=[...frames.values()];frames.clear();for(const f of run)f(now)},
 ready:()=>frames.size>0,
 blur(){listeners.blur?.()},
 hide(on){document.hidden=on;listeners.visibilitychange?.()}
}
