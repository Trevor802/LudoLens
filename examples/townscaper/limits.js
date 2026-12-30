const ga = Process.getModuleByName('GameAssembly.dll');
const F = (n, r, a) => new NativeFunction(ga.getExportByName(n), r, a);
const P='pointer', I='int', U='uint';
const domain = F('il2cpp_domain_get', P, [])();
const imgOf = F('il2cpp_assembly_get_image', P, [P]);
const asmOpen = F('il2cpp_domain_assembly_open', P, [P, P]);
const clsFrom = F('il2cpp_class_from_name', P, [P,P,P]);
const mget = F('il2cpp_class_get_method_from_name', P, [P,P,I]);
const invoke = F('il2cpp_runtime_invoke', P, [P,P,P,P]);
const strNew = F('il2cpp_string_new', P, [P]);
const fget = F('il2cpp_class_get_field_from_name', P, [P,P]);
const sget = F('il2cpp_field_static_get_value', 'void', [P,P]);
const objClass = F('il2cpp_object_get_class', P, [P]);
const cstr = s => Memory.allocUtf8String(s);
const img = imgOf(asmOpen(domain, cstr('Assembly-CSharp')));
const K = (ns,n) => clsFrom(img, cstr(ns), cstr(n));
const M = (k,n,c) => { const m = mget(k, cstr(n), c); if (m.isNull()) throw new Error('no method '+n); return m; };
function call(m, obj, args) {
  const a = Memory.alloc(4*Math.max(1,args.length)), ex = Memory.alloc(4);
  args.forEach((v,i)=>a.add(i*4).writePointer(v)); ex.writePointer(NULL);
  const r = invoke(m, obj, a, ex);
  if (!ex.readPointer().isNull()) throw new Error('managed exception in call');
  return r;
}
const mstr = p => p.isNull()?null:p.add(12).readUtf16String(p.add(8).readS32());
const WM = K('Placemaker','WorldMaster');
function world(){ const o=Memory.alloc(4); sget(fget(WM,cstr('instance')),o); return o.readPointer(); }
// run fn once on Unity's main thread, inside WorldMaster.Update
function onMain(fn){
  let ran=false;
  const h = Interceptor.attach(M(WM,'Update',0).readPointer(), { onEnter(args){
    if (ran) return; ran=true;
    try { fn(args[0]); } catch(e){ send('ERR '+e.stack); }
    setTimeout(()=>h.detach(),0);
  }});
}
onMain(w=>{ const GR=K('Placemaker.Graphs','Graph'), g=w.add(0x18).readPointer(), hp=Memory.alloc(8), hi=Memory.alloc(4);
 for(const [n,t] of [['maxHeightMin','S32'],['maxHeightMax','S32'],['borderExtentMin','U16'],['borderExtentMax','U16'],['genExtent','U16'],['maxVertsCount','S32']]){const o=Memory.alloc(8);sget(fget(GR,cstr(n)),o);send(n+' '+o['read'+t]());}
 const r=o=>{const b=[];for(let i=0;i<6;i++)b.push(g.add(o+4*i).readS32());return b.join(',')};
 send('bounds '+r(0x78)+' border '+r(0x90)+' maxHeight '+g.add(0xd8).readS32()+' boundsHeight '+g.add(0x74).readS32());
 const ok=(x,y,h)=>{hp.writeS32(x);hp.add(4).writeS32(y);hi.writeS32(h);return call(M(GR,'IsCoordinateAllowed',2),g,[hp,hi]).add(8).readU8();};
 const far=f=>{let n=0;while(n<2000&&ok(...f(n+1)))n++;return n;};
 for(const h of [0,50,100,200,255]) send('h'+h+' cells +x '+far(n=>[9*n,0,h])+' -x '+far(n=>[-9*n,0,h])+' +y '+far(n=>[0,9*n,h])+' diag '+far(n=>[9*n,-9*n,h]));
 send('height at centre '+far(n=>[0,0,n]));
});
