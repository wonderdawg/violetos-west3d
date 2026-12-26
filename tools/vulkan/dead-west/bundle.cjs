// node bundle.cjs REFERENCE OUT ESBUILD: the pinned browser game as one script.
// Only blobs and the five pen helpers are swapped; every other module is byte for byte the reference's.
const fs=require('fs'),path=require('path')
const [ref,out,esbuild]=process.argv.slice(2)
const web=path.join(ref,'source/dead-west/web'),art=path.join(ref,'source/edition'),read=n=>upward(n,fs.readFileSync(path.join(web,n+'.js'),'utf8'))
// The scene goes on under the status icons, 72 rows up (38 of its units), as in the author's phone version 1.2:
// the camera, the light, the lettering and the buttons stay where they are; only what is drawn reaches higher.
// Two culls of field.js are in canvas.c (row_seen, grass_tufts).
function upward(name,s){
 const edits={
  index:[['canvas.height===Math.round(h*scale)','canvas.height===1600'],['canvas.height=Math.round(h*scale)','canvas.height=1600'],['canvas.height/h,0,0)','1528/h,0,72)']],
  press:[['c.fillRect(0,0,360,800)','c.fillRect(0,-38,360,838)'],['for(let i=0;i<4;i++){','for(let i=-1;i<4;i++){'],
   // 1.2 stretches this picture instead. Its top is dark paper: the first 38 units, mirrored, continue it.
   ['if(ridge)c.drawImage(image.canvas,-10,0,380,800)','if(ridge){c.drawImage(image.canvas,-10,0,380,800);c.save();c.scale(1,-1);c.drawImage(image.canvas,0,0,760,76,-10,0,380,38);c.restore()}']],
  ink:[['c.fillRect(x,y,native?c.canvas.width:w/.79,native?c.canvas.height:h/.79)','c.fillRect(x,y-48.2,w/.79,h/.79+48.2)']],
  field:[['y>top-pad&&y<top+h+pad','y>top-38-pad&&y<top+h+pad'],['for(let j=Math.floor(top/192)','for(let j=Math.floor((top-38)/192)'],['y0=Math.floor(top/YSTEP)','y0=Math.floor((top-38)/YSTEP)'],
   ['a.y>top-40&&','a.y>top-78&&'],['ny=Math.ceil((h+66)/pitch)','ny=Math.ceil((h+66)/pitch)+12'],['ly=Math.floor((top-28)/pitch)*pitch','ly=(Math.floor((top-28)/pitch)-12)*pitch'],
   ['c.fillRect(left-25,top-25,w+50,h+50)','c.fillRect(left-25,top-73,w+50,h+98)'],
   ["+p.hit*.7+')';c.fillRect(0,0,w,h)","+p.hit*.7+')';c.fillRect(0,-38,w,h+38)"],["'rgba(9,9,11,'+fade+')';c.fillRect(0,0,w,h)","'rgba(9,9,11,'+fade+')';c.fillRect(0,-38,w,h+38)"]],
  // What whiskey bends is the part below the icons, as before.
  meadow:[['c.fillStyle=rim;c.fillRect(-w/2,-h/2,w,h)','c.fillStyle=rim;c.fillRect(-w/2,-h/2-38,w,h+38)'],['lens.drawImage(c.canvas,0,0,w,h)','lens.drawImage(c.canvas,0,72,720,1528,0,0,w,h)'],
   ['c.globalAlpha=power*.12;c.fillRect(0,0,w,h)','c.globalAlpha=power*.12;c.fillRect(0,-38,w,h+38)']]}
 for(const [from,to] of edits[name]||[])s=change(s,from,to)
 return s
}
function pens(s){
 const native={line:'inkLine',fill:'inkFill',oval:'inkOval',stroke:'inkStroke'}
 for(const [name,to] of Object.entries(native)){
  const at=s.search(new RegExp('export function '+name+'\\('));if(at<0)throw Error('ink.js changed: '+name)
  let i=s.indexOf('{',s.indexOf(')',at)),depth=0,end=i
  do{if(s[end]==='{')depth++;if(s[end]==='}')depth--;end++}while(depth)
  s=s.slice(0,at)+'export const '+name+'=globalThis.'+to+s.slice(end)
 }
 return s
}
// The game's own sound code runs on game-kit/audio. Its samples were decoded when the port was built. Its
// noise has its own random numbers, so sound never changes what happens in the game.
const samples=read('samples').replace(/(mp3\s*=\s*)(["'`])[^"'`]*\2/,"$1'samples'")
if(samples.length>20000)throw Error('samples.js changed')
const noisy=n=>read(n).replaceAll('Math.random','soundRandom')
// Lettering: use what the reference browser's own prepare() made (port/art, beside the reference), and reveal the title natively.
function change(s,from,to){const n=s.split(from).length-1;if(n!==1)throw Error('the game changed: '+from.slice(0,40));return s.replace(from,()=>to)}
let letters=fs.readFileSync(art+'/lettering.js','utf8')
letters=change(letters,/logo\.src=[^\n]*\n/.exec(letters)[0],'')
letters=change(letters,'logo.decode(),','')
letters=change(change(letters,/ridgePlate\.src=[^\n]*\n/.exec(letters)[0],''),'ridgePlate.decode(),','')
letters=change(letters,'.then(prepare)','.then(baked)')
letters=change(letters,letters.slice(letters.indexOf('function prepare(){'),letters.indexOf('export function signature()')),
 `function baked(){mark={canvas:loadMark()};for(const k of 'DEAWTSBCFGHIJKLMNOPQRUVXYZ0123456789%/-+')atlas.set(k,glyph(k.charCodeAt(0)))}
function glyph(code){const i=new Image();i.src=',glyph'+code;return i}
function loadMark(){const i=new Image();i.src=',mark';return i}
`)
letters=change(letters,'const {canvas,d,time}=mark,draw=surface(W,H),rgba=new ImageData(d.slice(),W,H)','const {canvas}=mark,draw=surface(W,H)')
letters=change(letters,/for\(let i=0,j=3;i<time\.length[^\n]*\n\s*draw\.putImageData\(rgba,0,0\);/.exec(letters)[0],'revealMark(draw,t,edgeTime);')
// The engine's pictures are drawn by threads: put each straight on its paper, and read back only what a fire needs.
let figures=read('figures')
figures=change(figures,'    const pixels=ctx.createImageData(w,h)\n','')
figures=change(figures,'pixels.data.set(new Uint8ClampedArray(api.memory.buffer,ptr,w*h*4))','const pixels=new ImageData(new Uint8ClampedArray(api.memory.buffer,ptr,w*h*4),w,h)')
figures=change(figures,'underpaint(pixels.data,w,base)','underpaint(ctx.getImageData(0,0,w,h).data,w,base)')
// Loops over whole pictures run in C (pixels.c), byte for byte the same.
function cut(s,from,to,instead){const a=s.indexOf(from),b=s.indexOf(to,a);if(a<0||b<0||s.indexOf(from,a+1)>=0)throw Error('the game changed: '+from);return s.slice(0,a)+instead+s.slice(b)}
// What takes long and is wanted suddenly is made ahead (ahead.c): the title's plates, the menus' engravings, the blood stamps.
let widow=cut(read('widow'),' base.drawImage(plate,0,0,760,1600)',' return far?',' plateParts(base,ink,far)\n')
// A puppet keeps nothing between pictures, so one of each serves every visit to the title.
let press=change(read('press'),'const sign=signature(),prints=new Map()','const sign=signature()')
press=change(press,'export function cover(){','const prints=new Map()\nexport function cover(){')
press=cut(press,' const ptr=api.panel(0,0,0,true)',' const items=[]','')
press=cut(press,'   const bytes=buf.getImageData(','   items.push(','   const s=paper(w,h)\n   iconArt(s,guns?0:1+g.offer/3,i)\n')
let bleed=change(read('bleed'),/  p\.translate\(62,52\)[^]*?(?=  return p\.canvas)/.exec(read('bleed'))?.[0]??'?','  stampArt(p,index)\n')
bleed=change(change(bleed,'const stamps=[]',''),'export function bleeds(){','const stamps=[]\nexport function bleeds(){')
// The page behind every menu shows only the top of its plate, and the brush the top of its sheet. The GPU was
// sent all of both, 5 MB for one frame; now it gets that part, with two rows more for the filter at its edge.
press=change(press,'function dark(c){','let top\nfunction dark(c){\n if(!top){top=paper(1140,386);top.drawImage(plate,0,0)}')
press=change(press,'c.drawImage(plate,0,0,1140,384,','c.drawImage(top.canvas,0,0,1140,384,')
let buttons=cut(read('buttons'),'   for(let i=0;i<d.length;i+=4)','   ctx.putImageData','   negative_(image)\n').replace('negative_','globalThis.negative')
// The words on the buttons are made ahead too (canvas.c, words[]); a word that is not listed there is made here.
buttons=change(buttons,'   for(let i=0;i<text.length;i++){','   const done=wordArt(s,text,height,max,inverse)\n   for(let i=0;!done&&i<text.length;i++){')
buttons=change(buttons,'   s.fillRect(0,0,s.canvas.width,s.canvas.height)\n   labels','   if(!done)s.fillRect(0,0,s.canvas.width,s.canvas.height)\n   labels')
buttons=change(buttons,' c.drawImage(inverse?negative:buttons,',' if(!brushes){brushes=paper(960,280);brushes.drawImage(buttons,0,0)}\n c.drawImage(inverse?negative:brushes.canvas,')
buttons=change(buttons,'let negative\n','let negative,brushes\n')
let field=cut(read('field'),'  let l=272,h=0,u=288,b=0','  s.putImageData(','  const [l,u,h,b]=gunIcon(new ImageData(data,272,288),!!light)\n')
field=cut(field,'      let l=w,r=0,t=h,b=0','      const base=h===hunterSheet[1]','      const box=bodyBox(new ImageData(pixels,w,h)),[l,t,r,b]=box||[w,h,0,0]\n')
// A paper and its canvas hold each other. Let go of one that has left the view, or it stays until a garbage collection, minutes away.
field=change(field,'if(!patch.visible)cache.delete(key)','if(!patch.visible){cache.delete(key);patch.ctx.canvas=null}')
field=change(field,'{cache.clear();','{for(const patch of cache.values())patch.ctx.canvas=null;cache.clear();')
let ink=cut(pens(read('ink')),',d=img.data,r=seed(46)','\n',',r=seed(grainSheet(img,46))')
ink=cut(ink,'  for(let i=0;i<d.length;i+=4){','  c.putImageData(img,0,0)','')
// The script's busiest loops (canvas.c): the random numbers, flames, slabs and marks on the ground.
ink=change(ink,'export function seed(n){return ()=>{n=(Math.imul(n,1664525)+1013904223)>>>0;return n/4294967296}}','export const seed=globalThis.seeded')
figures=change(figures,'underpaint(ctx.getImageData(0,0,w,h).data,w,base)','underpaint(ctx,w,base)')
let fire=cut(read('fire'),'  for(let j=0;j<=16;j++){\n    const u=(j<=8',"  c.closePath();c.lineWidth=.64",'  wispPath(c,x,y,h,key,t)\n')
fire=change(change(fire,'for(let i=43;i>=-43;i--){','for(let i=inkAt(pixels,w/2,base-dy,side);i>=-43;){'),'      if(pixels[(row+w/2+dx)*4+3]<142)continue\n','')
fire=cut(fire,'    for(const edge of [-1,1]){','    c.closePath()\n    c.strokeStyle=k?','    plumeEdge(c,spine,k,side,start,end,tooth,t,tail)\n')
fire=cut(fire,'function rnd(x){','export function scorched(','const rnd=globalThis.burnt\n')
fire=cut(fire,'    for(let a=0;a<5;a++){','    if(age>=3.45)','    ashMarks(c,k,x,y)\n')
ink=cut(ink,'export function mist(','export function wash(','export const mist=globalThis.softMist\n')
field=cut(field,'      for(let k=0;k<14;k++){\n        const x=i*XSTEP','    for(const a of g.graves){','      grassTufts(c,r,seedNum,i,j,t,left,top,w,h)\n    }\n')
field=change(field,'const ptr=api.crop_rows(i,j),rows=new Float32Array(api.memory.buffer,ptr,30)','const ptr=api.crop_rows(i,j),row0=rowSeen(ptr,0,left,top,w,h),rows=row0<10?new Float32Array(api.memory.buffer,ptr,30):0')
field=change(field,'      for(let k=0;k<10;k++){\n        const x=rows','      for(let k=row0;k<10;k=rowSeen(ptr,k+1,left,top,w,h)){\n        const x=rows')
field=change(field,'        if(!wide||x>left+w+54||x+178*wide<left-20||y<top-20||y>top+h+104)continue\n','')
let night=cut(read('night'),'    for(let j=0;j<70;j++){\n      const u=(rnd()-.5)*r*2.2','    c.restore()','    slabScratches(c,rnd,x,y,r,angle,dx,dy,depth)\n')
night=cut(night,'  for(let j=0;j<11;j++){',"  stroke(c,'#131219c9'",'  shadowMarks(c,k,cel,life)\n')
const traces=cut(read('traces'),'    for(let j=0;j<3;j++){\n      const offset=6*j-7','    c.restore()','    groundMarks(c,443+id)\n')
// The sounds the game makes sample by sample are made in C (sounds.c), ahead of their first use.
const sound=change(noisy('sound'),'for(let i=0;i<noise.length;i++)noise[i]=(soundRandom()-.5)','windNoise(noise)')
const foley=cut(noisy('foley'),'    let v=631+take*281+slot*757+shell*149','    return buf\n','    markTake(samples,slot,shell,take)\n')
const throat=cut(noisy('throat'),'  const out=buffer.getChannelData(0),human=','  return buffer\n','  throatTake(buffer.getChannelData(0),name,take)\n')
const swap={meadow:read('meadow'),fire,night,traces,figures,widow,bleed,press,buttons,field,ink,lettering:letters,'actors-data':'export default ""',samples,sound,foley,throat}
// The page turns grey outside a ride through a CSS filter; tell the host which it is.
let index=read('index');const mark="status=id;frame.dataset.state=scene()";if(index.split(mark).length!==2)throw Error('index.js changed');swap.index=index.replace(mark,"document.lastState=scene();"+mark)
// After 16 slow frames the page draws a smaller picture and lets the browser enlarge it. Nothing enlarges it here: keep the full size.
swap.index=change(swap.index,'if(slow>=16){limited=true;resize()}','')
const names={'chalk.png':'unused','veil.webp':'plate','ridge.webp':'ridgePlate','buttons.webp':'buttons'}
// absWorkingDir keeps this computer's folders out of the comments, and so out of the app.
require(esbuild).build({absWorkingDir:web,stdin:{contents:"import {highmoon} from './index.js'; const app=highmoon(document.body);app.onOpen()",resolveDir:web},bundle:true,write:false,format:'iife',target:'es2020',
 define:{__PRINT__:'false',__PRINT_NAME__:'"veil"'},plugins:[{name:'west',setup(b){
  b.onResolve({filter:/\.(png|webp)$/},a=>({path:path.basename(a.path),namespace:'art'}))
  b.onLoad({filter:/.*/,namespace:'art'},a=>({contents:'export default "'+names[a.path]+'"',loader:'js'}))
  b.onLoad({filter:/\.js$/},a=>{const n=path.basename(a.path,'.js');if(n in swap)return {contents:swap[n],resolveDir:web,loader:'js'}})
 }}]}).then(r=>fs.writeFileSync(out,r.outputFiles[0].text))
