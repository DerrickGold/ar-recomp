/* Decorative workshop scene, independent of saves and editor models.
   The local service extracts the original maps and sprites. The cloudscape
   works without a ROM, cache or accelerated renderer. */
import {loadGlobe} from "./globe.mjs";
import {createEncounterState,sampleEncounter} from "./encounters.mjs";
import {loadSceneAtlas,samplePose} from "./scene-assets.mjs";
import {MASTER_ACTIONS,sampleMasterPatrol,sampleMasterGlide} from "./ar2-scenes.mjs";

(() => {
  "use strict";
  const canvas = document.querySelector("#palace-scene");
  const context = canvas.getContext("2d");
  if (!context) return;
  const choice = document.querySelector("#scene-motion");
  const setting = document.querySelector("#scene-setting");
  const panel = document.querySelector("#panel-home");
  const stage = canvas.parentElement;
  const reduced = matchMedia("(prefers-reduced-motion: reduce)");
  const sceneMessages={
    globe:{label:"builder.scenery.globe",aria:"builder.scene.globe_aria"},
    fillmore:{aria:"builder.scene.fillmore_aria"},
    forest:{aria:"builder.scene.fillmore_aria"},
    sky:{aria:"builder.scene.placeholder_aria"},
    palace:{aria:"builder.scene.palace_aria"},
    placeholder:{aria:"builder.scene.placeholder_aria"},
    "ar2-fillmore":{label:"builder.scenery.ar2_fillmore",aria:"builder.scene.ar2_fillmore_aria"},
    "ar2-clouds":{label:"builder.scenery.ar2_clouds",aria:"builder.scene.ar2_clouds_aria"},
  };
  let nativeArt=null, clips=null, masterArt=null, masterDigest="", loading=false, refreshRequested=false, closed=false, onScreen=true, retryAfter=0;
  let globe=null, globeTime=0, preferredScenery="globe";
  const pending = new AbortController();
  // This is only a browser-session preference. No game settings are mutated.
  try { const saved = sessionStorage.getItem("workshop-scene"); if (["auto", "animated", "still", "off"].includes(saved)) choice.value = saved; } catch (_) { /* Storage can be disabled. */ }
  try { const saved=sessionStorage.getItem("workshop-scenery");if(["globe","fillmore","forest","sky","palace","ar2-fillmore","ar2-clouds"].includes(saved)) preferredScenery=saved; } catch (_) {}
  setting.value=["fillmore","forest","palace"].includes(preferredScenery)?preferredScenery:"sky";
  // Keep the high-resolution terrain separate from the native sprite canvas.
  // The short-lived worker owns the renderer and releases it after one frame.
  let revision="", rendering=false;
  const backgrounds=new Map();
  let backdrop=document.querySelector("#scene-background");
  function renderRoom(view,layers) {
    return new Promise((resolve,reject)=>{
      const worker=new Worker("builder/scene-worker.js");
      const timer=setTimeout(()=>finish(null),30000);
      const stop=()=>finish(null);
      pending.signal.addEventListener("abort",stop,{once:true});
      function finish(blob){
        clearTimeout(timer);
        worker.terminate();
        pending.signal.removeEventListener("abort",stop);
        if(blob instanceof Blob) resolve(blob);
        else reject(Error(blob?.error || "Fillmore renderer unavailable"));
      }
      worker.onmessage=event=>finish(event.data);
      worker.onerror=event=>finish({error:event.message});
      worker.postMessage({view,layers});
    });
  }
  async function loadRoom(view) {
    const url="scene-frame.png?view="+view+"&v="+revision;
    const signal=pending.signal;
    const saved=await fetch(url,{signal});
    if(saved.status===200) return saved.blob();
    const packet=await fetch("scene-room",{signal});
    if(!packet.ok) throw Error("Missing Fillmore data");
    const layers=await packet.json();
    if(closed) throw Error("Builder closed");
    const blob=await renderRoom(view,layers);
    if(!closed) fetch(url,{method:"POST",body:blob,signal}).catch(()=>{});
    return blob;
  }
  function showRoom(){
    if(!backdrop) return;
    const forest=["fillmore","forest","ar2-fillmore"].includes(setting.value);
    const view=setting.value==="forest"?"forest":"clearing";
    const wanted=forest && revision && nativeArt && choice.value!=="off";
    const ready=wanted && backgrounds.get(view);
    if(ready && backdrop!==ready) {
      backdrop.replaceWith(ready);
      backdrop=ready;
    }
    backdrop.hidden=!ready;
    stage.dataset.room=ready?view:"";
    if(!wanted || rendering || backgrounds.has(view) || closed || document.hidden ||
       panel.hidden || !onScreen) return;
    rendering=true;
    backgrounds.set(view,null);
    loadRoom(view).then(blob=>new Promise((resolve,reject)=>{
      const reader=new FileReader();
      reader.onload=()=>resolve(reader.result);
      reader.onerror=reject;
      reader.readAsDataURL(blob);
    })).then(async src=>{
      // Keep the sky visible until the image can paint, including on WebKit.
      const image=new Image();
      image.id="scene-background";
      image.alt="";
      image.src=src;
      await image.decode();
      backgrounds.set(view,image);
    }).catch(error=>{
      if(!closed) console.warn("Scenery unavailable:",error.message);
    }).finally(()=>{
      rendering=false;
      if(!closed) sync();
    });
  }

  let raf=0, last=0, elapsed=57100;
  const cloud = (x,y,scale,opacity) => {
    context.save(); context.translate(x,y); context.scale(scale,scale);
    context.globalAlpha=opacity; context.fillStyle="#b6c9da"; context.beginPath();
    context.ellipse(0,0,86,12,0,0,Math.PI*2); context.ellipse(-30,-8,30,13,0,0,Math.PI*2);
    context.ellipse(12,-13,38,18,0,0,Math.PI*2); context.ellipse(48,-5,25,12,0,0,Math.PI*2);
    context.fill(); context.restore();
  };
  const glow=context.createRadialGradient(330,203,25,330,203,220);
  glow.addColorStop(0,"#47617680"); glow.addColorStop(.55,"#29415c50"); glow.addColorStop(1,"#111b2900");
  function drawPalace(t) {
    context.clearRect(0,0,640,420);
    context.fillStyle=glow; context.fillRect(0,0,640,420);
    const drift=Math.sin(t/26000)*27;
    cloud(173+drift,134,1.2,.15); cloud(455-drift,174,1,.18);
    const theta=t/14000*Math.PI*2;
    const x=320+Math.cos(theta)*190, y=224+Math.sin(theta)*83;
    const dx=-Math.sin(theta)*190, dy=Math.cos(theta)*83;
    const facing=Math.abs(dx)>Math.abs(dy)*1.4?(dx<0?"left":"right"):(dy<0?"back":"front");
    // ROM $01:A589-$A5BC: four 4-tick wing poses. $01:A7C5: two
    // 96-tick palace poses. The orbit itself is decorative, not gameplay.
    const angel=nativeArt.get("angel."+facing+"."+(Math.floor(t*60/4000)%4));
    const palace=nativeArt.get("palace.idle."+(Math.floor(t*60/96000)%2));
    const drawAngel=()=>context.drawImage(angel,Math.round(x-24),Math.round(y-27));
    if(Math.sin(theta)<0) drawAngel();
    context.drawImage(palace,200,Math.round(102+Math.sin(t/2300)*3));
    if(Math.sin(theta)>=0) drawAngel();
    cloud(130+drift*.8,340,1.1,.22); cloud(515-drift,357,.95,.23);
    cloud(335+drift*.3,390,.6,.08);
  }
  function pose(id,t,loop=true) {
    return samplePose({sprites:nativeArt,clips},id,t,loop);
  }

  const encounter=createEncounterState();
  const actorOrigin={master:[96,144],bird:[96,96],club:[96,112],leaper:[96,128],centaur:[160,288]};
  function drawActor(actor) {
    if(!actor.visible || actor.opacity<=0) return;
    const id=(actor.kind==="master"?"master":"fillmore."+actor.kind)+"."+actor.facing+"."+actor.action;
    const sprite=pose(id,actor.phase,actor.loop),origin=actorOrigin[actor.kind];
    context.drawImage(sprite,Math.round(actor.x-origin[0]),Math.round(actor.y-origin[1]));
  }

  function drawFillmore(t) {
    sampleEncounter(t,encounter);
    drawActor(encounter.enemy);
    drawActor(encounter.master);
  }
  function drawImportedMaster(state) {
    const sprite=samplePose(masterArt,"ar2-master."+state.facing+"."+state.action,state.phase,state.loop);
    context.drawImage(sprite,Math.round(state.x-128),Math.round(state.y-192));
  }
  function drawMasterClouds(t) {
    context.clearRect(0,0,640,420);
    context.fillStyle=glow;context.fillRect(0,0,640,420);
    const drift=Math.sin(t/26000)*27;
    cloud(173+drift,134,1.2,.15);cloud(455-drift,174,1,.18);
    drawImportedMaster(sampleMasterGlide(t));
    cloud(130+drift*.8,340,1.1,.22);cloud(515-drift,357,.95,.23);
    cloud(335+drift*.3,390,.6,.08);
  }
  function draw(t) {
    if(globe && setting.value==="globe"){
      globe.draw(context,globeTime);
      return;
    }
    context.clearRect(0,0,640,420);
    if(masterArt&&setting.value==="ar2-clouds") drawMasterClouds(t);
    else if(nativeArt&&setting.value==="palace") drawPalace(t);
    else if(stage.dataset.room) {
      if(masterArt&&setting.value==="ar2-fillmore") drawImportedMaster(sampleMasterPatrol(t));
      else drawFillmore(t);
    }
  }
  function describe() {
    const scene=stage.dataset.visible==="true"?setting.value:"placeholder";
    if(canvas.dataset.scene!==scene){
      const sphere=scene==="globe";
      if(sphere || canvas.dataset.scene==="globe"){
        canvas.width=sphere?globe.diameter:640;
        canvas.height=sphere?globe.diameter:420;
      }
      canvas.dataset.scene=scene;
      stage.dataset.scene=scene;
    }
    canvas.dataset.art=scene.startsWith("ar2-")?"ar2-master":scene==="placeholder"?"illustration":"native-us";
    canvas.setAttribute("data-i18n-aria",sceneMessages[scene].aria);
    window.workshopI18n.apply(canvas);
  }
  function updateSceneryChoices() {
    for(const id of ["globe","ar2-fillmore","ar2-clouds"]) {
      const available=id==="globe"?globe:masterArt&&(id!=="ar2-fillmore"||nativeArt);
      let option=setting.querySelector('[value="'+id+'"]');
      if(available&&!option) {
        option=document.createElement("option");option.value=id;
        window.workshopI18n.set(option,sceneMessages[id].label);
        if(id==="globe") setting.prepend(option);
        else setting.append(option);
      } else if(!available&&option) option.remove();
    }
    setting.value=Array.from(setting.options).some(option=>option.value===preferredScenery)?preferredScenery:globe?"globe":nativeArt?"fillmore":"sky";
  }
  async function loadArt(force=false) {
    if(force) refreshRequested=true;
    if((nativeArt&&!refreshRequested)||loading||closed||document.hidden||choice.value==="off"||(!refreshRequested&&performance.now()<retryAfter)) return;
    refreshRequested=false;
    loading=true;retryAfter=performance.now()+1500;
    try {
      const response=await fetch("scene-assets",{cache:"no-store",signal:pending.signal});
      if(!response.ok) throw new Error("Scenery unavailable");
      const data=await response.json();
      if(closed) return;
      // Each source fails independently: a damaged character pack must not
      // disable AR1 scenery, and an AR1 ROM is not needed for the cloud theme.
      if(data.available) revision=data.renderer||"";
      if(data.available&&!nativeArt) {
        try {
          const loaded=await loadSceneAtlas(data,{version:3,width:960,height:1728,frames:98,animations:28,
            scale:id=>id.startsWith("palace.")?5:id.startsWith("angel.")?3:2});
          const {sprites,clips:animations}=loaded;
          for(const [group,count] of [["palace.idle",2],["angel.front",4],["angel.back",4],["angel.left",4],["angel.right",4]]) for(let i=0;i<count;i++) if(!sprites.has(group+"."+i)) throw new Error("Missing scenery pose");
          for(const facing of ["left","right"]) {
            for(const action of ["idle","walk","sword","jump","air-sword","fall"]) if(!animations.has("master."+facing+"."+action)) throw new Error("Missing Master animation");
          }
          for(const facing of ["normal","flipped"]) {
            for(const [kind,actions] of [["bird",["fly"]],["club",["walk"]],["leaper",["rest","hop"]],["centaur",["idle","walk","charge","cast"]]]) {
              for(const action of actions) if(!animations.has("fillmore."+kind+"."+facing+"."+action)) throw new Error("Missing encounter animation");
            }
          }
          for(const id of ["fillmore.forest","fillmore.ground"]) if(!sprites.has(id)) throw new Error("Missing background");
          clips=animations;nativeArt=sprites;
        } catch (_) { /* Keep the illustrated fallback and other imports. */ }
      }
      if(!data.world) globe=null;
      else if(globe?.world!==data.world || globe?.backWorld!==data.backWorld) {
        try {
          globe=await loadGlobe(data.world,data.backWorld);
          globeTime=0;
        } catch (_) { globe=null; }
      }
      const imported=data.imports?.["ar2-master"];
      if(!imported) { masterArt=null;masterDigest=""; }
      else if(!masterArt||masterDigest!==imported.catalog?.imageSHA256) {
        try {
          const loaded=await loadSceneAtlas(imported,{version:1,width:1024,animations:16,scale:()=>2});
          for(const facing of ["left","right"]) for(const action of MASTER_ACTIONS) {
            if(!loaded.clips.has("ar2-master."+facing+"."+action)) throw new Error("Missing imported Master animation");
          }
          masterArt=loaded;masterDigest=imported.catalog.imageSHA256;
        } catch (_) { masterArt=null;masterDigest=""; }
      }
      if(closed) return;
      updateSceneryChoices();
      sync();
    } catch(error) {
      if(!closed) console.warn("Scenery unavailable:",error.message);
    } finally {
      loading=false;
      if(refreshRequested&&!closed) loadArt();
    }
  }

  function frame(now) {
    raf=0;
    if(last===0) last=now;
    const delta=now-last;
    if(delta>=1000/30) {
      const step=Math.min(delta,100);
      elapsed+=step;
      if(setting.value==="globe") globeTime+=step;
      last=now;
      draw(elapsed);
    }
    raf=requestAnimationFrame(frame);
  }
  function sync() {
    cancelAnimationFrame(raf); raf=0; last=0;
    const mode=choice.value;
    stage.dataset.motion=mode;
    document.body.dataset.sceneMotion=mode;
    showRoom();
    const visible=!!(globe&&setting.value==="globe") || !!stage.dataset.room || !!(nativeArt&&setting.value==="palace") ||
      !!(masterArt&&setting.value==="ar2-clouds");
    stage.dataset.visible=String(visible);
    describe();
    const animate=visible&&(mode==="auto"||mode==="animated")&&!reduced.matches;
    if(!animate) globeTime=0;
    canvas.dataset.running=String(animate&&!closed&&onScreen&&!document.hidden);
    if(closed || mode==="off" || document.hidden || panel.hidden || !onScreen) { canvas.dataset.running="false"; return; }
    draw(elapsed);
    if(animate) raf=requestAnimationFrame(frame);
    loadArt();
  }
  choice.addEventListener("change",() => { try { sessionStorage.setItem("workshop-scene",choice.value); } catch (_) {} sync(); });
  setting.addEventListener("change",()=>{globeTime=0;preferredScenery=setting.value;try{sessionStorage.setItem("workshop-scenery",setting.value);}catch(_){}sync();});
  reduced.addEventListener("change",sync);
  document.addEventListener("visibilitychange",sync);
  document.addEventListener("workshop:navigate",sync);
  document.addEventListener("workshop:build-state",()=>loadArt(true));
  document.addEventListener("workshop:content-imported",()=>loadArt(true));
  document.addEventListener("workshop:closed",()=>{ closed=true;pending.abort();sync(); });
  if(window.IntersectionObserver) new IntersectionObserver(entries=>{onScreen=entries[0].isIntersecting;sync();}).observe(stage);
  window.addEventListener("pagehide",() => { cancelAnimationFrame(raf); raf=0; });
  window.addEventListener("pageshow",sync);
  sync();
})();
