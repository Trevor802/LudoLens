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
const STAGES=[[[-45, 0, 0, 15], [-45, 9, 0, 15], [-45, 18, 0, 15], [-45, 27, 0, 15], [-45, 36, 0, 15], [-45, 45, 0, 15], [-36, -9, 0, 15], [-36, 0, 0, 15], [-36, 9, 0, 15], [-36, 18, 0, 15], [-36, 27, 0, 15], [-36, 36, 0, 15], [-36, 45, 0, 15], [-27, -18, 0, 15], [-27, -9, 0, 15], [-27, 0, 0, 15], [-27, 9, 0, 15], [-27, 18, 0, 15], [-27, 27, 0, 15], [-27, 36, 0, 15], [-27, 45, 0, 15], [-18, -27, 0, 15], [-18, -18, 0, 15], [-18, -9, 0, 15], [-18, 0, 0, 15], [-18, 9, 0, 15], [-18, 18, 0, 15], [-18, 27, 0, 15], [-18, 36, 0, 15], [-18, 45, 0, 15], [-9, -36, 0, 15], [-9, -27, 0, 15], [-9, -18, 0, 15], [-9, -9, 0, 15], [-9, 0, 0, 15], [-9, 9, 0, 15], [-9, 18, 0, 15], [-9, 27, 0, 15], [-9, 36, 0, 15], [-9, 45, 0, 15], [0, -45, 0, 15], [0, -36, 0, 15], [0, -27, 0, 15], [0, -18, 0, 15], [0, -9, 0, 15], [0, 0, 0, 15], [0, 9, 0, 15], [0, 18, 0, 15], [0, 27, 0, 15], [0, 36, 0, 15], [0, 45, 0, 15], [9, -45, 0, 15], [9, -36, 0, 15], [9, -27, 0, 15], [9, -18, 0, 15], [9, -9, 0, 15], [9, 0, 0, 15], [9, 9, 0, 15], [9, 18, 0, 15], [9, 27, 0, 15], [9, 36, 0, 15], [18, -45, 0, 15], [18, -36, 0, 15], [18, -27, 0, 15], [18, -18, 0, 15], [18, -9, 0, 15], [18, 0, 0, 15], [18, 9, 0, 15], [18, 18, 0, 15], [18, 27, 0, 15], [27, -45, 0, 15], [27, -36, 0, 15], [27, -27, 0, 15], [27, -18, 0, 15], [27, -9, 0, 15], [27, 0, 0, 15], [27, 9, 0, 15], [27, 18, 0, 15], [36, -45, 0, 15], [36, -36, 0, 15], [36, -27, 0, 15], [36, -18, 0, 15], [36, -9, 0, 15], [36, 0, 0, 15], [36, 9, 0, 15], [45, -45, 0, 15], [45, -36, 0, 15], [45, -27, 0, 15], [45, -18, 0, 15], [45, -9, 0, 15], [45, 0, 0, 15]], [[-9, 0, 1, 14], [-9, 9, 1, 14], [0, -9, 1, 14], [0, 0, 1, 14], [0, 9, 1, 14], [9, -9, 1, 14], [9, 0, 1, 14], [-9, 0, 2, 14], [-9, 9, 2, 14], [0, -9, 2, 14], [0, 0, 2, 14], [0, 9, 2, 14], [9, -9, 2, 14], [9, 0, 2, 14], [-9, 0, 3, 14], [-9, 9, 3, 14], [0, -9, 3, 14], [0, 0, 3, 14], [0, 9, 3, 14], [9, -9, 3, 14], [9, 0, 3, 14], [-9, 0, 4, 14], [-9, 9, 4, 14], [0, -9, 4, 14], [0, 0, 4, 14], [0, 9, 4, 14], [9, -9, 4, 14], [9, 0, 4, 14], [-9, 0, 5, 14], [-9, 9, 5, 14], [0, -9, 5, 14], [0, 0, 5, 14], [0, 9, 5, 14], [9, -9, 5, 14], [9, 0, 5, 14], [-9, 0, 6, 14], [-9, 9, 6, 14], [0, -9, 6, 14], [0, 0, 6, 14], [0, 9, 6, 14], [9, -9, 6, 14], [9, 0, 6, 14], [-9, 9, 7, 14], [0, -9, 7, 14], [0, 0, 7, 14], [9, 0, 7, 14], [-9, 9, 8, 14], [0, -9, 8, 14], [0, 0, 8, 14], [9, 0, 8, 14], [0, 0, 9, 14], [0, 0, 10, 14], [0, 0, 11, 0], [0, 0, 12, 0], [0, 0, 13, 0]], [[-36, 0, 1, 12], [-36, 9, 1, 12], [-36, 27, 1, 12], [-36, 36, 1, 12], [-27, -9, 1, 12], [-27, 36, 1, 12], [-18, -18, 1, 12], [-18, 36, 1, 12], [-9, -27, 1, 12], [-9, 36, 1, 12], [0, -36, 1, 12], [0, 36, 1, 12], [9, -36, 1, 12], [9, 27, 1, 12], [27, -36, 1, 12], [27, 9, 1, 12], [36, -36, 1, 12], [36, -27, 1, 12], [36, -18, 1, 12], [36, -9, 1, 12], [36, 0, 1, 12], [-36, 0, 2, 12], [-36, 9, 2, 12], [-36, 18, 2, 12], [-36, 27, 2, 12], [-36, 36, 2, 12], [-27, -9, 2, 12], [-27, 36, 2, 12], [-18, -18, 2, 12], [-18, 36, 2, 12], [-9, -27, 2, 12], [-9, 36, 2, 12], [0, -36, 2, 12], [0, 36, 2, 12], [9, -36, 2, 12], [9, 27, 2, 12], [18, -36, 2, 12], [18, 18, 2, 12], [27, -36, 2, 12], [27, 9, 2, 12], [36, -36, 2, 12], [36, -27, 2, 12], [36, -18, 2, 12], [36, -9, 2, 12], [36, 0, 2, 12], [-36, 0, 3, 12], [-36, 36, 3, 12], [0, -36, 3, 12], [0, 36, 3, 12], [36, -36, 3, 12], [36, 0, 3, 12], [-36, 0, 4, 12], [-36, 36, 4, 12], [0, -36, 4, 12], [0, 36, 4, 12], [36, -36, 4, 12], [36, 0, 4, 12], [-36, 0, 5, 12], [-36, 36, 5, 12], [0, -36, 5, 12], [0, 36, 5, 12], [36, -36, 5, 12], [36, 0, 5, 12], [-36, 0, 6, 9], [-36, 36, 6, 12], [0, -36, 6, 12], [0, 36, 6, 9], [36, -36, 6, 9], [36, 0, 6, 12], [-36, 36, 7, 0], [0, -36, 7, 0], [36, 0, 7, 0]], [[-27, 27, 5, 14], [-18, 18, 5, 14], [0, -27, 5, 14], [0, -18, 5, 14], [18, 0, 5, 14], [27, 0, 5, 14]], [[-72, 54, 0, 15], [-63, 45, 0, 15], [-54, 0, 0, 15], [-54, 9, 0, 15], [-54, 18, 0, 15], [-54, 27, 0, 15], [-54, 36, 0, 15], [-54, 45, 0, 15], [-54, 54, 0, 15], [-45, -9, 0, 15], [-45, 54, 0, 15], [-36, -18, 0, 15], [-36, 54, 0, 15], [-27, -27, 0, 15], [-27, 54, 0, 15], [-18, -36, 0, 15], [-18, 54, 0, 15], [-9, -45, 0, 15], [-9, 54, 0, 15], [0, -54, 0, 15], [0, 54, 0, 15], [9, -54, 0, 15], [9, 45, 0, 15], [18, -72, 0, 15], [18, -63, 0, 15], [18, -54, 0, 15], [18, 36, 0, 15], [27, -54, 0, 15], [27, 27, 0, 15], [36, -54, 0, 15], [36, 18, 0, 15], [45, -54, 0, 15], [45, 9, 0, 15], [45, 18, 0, 15], [54, -54, 0, 15], [54, -45, 0, 15], [54, -36, 0, 15], [54, -27, 0, 15], [54, -18, 0, 15], [54, -9, 0, 15], [54, 0, 0, 15], [54, 18, 0, 15], [-72, 54, 1, 0], [-63, 0, 1, 7], [-63, 9, 1, 1], [-54, 0, 1, 9], [-54, 9, 1, 1], [-54, 18, 1, 2], [-54, 27, 1, 0], [-54, 45, 1, 1], [-54, 54, 1, 7], [-45, -9, 1, 7], [-45, 54, 1, 1], [-36, -18, 1, 2], [-36, 54, 1, 0], [-18, -36, 1, 0], [-18, 54, 1, 2], [-9, -45, 1, 1], [-9, 54, 1, 7], [0, -54, 1, 7], [0, 54, 1, 9], [0, 63, 1, 7], [9, -54, 1, 1], [9, 45, 1, 1], [9, 54, 1, 1], [18, -72, 1, 0], [18, 36, 1, 2], [27, -54, 1, 0], [27, 27, 1, 0], [36, -54, 1, 2], [45, -54, 1, 1], [45, 9, 1, 1], [54, -63, 1, 1], [54, -54, 1, 9], [54, -45, 1, 7], [54, -36, 1, 2], [54, -18, 1, 0], [54, -9, 1, 1], [54, 0, 1, 7], [54, 18, 1, 0], [63, -63, 1, 7], [-72, 54, 2, 14], [-54, 0, 2, 9], [-54, 9, 2, 1], [-54, 27, 2, 0], [-54, 54, 2, 7], [-45, -9, 2, 7], [-45, 54, 2, 1], [-9, -45, 2, 1], [-9, 54, 2, 7], [0, -54, 2, 7], [0, 54, 2, 9], [9, 45, 2, 1], [18, -72, 2, 14], [27, -54, 2, 0], [27, 27, 2, 0], [45, -54, 2, 1], [54, -54, 2, 9], [54, -45, 2, 7], [54, -9, 2, 1], [54, 0, 2, 7], [54, 18, 2, 14], [-72, 54, 3, 0], [-54, 0, 3, 9], [-54, 54, 3, 7], [0, -54, 3, 7], [0, 54, 3, 9], [18, -72, 3, 0], [54, -54, 3, 9], [54, 0, 3, 7], [54, 18, 3, 0], [-72, 54, 4, 14], [18, -72, 4, 14], [54, 18, 4, 14]]];
const GR=K('Placemaker.Graphs','Graph'), MK=K('Placemaker','Maker');
const mAllowed=M(GR,'IsCoordinateAllowed',2), mCheck=M(GR,'CheckVoxel',2), mApply=M(GR,'ApplyAction',2), mCenter=M(GR,'SetEmptyBoundsCenter',1);
const mBegin=M(MK,'BeginNewAction',0), mAdd=M(MK,'AddAction',4), mQ=M(MK,'ActionQueueChanged',0), mDirty=M(WM,'SetDirty',0);
const hp=Memory.alloc(8), hi=Memory.alloc(4), hb=Memory.alloc(4), tin=Memory.alloc(4), tout=Memory.alloc(4), yes=Memory.alloc(4);
tin.writeS8(18); yes.writeU8(1);
const todo=[].concat(...STAGES); let idx=0, centered=false, wait=0, busy=false, added=0, skipped=0, denied=[];
const upd=Interceptor.attach(M(WM,'Update',0).readPointer(),{onEnter(args){
  if(busy||idx>todo.length) return; const w=args[0];
  if(w.add(0xbe).readU8()!==42) return;
  if(wait-->0) return;
  busy=true;
  try{
    const g=w.add(0x18).readPointer(), mk=w.add(0x14).readPointer();
    if(!centered){ centered=true; wait=60;
      if(!call(M(GR,'get_anyVoxels',0),g,[]).add(8).readU8()){ hp.writeS32(0); hp.add(4).writeS32(0); call(mCenter,g,[hp]); call(mDirty,w,[]); }
      return; }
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
