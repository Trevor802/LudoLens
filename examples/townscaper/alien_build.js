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
const STAGES=[[[-18, 0, 0, 15], [-18, 9, 0, 15], [-18, 18, 0, 15], [-9, -9, 0, 15], [-9, 0, 0, 15], [-9, 9, 0, 15], [-9, 18, 0, 15], [0, -18, 0, 15], [0, -9, 0, 15], [0, 0, 0, 15], [0, 9, 0, 15], [0, 18, 0, 15], [9, -18, 0, 15], [9, -9, 0, 15], [9, 0, 0, 15], [9, 9, 0, 15], [18, -18, 0, 15], [18, -9, 0, 15], [18, 0, 0, 15], [-72, 54, 1, 11], [-72, 63, 1, 11], [-18, 0, 1, 11], [-18, 9, 1, 11], [-18, 18, 1, 11], [-9, -9, 1, 11], [-9, 0, 1, 10], [-9, 9, 1, 10], [-9, 18, 1, 11], [0, -18, 1, 11], [0, -9, 1, 10], [0, 0, 1, 3], [0, 9, 1, 10], [0, 18, 1, 11], [9, -72, 1, 11], [9, -18, 1, 11], [9, -9, 1, 10], [9, 0, 1, 10], [9, 9, 1, 11], [18, -72, 1, 11], [18, -18, 1, 11], [18, -9, 1, 11], [18, 0, 1, 11], [54, 18, 1, 11], [63, 9, 1, 11], [-72, 45, 2, 10], [-72, 54, 2, 10], [-72, 63, 2, 10], [-63, 36, 2, 10], [-63, 45, 2, 10], [-9, 0, 2, 10], [-9, 9, 2, 10], [0, -9, 2, 10], [0, 0, 2, 3], [0, 9, 2, 10], [9, -72, 2, 10], [9, -9, 2, 10], [9, 0, 2, 10], [18, -72, 2, 10], [18, -63, 2, 10], [27, -72, 2, 10], [27, -63, 2, 10], [36, 27, 2, 10], [45, 18, 2, 10], [45, 27, 2, 10], [54, 18, 2, 10], [63, 9, 2, 10], [-72, 45, 3, 11], [-63, 27, 3, 11], [-63, 36, 3, 11], [-63, 45, 3, 11], [-9, 0, 3, 10], [-9, 9, 3, 10], [0, -9, 3, 10], [0, 0, 3, 3], [0, 9, 3, 10], [9, -9, 3, 10], [9, 0, 3, 10], [18, -63, 3, 11], [27, -72, 3, 11], [27, -63, 3, 11], [27, 36, 3, 11], [36, -63, 3, 11], [36, 27, 3, 11], [45, 18, 3, 11], [45, 27, 3, 11], [-63, 27, 4, 10], [-54, 9, 4, 10], [-54, 18, 4, 10], [0, 0, 4, 3], [9, 45, 4, 10], [18, 36, 4, 10], [27, 36, 4, 10], [36, -63, 4, 10], [36, -54, 4, 10], [45, -54, 4, 10], [-54, 0, 5, 11], [-54, 9, 5, 11], [-54, 18, 5, 11], [0, 0, 5, 3], [0, 54, 5, 11], [9, 45, 5, 11], [18, 36, 5, 11], [36, -54, 5, 11], [45, -54, 5, 11], [54, -54, 5, 11], [-54, 0, 6, 10], [-45, 0, 6, 10], [-45, 9, 6, 10], [-36, -36, 6, 8], [-36, 72, 6, 8], [0, 0, 6, 3], [0, 45, 6, 10], [0, 54, 6, 10], [9, 36, 6, 10], [36, -45, 6, 10], [45, -45, 6, 10], [54, -54, 6, 10], [72, -36, 6, 8], [-45, 0, 7, 11], [-45, 9, 7, 11], [-36, -36, 7, 3], [-36, -9, 7, 11], [-36, 72, 7, 3], [-9, 45, 7, 11], [0, 0, 7, 3], [0, 45, 7, 11], [9, 36, 7, 11], [36, -45, 7, 11], [45, -45, 7, 11], [45, -36, 7, 11], [72, -36, 7, 3], [-36, -9, 8, 10], [-27, -9, 8, 10], [-9, 0, 8, 10], [-9, 9, 8, 10], [-9, 36, 8, 10], [-9, 45, 8, 10], [0, -9, 8, 10], [0, 0, 8, 3], [0, 9, 8, 10], [9, -9, 8, 10], [9, 0, 8, 10], [36, -27, 8, 10], [45, -36, 8, 10], [-27, -9, 9, 11], [-27, 0, 9, 10], [-27, 9, 9, 10], [-27, 18, 9, 10], [-27, 27, 9, 10], [-18, -18, 9, 11], [-18, -9, 9, 10], [-18, 0, 9, 10], [-18, 9, 9, 10], [-18, 18, 9, 10], [-18, 27, 9, 10], [-18, 36, 9, 11], [-9, -18, 9, 10], [-9, -9, 9, 10], [-9, 0, 9, 10], [-9, 9, 9, 10], [-9, 18, 9, 10], [-9, 27, 9, 10], [-9, 36, 9, 11], [0, -27, 9, 10], [0, -18, 9, 10], [0, -9, 9, 10], [0, 0, 9, 10], [0, 9, 9, 10], [0, 18, 9, 10], [0, 27, 9, 10], [9, -27, 9, 10], [9, -18, 9, 10], [9, -9, 9, 10], [9, 0, 9, 10], [9, 9, 9, 10], [9, 18, 9, 10], [18, -27, 9, 10], [18, -18, 9, 10], [18, -9, 9, 10], [18, 0, 9, 10], [18, 9, 9, 10], [27, -27, 9, 10], [27, -18, 9, 10], [27, -9, 9, 10], [27, 0, 9, 10], [36, -27, 9, 11], [36, -18, 9, 11], [-45, 0, 10, 3], [-45, 9, 10, 7], [-45, 18, 10, 7], [-45, 27, 10, 7], [-45, 36, 10, 7], [-45, 45, 10, 3], [-36, -9, 10, 7], [-36, 0, 10, 10], [-36, 9, 10, 10], [-36, 18, 10, 10], [-36, 27, 10, 10], [-36, 36, 10, 10], [-36, 45, 10, 7], [-27, -18, 10, 7], [-27, -9, 10, 10], [-27, 0, 10, 10], [-27, 9, 10, 10], [-27, 18, 10, 10], [-27, 27, 10, 10], [-27, 36, 10, 10], [-27, 45, 10, 7], [-18, -27, 10, 7], [-18, -18, 10, 10], [-18, -9, 10, 10], [-18, 0, 10, 10], [-18, 9, 10, 10], [-18, 18, 10, 10], [-18, 27, 10, 10], [-18, 36, 10, 10], [-18, 45, 10, 7], [-9, -36, 10, 7], [-9, -27, 10, 10], [-9, -18, 10, 10], [-9, -9, 10, 10], [-9, 0, 10, 10], [-9, 9, 10, 10], [-9, 18, 10, 10], [-9, 27, 10, 10], [-9, 36, 10, 10], [-9, 45, 10, 7], [0, -45, 10, 3], [0, -36, 10, 10], [0, -27, 10, 10], [0, -18, 10, 10], [0, -9, 10, 10], [0, 0, 10, 10], [0, 9, 10, 10], [0, 18, 10, 10], [0, 27, 10, 10], [0, 36, 10, 10], [0, 45, 10, 3], [9, -45, 10, 7], [9, -36, 10, 10], [9, -27, 10, 10], [9, -18, 10, 10], [9, -9, 10, 10], [9, 0, 10, 10], [9, 9, 10, 10], [9, 18, 10, 10], [9, 27, 10, 10], [9, 36, 10, 7], [18, -45, 10, 7], [18, -36, 10, 10], [18, -27, 10, 10], [18, -18, 10, 10], [18, -9, 10, 10], [18, 0, 10, 10], [18, 9, 10, 10], [18, 18, 10, 10], [18, 27, 10, 7], [27, -45, 10, 7], [27, -36, 10, 10], [27, -27, 10, 10], [27, -18, 10, 10], [27, -9, 10, 10], [27, 0, 10, 10], [27, 9, 10, 10], [27, 18, 10, 7], [36, -45, 10, 7], [36, -36, 10, 10], [36, -27, 10, 10], [36, -18, 10, 10], [36, -9, 10, 10], [36, 0, 10, 10], [36, 9, 10, 7], [45, -45, 10, 3], [45, -36, 10, 7], [45, -27, 10, 7], [45, -18, 10, 7], [45, -9, 10, 7], [45, 0, 10, 3], [-27, 0, 11, 7], [-27, 9, 11, 7], [-27, 18, 11, 7], [-27, 27, 11, 7], [-18, -9, 11, 7], [-18, 0, 11, 7], [-18, 9, 11, 7], [-18, 18, 11, 7], [-18, 27, 11, 7], [-9, -18, 11, 7], [-9, -9, 11, 7], [-9, 0, 11, 7], [-9, 9, 11, 7], [-9, 18, 11, 7], [-9, 27, 11, 7], [0, -27, 11, 7], [0, -18, 11, 7], [0, -9, 11, 7], [0, 0, 11, 7], [0, 9, 11, 7], [0, 18, 11, 7], [0, 27, 11, 7], [9, -27, 11, 7], [9, -18, 11, 7], [9, -9, 11, 7], [9, 0, 11, 7], [9, 9, 11, 7], [9, 18, 11, 7], [18, -27, 11, 7], [18, -18, 11, 7], [18, -9, 11, 7], [18, 0, 11, 7], [18, 9, 11, 7], [27, -27, 11, 7], [27, -18, 11, 7], [27, -9, 11, 7], [27, 0, 11, 7], [-72, 36, 12, 3], [-27, 27, 12, 11], [-18, 0, 12, 8], [-18, 9, 12, 8], [-18, 18, 12, 8], [-9, -9, 12, 8], [-9, 0, 12, 8], [-9, 9, 12, 8], [-9, 18, 12, 8], [0, -27, 12, 11], [0, -18, 12, 8], [0, -9, 12, 8], [0, 0, 12, 8], [0, 9, 12, 8], [0, 18, 12, 8], [9, -18, 12, 8], [9, -9, 12, 8], [9, 0, 12, 8], [9, 9, 12, 8], [18, -18, 12, 8], [18, -9, 12, 8], [18, 0, 12, 8], [27, 0, 12, 11], [36, -72, 12, 3], [36, 36, 12, 3], [-72, 36, 13, 7], [-27, 27, 13, 11], [-9, 0, 13, 8], [-9, 9, 13, 8], [0, -27, 13, 11], [0, -9, 13, 8], [0, 0, 13, 8], [0, 9, 13, 8], [9, -9, 13, 8], [9, 0, 13, 8], [27, 0, 13, 11], [36, -72, 13, 7], [36, 36, 13, 7], [-27, 27, 14, 11], [0, -27, 14, 11], [0, 0, 14, 11], [27, 0, 14, 11], [-27, 27, 15, 3], [0, -27, 15, 3], [0, 0, 15, 11], [27, 0, 15, 3], [0, 0, 16, 11], [0, 0, 17, 11], [0, 0, 18, 3], [0, 0, 19, 3]]];
const GR=K('Placemaker.Graphs','Graph'), MK=K('Placemaker','Maker');
const mAllowed=M(GR,'IsCoordinateAllowed',2), mCheck=M(GR,'CheckVoxel',2), mApply=M(GR,'ApplyAction',2), mCenter=M(GR,'SetEmptyBoundsCenter',1);
const mBegin=M(MK,'BeginNewAction',0), mAdd=M(MK,'AddAction',4), mQ=M(MK,'ActionQueueChanged',0), mDirty=M(WM,'SetDirty',0);
const hp=Memory.alloc(8), hi=Memory.alloc(4), hb=Memory.alloc(4), tin=Memory.alloc(4), tout=Memory.alloc(4), yes=Memory.alloc(4);
tin.writeS8(18); yes.writeU8(1);
const todo=[].concat(...STAGES); let idx=0, phase=0, t0=0, wait=0, busy=false, added=0, skipped=0, denied=[];
const upd=Interceptor.attach(M(WM,'Update',0).readPointer(),{onEnter(args){
  if(busy||idx>todo.length) return; const w=args[0];
  if(w.add(0xbe).readU8()!==42) return;
  if(wait-->0) return;
  busy=true;
  try{
    const g=w.add(0x18).readPointer(), mk=w.add(0x14).readPointer();
    const any=()=>call(M(GR,'get_anyVoxels',0),g,[]).add(8).readU8();
    if(phase===0 && !any()){ hp.writeS32(0); hp.add(4).writeS32(0); call(mCenter,g,[hp]); call(M(WM,'ResetState',0),w,[]); phase=2; t0=Date.now(); return; }
    if(phase===0){ call(M(K('Placemaker.Ui','UiMaster'),'StartNew',0),w.add(0xc).readPointer(),[]); phase=1; t0=Date.now(); return; }
    if(phase===1){ if(Date.now()-t0<4000||any()) { if(Date.now()-t0>15000) throw new Error('new town did not start'); return; }
      const c=w.add(0x88).readPointer().add(0x34).readPointer(); if(!c.isNull()) throw new Error('still on an existing save');
      hp.writeS32(0); hp.add(4).writeS32(0); call(mCenter,g,[hp]); call(M(WM,'ResetState',0),w,[]); phase=2; t0=Date.now(); return; }
    if(phase===2){ hp.writeS32(0); hp.add(4).writeS32(0); hi.writeS32(0);
      if(Date.now()-t0<1500||!call(mAllowed,g,[hp,hi]).add(8).readU8()){ if(Date.now()-t0>15000) throw new Error('bounds never moved'); return; } phase=3; send('site ready'); }
    if(idx===todo.length){ idx++; send('DONE added '+added+' existing '+skipped+' denied '+JSON.stringify(denied)); setTimeout(()=>upd.detach(),0); return; }
    call(mBegin,mk,[]);
    const h0=todo[idx][2]; let n=0;
    while(idx<todo.length && n<12 && (n===0||todo[idx][2]===h0)){
      const [x,y,h,t]=todo[idx++]; hp.writeS32(x); hp.add(4).writeS32(y); hi.writeS32(h); hb.writeU8(h); tout.writeS8(t);
      if(call(mCheck,g,[hp,hi]).add(8).readU8()){skipped++;continue;}
      if(!call(mAllowed,g,[hp,hi]).add(8).readU8()){denied.push([x,y,h]);continue;}
      const a=call(mAdd,mk,[hp,hb,tin,tout]);
      call(mApply,g,[a.add(8),yes]); added++; n++;
    }
    call(mQ,mk,[]); call(mDirty,w,[]); wait=6;
  }catch(e){ send('ERR idx '+idx+' '+e.stack); idx=todo.length+1; setTimeout(()=>upd.detach(),0); }
  finally{ busy=false; }
}});
const tick=setInterval(()=>{send('progress '+idx+'/'+todo.length); if(idx>todo.length)clearInterval(tick);},8000);
