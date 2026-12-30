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
const STAGES=[[[-9, 27, 0, 15], [0, 27, 0, 15], [9, 27, 0, 15], [-27, 45, 0, 15], [27, 18, 0, 15], [0, 36, 0, 15], [-18, 45, 0, 15], [18, 27, 0, 15], [-45, 54, 0, 15], [-9, 45, 0, 15], [9, 36, 0, 15], [54, 0, 0, 15], [27, 27, 0, 15], [0, 45, 0, 15], [-18, 54, 0, 15], [18, 36, 0, 15], [63, -9, 0, 15], [45, 18, 0, 15], [-9, 54, 0, 15], [9, 45, 0, 15], [36, 27, 0, 15], [27, 36, 0, 15], [0, 54, 0, 15], [18, 45, 0, 15], [-18, 63, 0, 15], [45, 27, 0, 15], [9, 54, 0, 15], [-9, 63, 0, 15], [27, 45, 0, 15], [-27, 72, 0, 15], [36, 36, 0, 15], [18, 54, 0, 15], [0, 63, 0, 15], [54, 27, 0, 15], [-36, 81, 0, 15], [-18, 72, 0, 15], [28, 51, 0, 15], [9, 63, 0, 15], [21, 57, 0, 15], [45, 36, 0, 15], [36, 45, 0, 15], [-27, 81, 0, 15], [15, 64, 0, 15], [24, 60, 0, 15], [-45, 90, 0, 15], [63, 27, 0, 15], [0, 72, 0, 15], [45, 45, 0, 15], [30, 57, 0, 15], [-36, 90, 0, 15], [54, 36, 0, 15], [-18, 81, 0, 15], [-9, 81, 0, 15], [36, 54, 0, 15], [21, 66, 0, 15], [-27, 90, 0, 15], [9, 72, 0, 15], [54, 45, 0, 15], [28, 64, 0, 15], [0, 81, 0, 15], [-36, 99, 0, 15], [45, 54, 0, 15], [-45, 99, 0, 15], [-18, 90, 0, 15], [-27, 99, 0, 15], [36, 63, 0, 15], [54, 54, 0, 15], [63, 45, 0, 15], [45, 63, 0, 15], [-24, 102, 0, 15], [72, 45, 0, 15], [54, 63, 0, 15], [0, 27, 1, 2], [36, 0, 1, 6], [27, 9, 1, 8], [-18, 36, 1, 5], [18, 18, 1, 8], [-9, 36, 1, 6], [9, 27, 1, 8], [-36, 45, 1, 8], [45, 0, 1, 9], [36, 9, 1, 9], [-27, 45, 1, 1], [27, 18, 1, 10], [0, 36, 1, 6], [-18, 45, 1, 1], [18, 27, 1, 14], [-45, 54, 1, 0], [-9, 45, 1, 4], [54, -9, 1, 4], [9, 36, 1, 14], [54, 0, 1, 11], [-36, 54, 1, 10], [45, 9, 1, 2], [36, 18, 1, 10], [-27, 54, 1, 13], [27, 27, 1, 5], [0, 45, 1, 11], [-18, 54, 1, 4], [18, 36, 1, 1], [63, -9, 1, 7], [-54, 63, 1, 0], [54, 9, 1, 2], [45, 18, 1, 0], [-9, 54, 1, 14], [9, 45, 1, 9], [36, 27, 1, 2], [27, 36, 1, 11], [0, 54, 1, 14], [18, 45, 1, 11], [-18, 63, 1, 9], [45, 27, 1, 2], [9, 54, 1, 11], [-9, 63, 1, 8], [27, 45, 1, 11], [-27, 72, 1, 3], [36, 36, 1, 13], [18, 54, 1, 11], [0, 63, 1, 9], [54, 27, 1, 8], [-36, 81, 1, 8], [-18, 72, 1, 10], [28, 51, 1, 11], [9, 63, 1, 5], [21, 57, 1, 6], [45, 36, 1, 4], [36, 45, 1, 3], [-27, 81, 1, 10], [15, 64, 1, 1], [24, 60, 1, 14], [63, 27, 1, 2], [45, 45, 1, 10], [30, 57, 1, 4], [54, 36, 1, 2], [36, 54, 1, 10], [21, 66, 1, 1], [54, 45, 1, 1], [28, 64, 1, 7], [0, 81, 1, 2], [45, 54, 1, 10], [18, 72, 1, 1], [36, 63, 1, 4], [27, 72, 1, 7], [54, 54, 1, 0], [63, 45, 1, 6], [36, 72, 1, 13], [63, 54, 1, 7], [9, 18, 2, 9], [0, 27, 2, 9], [36, 0, 2, 12], [27, 9, 2, 12], [-18, 36, 2, 5], [18, 18, 2, 8], [-9, 36, 2, 6], [9, 27, 2, 9], [-36, 45, 2, 0], [45, -9, 2, 10], [45, 0, 2, 12], [36, 9, 2, 1], [45, -18, 2, 10], [27, 18, 2, 0], [0, 36, 2, 6], [-18, 45, 2, 6], [18, 27, 2, 6], [-45, 54, 2, 0], [-9, 45, 2, 5], [-54, 54, 2, 0], [9, 36, 2, 6], [54, 0, 2, 1], [45, 9, 2, 14], [36, 18, 2, 0], [-27, 54, 2, 12], [27, 27, 2, 5], [0, 45, 2, 6], [-18, 54, 2, 8], [18, 36, 2, 10], [-54, 63, 2, 0], [-63, 63, 2, 0], [63, 0, 2, 3], [54, 9, 2, 2], [45, 18, 2, 0], [-9, 54, 2, 6], [9, 45, 2, 10], [36, 27, 2, 14], [27, 36, 2, 11], [0, 54, 2, 10], [18, 45, 2, 11], [45, 27, 2, 7], [9, 54, 2, 10], [-9, 63, 2, 11], [27, 45, 2, 11], [36, 36, 2, 9], [18, 54, 2, 9], [0, 63, 2, 10], [63, 18, 2, 3], [54, 27, 2, 3], [72, 9, 2, 6], [-36, 81, 2, 1], [-18, 72, 2, 11], [28, 51, 2, 11], [9, 63, 2, 9], [21, 57, 2, 3], [45, 36, 2, 0], [36, 45, 2, 11], [-27, 81, 2, 11], [15, 64, 2, 3], [24, 60, 2, 8], [45, 45, 2, 10], [-36, 90, 2, 11], [36, 54, 2, 10], [21, 66, 2, 3], [9, 72, 2, 3], [54, 45, 2, 10], [28, 64, 2, 0], [-36, 99, 2, 1], [45, 54, 2, 13], [18, 72, 2, 3], [36, 63, 2, 6], [27, 72, 2, 10], [36, 72, 2, 10], [27, 81, 2, 6], [9, 18, 3, 6], [0, 27, 3, 6], [36, 0, 3, 12], [36, -9, 3, 7], [-9, 36, 3, 14], [9, 27, 3, 12], [-36, 45, 3, 9], [45, -9, 3, 10], [45, 0, 3, 12], [36, 9, 3, 1], [-27, 45, 3, 10], [45, -18, 3, 9], [27, 18, 3, 12], [0, 36, 3, 12], [-18, 45, 3, 14], [18, 27, 3, 12], [-45, 54, 3, 10], [-9, 45, 3, 12], [-54, 54, 3, 14], [9, 36, 3, 6], [45, 9, 3, 0], [36, 18, 3, 1], [-27, 54, 3, 14], [27, 27, 3, 6], [0, 45, 3, 7], [-18, 54, 3, 12], [18, 36, 3, 6], [-54, 63, 3, 10], [54, 9, 3, 0], [45, 18, 3, 0], [-9, 54, 3, 2], [9, 45, 3, 9], [36, 27, 3, 9], [27, 36, 3, 11], [0, 54, 3, 1], [18, 45, 3, 11], [-18, 63, 3, 9], [45, 27, 3, 9], [9, 54, 3, 1], [-9, 63, 3, 1], [27, 45, 3, 13], [-27, 72, 3, 7], [36, 36, 3, 9], [18, 54, 3, 1], [0, 63, 3, 10], [63, 18, 3, 1], [54, 27, 3, 14], [-36, 81, 3, 7], [-18, 72, 3, 5], [28, 51, 3, 13], [9, 63, 3, 10], [21, 57, 3, 10], [45, 36, 3, 0], [-9, 72, 3, 10], [-27, 81, 3, 11], [15, 64, 3, 0], [24, 60, 3, 0], [63, 27, 3, 13], [0, 72, 3, 10], [45, 45, 3, 10], [72, 18, 3, 14], [-36, 90, 3, 7], [54, 36, 3, 13], [21, 66, 3, 0], [9, 72, 3, 10], [54, 45, 3, 14], [28, 64, 3, 9], [45, 54, 3, 13], [18, 72, 3, 14], [36, 63, 3, 8], [27, 72, 3, 1], [36, 72, 3, 1], [27, 81, 3, 1], [45, 72, 3, 1], [0, 18, 4, 0], [-9, 27, 4, 8], [0, 27, 4, 10], [36, 0, 4, 13], [36, -9, 4, 13], [-18, 36, 4, 7], [18, 18, 4, 3], [-9, 36, 4, 10], [9, 27, 4, 3], [-36, 45, 4, 7], [-27, 45, 4, 7], [27, 18, 4, 12], [0, 36, 4, 12], [-18, 45, 4, 8], [18, 27, 4, 5], [-45, 54, 4, 3], [-9, 45, 4, 5], [9, 36, 4, 7], [-36, 54, 4, 6], [45, 9, 4, 0], [27, 27, 4, 7], [0, 45, 4, 7], [18, 36, 4, 7], [54, 9, 4, 0], [45, 18, 4, 0], [-9, 54, 4, 7], [9, 45, 4, 3], [36, 27, 4, 4], [27, 36, 4, 3], [0, 54, 4, 1], [18, 45, 4, 12], [-18, 63, 4, 1], [-45, 72, 4, 6], [-36, 72, 4, 0], [9, 54, 4, 1], [-9, 63, 4, 1], [-27, 72, 4, 7], [36, 36, 4, 9], [18, 54, 4, 13], [0, 63, 4, 2], [54, 27, 4, 13], [-18, 72, 4, 12], [9, 63, 4, 2], [-9, 72, 4, 10], [15, 64, 4, 14], [63, 27, 4, 13], [30, 57, 4, 4], [-18, 81, 4, 4], [-9, 81, 4, 14], [54, 45, 4, 13], [28, 64, 4, 13], [36, 63, 4, 13], [-9, 90, 4, 0], [27, 72, 4, 13], [45, 63, 4, 2], [36, 72, 4, 13], [45, 72, 4, 2], [18, 0, 5, 6], [27, 0, 5, 6], [18, 9, 5, 11], [-9, 27, 5, 8], [9, 18, 5, 14], [0, 27, 5, 14], [-18, 36, 5, 7], [-9, 36, 5, 10], [9, 27, 5, 7], [-18, 45, 5, 10], [54, 0, 5, 11], [45, 9, 5, 0], [27, 27, 5, 7], [0, 45, 5, 6], [-18, 54, 5, 5], [18, 36, 5, 11], [54, 9, 5, 0], [-36, 63, 5, 8], [-9, 54, 5, 6], [9, 45, 5, 2], [-27, 63, 5, 2], [27, 36, 5, 12], [0, 54, 5, 13], [18, 45, 5, 2], [-18, 63, 5, 13], [-45, 72, 5, 8], [-36, 72, 5, 6], [9, 54, 5, 12], [-9, 63, 5, 13], [-27, 72, 5, 7], [18, 54, 5, 12], [0, 63, 5, 10], [-36, 81, 5, 4], [-18, 72, 5, 10], [-9, 72, 5, 10], [-18, 81, 5, 4], [28, 64, 5, 13], [18, 72, 5, 13], [27, 72, 5, 13], [-18, 27, 6, 11], [-9, 27, 6, 8], [-18, 36, 6, 4], [0, 54, 6, 6], [-9, 63, 6, 9], [-27, 72, 6, 9], [-18, 72, 6, 9], [-18, 36, 7, 4], [-18, 36, 8, 8]]];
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
