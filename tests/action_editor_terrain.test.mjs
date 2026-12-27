/* Exercise the offline editor's actual scripts without a browser or ROM.
 * An optional built HTML also checks every exported C golden frame. */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { webcrypto } from 'node:crypto';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const sources = path.join(root, 'tools/action_editor');
const manifest = fs.readFileSync(path.join(sources, 'editor.body.html'), 'utf8');
const scripts = [...manifest.matchAll(/<script src="([a-z0-9_]+\.js)"><\/script>/g)]
  .map(match => match[1]);

/* Only host services used during startup are stubbed. Drawing is queued;
 * decoding, classification, INI merging, gestures and native parity run real code. */
function editor(data,options={}) {
  class Element {
    constructor() {
      this.value = '';
      this.style = {};
      this.children = [];
      this.listeners = {};
      const classes=new Set();
      this.classList = {toggle(name,on=!classes.has(name)) {
        if(on)classes.add(name);else classes.delete(name);
      }, add(name) {classes.add(name);}, remove(name) {classes.delete(name);},
      contains(name) {return classes.has(name);}};
      this.attributes = {};
      this.dataset = {};
    }
    addEventListener(name,callback,options) {
      const previous=this.listeners[name];
      this.listeners[name]=previous?event=>{previous(event);callback(event);}:callback;
      (this.listenerOptions??={})[name]=options;
    }
    append(child) {this.appendChild(child);}
    appendChild(child) {
      this.children.push(child);
      if (this.children.length === 1) this.value = String(child.value);
    }
    replaceChildren(...children) {this.children=[...children];}
    getContext() { return this.context ??= {putImageData(image) {this.image=image;},
      drawImage() {},clearRect() {},setTransform() {},fillRect() {},
      beginPath() {},moveTo() {},lineTo() {},closePath() {},stroke() {},arc() {},fill() {},rect() {},clip() {},
      setLineDash(value) {this.dash=value;},measureText(text) {return {width:text.length*7};},
      fillText(text,x,y) {(this.labels??=[]).push({text,x,y});},
      strokeRect(x,y,w,h) {(this.strokes??=[]).push({x,y,w,h,color:this.strokeStyle});},
      save() {},restore() {}}; }
    getBoundingClientRect() { return this.selector==='#pixelCanvas'
      ? {left:0,top:0,width:224,height:224} : this.selector==='#tileMenu'
        ? {left:0,top:0,width:260,height:420} : this.selector==='#paletteZoom'
          ? {left:0,top:0,width:154,height:192} : this.selector==='#tilePalette'
            ? {left:620,top:10,width:330,height:600} : {left:0,top:0,width:960,height:640}; }
    setPointerCapture(id) {(this.capturedPointers??=new Set()).add(id);}
    hasPointerCapture(id) {return this.capturedPointers?.has(id)??false;}
    releasePointerCapture(id) {this.capturedPointers?.delete(id);}
    setAttribute(name,value) {this.attributes[name]=value;}
    removeAttribute(name) {delete this.attributes[name];}
    contains(other) {return other===this||this.children.some(child=>child.contains(other));}
    closest(selector) {return element(selector);}
    querySelector(selector) {return element(`${this.selector||'element'} ${selector}`);}
    focus() {documentHost.activeElement=this;}
    select() {this.selectionStart=0;this.selectionEnd=this.value.length;}
    showModal() {this.open=true;}
    close() {this.open=false;}
    click() {this.onclick?.({target:this});}
    remove() {}
    scrollIntoView() {}
  }
  const elements = new Map();
  const element = selector => {
    if (!elements.has(selector)) {
      const e=new Element();e.selector=selector;elements.set(selector,e);
      if(/^#paletteQuarterCanvas/.test(selector))e.width=e.height=8;
      if(selector==='#voxelOverlay')e.setAttribute('hidden','');
      if(selector==='#paletteStampPreview')e.width=e.height=64;
      if(/^#tileAction(?!Status)/.test(selector))element('#tileMenu').children.push(e);
    }
    return elements.get(selector);
  };
  const documentHost={addEventListener() {},querySelector:element, querySelectorAll:() => [],
    createElement:() => new Element(),createElementNS:() => new Element(),body:new Element(),
    execCommand(command) {
      if(command!=='copy')return false;
      if(!this.copyFallbackSuccess) {
        this.activeElement.listeners.copy?.({defaultPrevented:false});return false;
      }
      this.clipboardText=this.activeElement.value;
      this.activeElement.listeners.copy?.({defaultPrevented:false});return true;
    }};
  const context = vm.createContext({
    window:{__ACTION_LIGHT_RESPONSE__:Object.fromEntries(JSON.parse(fs.readFileSync(path.join(root,'assets/effects/light-response.json'),'utf8')).map(r=>[r.kind,{illumination:r.illumination,intensity:r.intensity??1,reach:r.reach??1,receivers:r.receivers??1}])),__ACTION_EFFECT_PRESETS__:JSON.parse(fs.readFileSync(path.join(root,'assets/effects/stage-presets.json'),'utf8')),__ACTION_BG__:data,__ACTION_VIEW__:options.view,__DIORAMA_LAYERS__:options.ini,
      innerWidth:960,innerHeight:640,listeners:{}, addEventListener(name,callback) {
      (this.listeners[name]??=[]).push(callback);
    }},
    document:documentHost,
    navigator:{clipboard:{async writeText(text) {documentHost.clipboardText=text;}}},
    confirm(message) {documentHost.confirmMessage=message;return documentHost.confirmAnswer!==false;},
    atob:s => Buffer.from(s, 'base64').toString('binary'),
    requestAnimationFrame() {},
    ResizeObserver:class { observe() {} },
    ImageData:class {
      constructor(width, height) {
        this.data = typeof width==='number'?new Uint8ClampedArray(width * height * 4):width;
      }
    },
    getComputedStyle:() => ({getPropertyValue:property =>
      ({'--behind':'#7c5cff','--plane':'#3d8f6b','--ahead':'#e0913a'})[property]??'#aabbcc'}),
    console,crypto:webcrypto,TextEncoder,TextDecoder,
    Blob:class {constructor(parts) {this.parts=parts;this.text=parts.join('');}},
    URL:{createObjectURL(blob) {
      documentHost.exportedText=blob.text;documentHost.exportedParts=blob.parts;
      return `blob:test-${documentHost.downloadCount=(documentHost.downloadCount||0)+1}`;},
      revokeObjectURL(url) {(documentHost.revokedUrls??=[]).push(url);}},
    setTimeout(callback) {callback();},
    devicePixelRatio:1,
  });
  for (const script of scripts)
    vm.runInContext(fs.readFileSync(path.join(sources, script), 'utf8'), context,
      {filename:script});
  return {run:code => vm.runInContext(code, context), elements};
}

function fixture() {
  const blobs = [];
  const blob = bytes => { blobs.push(bytes.toString('base64')); return blobs.length - 1; };
  const chars = blob(Buffer.alloc(0x4000));
  const palette = blob(Buffer.alloc(0x100));
  const definitions = Buffer.alloc(0x800);
  definitions.writeUInt16BE(0x2000, 8);
  const european = Buffer.from(definitions);
  european.writeUInt16BE(0x2000, 0);
  const base = {pagesWide:2, pagesHigh:1, map:blob(Buffer.alloc(512)),
    metatiles:blob(definitions)};
  const japanese = {...base, map:blob(Buffer.alloc(512, 1))};
  const eu = {...base, metatiles:blob(european)};
  const room = {group:1, map:1, bg:[base,base], chars, palette, extraChars:-1,
    video:Array(28).fill(0), videoProfile:0, raster:0, terrainVariants:[
      {profile:0, bg1:base, changedCells:0, changedMetatiles:0},
      {profile:1, bg1:japanese, changedCells:512, changedMetatiles:0},
      {profile:2, bg1:eu, changedCells:0, changedMetatiles:1},
    ]};
  return {blobs, rooms:[room, {...room, map:2}], tileWordMask:0xecff,
    bg1Attributes:0x10, bg2Attributes:1, frameWidth:256, frameHeight:224,
    terrainProfiles:[{profile:0,label:'US'}, {profile:1,label:'Japanese'},
      {profile:2,label:'European'}]};
}

/* Voxel drafts use the real INI, history, project, palette and input modules.
 * Rendering alone is mocked: hit coordinates are supplied by the C adapter. */
{
  const data=fixture(),{run,elements}=editor(data,{ini:'; kept\n[layers:01:01]\nvoxel-cell:jp = cell:2,3 front:0.2\n'});
  run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};
    SharedRoomPreview.validatePolicyDocument=()=>{};
    $('#voxelMode').value='2';$('#voxelSnap').value='.025';$('#voxelPick').value='3';$('#sharedGl').width=960;$('#sharedGl').height=640;
    const voxelHit={kind:'tile',x:2,y:3,face:'top',priority:1,front:0,back:.3,width:16,offset:0,
      quad:[[20,20],[40,20],[40,40],[20,40]],depthHandle:[30,5]};
    SharedRoomPreview.voxelPick=()=>({...voxelHit});SharedRoomPreview.voxelTile=()=>({...voxelHit});
    SharedRoomPreview.voxelObjects=()=>[];setMode('shared');$('#voxelEdit').onclick();
    VoxelEditor.select(voxelHit);$('#voxelTileFront').value='-.1';$('#voxelTileFront').oninput();`);
  assert.equal(run('VoxelEditor.pending()'),true);
  assert.equal(elements.get('#saveState').textContent,'Unsaved changes','draft preview is visibly unsaved even before Apply');
  assert.equal(elements.get('#voxelOverlay').attributes.hidden,undefined,'selection SVG removes the actual hidden attribute');
  assert.equal(elements.get('#voxelPanel').style.right,'10px','inspector docks away from a selected face on the left');
  run(`VoxelEditor.select({...voxelHit,quad:[[700,20],[720,20],[720,40],[700,40]]})`);
  assert.equal(elements.get('#voxelPanel').style.left,'10px','inspector docks away from a selected face on the right');
  run('VoxelEditor.select(voxelHit)');
  assert.doesNotMatch(run('mergeDioramaIni()'),/front:-0.1/,'preview never mutates exported/applied state');
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/voxel-cell = cell:2,3 front:-0.1/);
  assert.equal(run('ProjectEditor.save()'),null,'project save cannot silently omit a preview draft');
  assert.equal(run('ProjectEditor.dirty()'),true);
  run(`$('#room').value='1';$('#room').onchange();$('#terrain').value='2';$('#terrain').onchange();`);
  assert.equal(run('room.map'),1);assert.equal(run('terrainProfile'),0,'draft blocks room and terrain navigation');
  assert.throws(()=>run(`loadIniText('','replacement.ini')`),/Unapplied voxel preview/);
  run(`VoxelEditor.select({...voxelHit,x:3},true);VoxelEditor.edit('width',12);VoxelEditor.edit('backing','fill');
    openVoxelFacePalette(value=>VoxelEditor.edit('top-art',value));choosePaletteTile(2);applyVoxelFacePalette();`);
  assert.equal(elements.get('#voxelPlacementSummary').textContent,'12 px','collapsed placement reports its edited width');
  assert.equal(elements.get('#voxelBackingSummary').textContent,'Fill','collapsed backing reports the selected repair');
  assert.equal(elements.get('#voxelArtSummary').textContent,'Custom','collapsed artwork indicates an override');
  const previewBeforeDisclosure=run('VoxelEditor.previewSection(room,roomSectionIni(room))');
  run("$('#voxelRepair').open=true;VoxelEditor.refresh();$('#voxelRepair').open=false;VoxelEditor.refresh()");
  assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),previewBeforeDisclosure,'disclosing controls does not apply or drop a draft');
  assert.equal(run('VoxelEditor.pending()'),true);
  assert.equal(run('tileClipboard'),null,'face artwork selection does not replace the tile stamp clipboard');
  assert.equal(run('mode'),'shared','choosing face artwork retains the 3D view');
  assert.equal(run('VoxelEditor.apply()'),true);
  const saved=run('mergeDioramaIni()');
  assert.match(saved,/voxel-cell:jp = cell:2,3 front:0.2/,'other terrain stays unchanged');
  assert.match(saved,/cell:2,3 front:-0.1 width:12 backing:fill top-art:0,1000,1000,1000,1000,0,0,16/);
  assert.match(saved,/cell:3,3 width:12 backing:fill/);assert.match(saved,/; kept/);
  run('undo()');assert.doesNotMatch(run('mergeDioramaIni()'),/backing:fill/);
  run('redo()');assert.equal(run('mergeDioramaIni()'),saved);
  const files={...run('ProjectEditor.files()')};assert(run('ProjectEditor.save()'));
  run('VoxelEditor.resetSelected();VoxelEditor.apply()');assert.doesNotMatch(run('mergeDioramaIni()'),/backing:fill/);
  run(`ProjectEditor.load(${JSON.stringify(files)},'voxel.zip')`);assert.equal(run('mergeDioramaIni()'),saved);
  assert.equal(run('VoxelEditor.pending()'),false);
  assert.equal(elements.get('#voxelStatus').textContent,'','project reload clears obsolete draft messages');
  run(`VoxelEditor.select(voxelHit);VoxelEditor.edit('front',.1);undo()`);
  assert.equal(run('VoxelEditor.pending()'),false,'Undo restores the prior preview without touching applied edits');run('redo()');assert.equal(run('VoxelEditor.pending()'),true);run('VoxelEditor.discard()');
  run(`VoxelEditor.select(voxelHit);VoxelEditor.pointerDown({button:0,pointerId:7,clientX:30,clientY:5,preventDefault(){}});
    VoxelEditor.pointerMove({clientX:30,clientY:-25,preventDefault(){}});VoxelEditor.endGesture();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/voxel-cell = cell:2,3 front:0.025 /,'drag follows the projected depth axis and snaps relative to the authored value');
  run('VoxelEditor.discard()');
  run(`VoxelEditor.select({kind:'object',index:1,source:0x80A1,parent:0x82B2,animation:0x9010,priority:2,
    mode:'auto',offset:0,thickness:.1,widthScale:1,canExtrude:true});`);
  assert.equal(elements.get('#voxelObjectThickness').disabled,true,'ordinary native sprite transform fields are inactive');
  assert.doesNotMatch(elements.get('#voxelTarget').textContent,/\$80A1|priority/,'primary object heading keeps technical identity in details');
  assert.match(elements.get('#voxelObjectScope').textContent,/Source \$80A1.*parent \$82B2/);
  assert.throws(()=>run(`VoxelEditor.edit('thickness',.2)`),/Choose Extruded/);
  run(`VoxelEditor.edit('mode','extruded');VoxelEditor.edit('thickness',.2);VoxelEditor.apply();`);
  assert.match(run('mergeDioramaIni()'),/voxel-object = source:80A1 parent:82B2 animation:9010 mode:extruded thickness:0.2/);
  const again=editor(data,{ini:run('mergeDioramaIni()')});assert.match(again.run('mergeDioramaIni()'),/thickness:0.2/);
  const beforeReset=run('mergeDioramaIni()');run("$('#resetBackground').onclick()");
  assert.doesNotMatch(run('mergeDioramaIni()'),/voxel-cell/,'BG1 reset clears authored voxel cells across terrain');
  assert.match(run('mergeDioramaIni()'),/voxel-object/,'BG1 reset preserves native object family authoring');
  run('undo()');assert.equal(run('mergeDioramaIni()'),beforeReset);
  run(`VoxelEditor.select({...voxelHit,supported:false,reason:'Use tree enclosure controls.'})`);
  assert.equal(elements.get('#voxelTileFields').disabled,true);
  assert.throws(()=>run(`VoxelEditor.edit('width',10)`),/tree enclosure/);
  run('VoxelEditor.select(voxelHit)');
  const all=editor(data,{ini:'[layers:01:01]\nvoxel-cell:all = cell:1,2 width:12\nvoxel-object = source:80A1 mode:flat\nvoxel-object = source:80A1 parent:0000 mode:extruded\n'});
  assert.match(all.run('mergeDioramaIni()'),/voxel-cell:us\+jp\+eu = cell:1,2 width:12/);
  assert.equal(all.run("VoxelEditor.lines(room).filter(line=>line.startsWith('voxel-object')).length"),2,'unfiltered and zero-parent object rules remain distinct');
  assert.throws(()=>run(`VoxelEditor.parse('voxel-cell',{cell:'2,3',front:'.3',back:'.2'})`),/Back depth/);
  assert.throws(()=>run(`VoxelEditor.parse('voxel-object',{source:'0000',mode:'flat'})`),/nonzero/);
  assert.equal(elements.get('#voxelStatus').classList.contains('error'),false);
  console.log('Voxel authoring: preview isolation, terrain persistence, multiselect, face art, depth gesture, Apply/Discard, undo, guarded navigation and project round trip passed.');
}

/* Real preview callbacks retain one history entry per gesture and keep the
 * floating face picker isolated from edits made after leaving the picker. */
{
  const {run,elements}=editor(fixture());
  run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};
    SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.focusVoxelSelection=()=>true;
    $('#voxelMode').value='2';$('#voxelSnap').value='.025';$('#voxelPick').value='1';$('#sharedGl').width=960;$('#sharedGl').height=640;
    SharedRoomPreview.voxelObjects=()=>[];
    SharedRoomPreview.voxelTile=(x,y)=>({kind:'tile',x,y,face:'front',priority:0,front:0,back:.3,width:16,offset:0,faces:63,
      quad:[[20,20],[40,20],[40,40],[20,40]],frontDepthOrigin:[30,30],frontDepthHandle:[30,5]});
    VoxelEditor.selectCells([[2,3]]);VoxelEditor.edit('width',12);VoxelEditor.edit('offset',4);undo();
    const beforeArtwork=VoxelEditor.previewSection(room,roomSectionIni(room));
    $('#voxelTopArt').onclick();choosePaletteTile(2);$('#paletteFaceSize').value='8';$('#paletteFaceSize').onchange();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/top-art:.*8/,'artwork choices render before Done');
  run('closeTilePalette(false)');
  assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),run('beforeArtwork'),'Cancel restores the draft that existed when artwork opened');
  assert.equal(run('VoxelEditor.canRedoPreview()'),true,'Cancel also retains the prior Redo branch');
  run(`redo();undo();$('#voxelTopArt').onclick();choosePaletteTile(2);applyVoxelFacePalette();
    const chosenArtwork=VoxelEditor.previewSection(room,roomSectionIni(room));undo();`);
  assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),run('beforeArtwork'),'one Undo removes every choice in the accepted artwork session');
  run('redo()');assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),run('chosenArtwork'));
  run(`$('#voxelTopArt').onclick();applyVoxelFacePalette();undo();`);
  assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),run('beforeArtwork'),'Done with no choice creates no empty Undo entry');
  run(`redo();$('#voxelTopArt').onclick();choosePaletteTile(1);undo();`);
  assert.equal(run('voxelFacePalette'),null,'Undo closes the picker before changing the preview');
  assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),run('chosenArtwork'));
  run('redo()');assert.notEqual(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),run('chosenArtwork'),'Redo restores an artwork choice interrupted by Undo');
  run(`VoxelEditor.discard();VoxelEditor.edit('width',12);$('#voxelTopArt').onclick();choosePaletteTile(2);
    $('#voxelTileFront').value='-.1';$('#voxelTileFront').oninput();closeTilePalette(false);`);
  assert.equal(run('voxelFacePalette'),null,'a programmatic outside edit ends the floating artwork transaction');
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/front:-0.1 width:12 top-art:/,'Cancel cannot erase a later depth edit');
  run('undo()');
  assert.doesNotMatch(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/front:-0.1/);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/top-art:/,'depth Undo preserves the preceding artwork choice');
  run('undo()');assert.doesNotMatch(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/top-art:/);
  run(`VoxelEditor.discard();VoxelEditor.edit('width',12);VoxelEditor.edit('width',12);undo();`);
  assert.equal(run('VoxelEditor.pending()'),false,'repeating the same option does not require a no-effect Undo');
  run(`VoxelEditor.discard();VoxelEditor.edit('front',-.1);VoxelEditor.edit('top-art','0,0001,0001,0001,0001,0,0,16');
    const beforeHide=VoxelEditor.previewSection(room,roomSectionIni(room));
    $('#voxelFaceFront').checked=false;$('#voxelFaceFront').onchange();
    $('#voxelFaceFront').checked=false;$('#voxelFaceFront').onchange();undo();`);
  assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),run('beforeHide'),'repeating a face state creates no extra history entry');
  run(`$('#voxelFaceFront').checked=false;$('#voxelFaceFront').onchange();$('#voxelFaceFront').checked=true;$('#voxelFaceFront').onchange();`);
  assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),run('beforeHide'),'showing every face restores automatic material visibility without changing art/depth');
  run(`VoxelEditor.discard();$('#voxelFaceFront').checked=false;$('#voxelFaceFront').onchange();$('#voxelFaceFront').checked=true;$('#voxelFaceFront').onchange();`);
  assert.equal(run('VoxelEditor.pending()'),false,'hide then show an automatic face leaves no faces-only override');
  run(`VoxelEditor.discard();VoxelEditor.afterRender();VoxelEditor.pointerDown({button:0,pointerId:32,clientX:30,clientY:5,preventDefault(){}});
    VoxelEditor.pointerMove({clientX:30,clientY:-20,preventDefault(){}});undo();
    VoxelEditor.pointerMove({clientX:30,clientY:-45,preventDefault(){}});`);
  assert.equal(run('VoxelEditor.pending()'),false,'Undo terminates an active depth drag before further pointer movement');
  assert.equal(elements.get('#sharedGl').hasPointerCapture(32),false,'Undo releases the depth handle pointer capture');
  run(`VoxelEditor.discard();$('#voxelPreset').value='recess';$('#voxelPresetDepth').value='.1';$('#voxelPreset').onchange();
    $('#voxelPresetDepth').onfocus();$('#voxelPresetDepth').value='.2';$('#voxelPresetDepth').oninput();$('#voxelPresetDepth').onchange();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/front:0.2 back:0.5/,'changing conversion amount previews against its original source instead of compounding');
  run('undo()');assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/front:0.1 back:0.4/);
  run('redo()');assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/front:0.2 back:0.5/);
  assert.equal(elements.get('#voxelStatus').classList.contains('error'),false);
  console.log('Voxel history: live artwork checkpoints, Cancel isolation, grouped choices, semantic no-ops, restored automatic faces, interrupted drags and immediate conversion callbacks passed.');
}

/* Rendered material donors follow preview refreshes, while explicit artwork
 * and returning to Auto use the same undoable editing path. */
{
  const {run,elements}=editor(fixture());
  run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};
    SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.focusVoxelSelection=()=>true;
    $('#voxelMode').value='2';$('#sharedGl').width=960;$('#sharedGl').height=640;
    const materialHit={kind:'tile',x:2,y:3,face:'left',priority:0,front:-.1,back:.3,width:16,offset:0,faces:63,
      quad:[[20,20],[40,20],[40,40],[20,40]],sampleSource:{bg:0,x:4,y:4,size:8}};
    let renderedMaterial={...materialHit,sampleSource:{bg:0,x:8,y:8,size:8}};
    SharedRoomPreview.voxelTile=()=>({...renderedMaterial});SharedRoomPreview.voxelObjects=()=>[];
    const actualFaceSampler=paletteSampleFaceArt;let sampledMaterialHit;
    paletteSampleFaceArt=hit=>{sampledMaterialHit=hit;return actualFaceSampler(hit);};
    setMode('shared');$('#voxelEdit').onclick();VoxelEditor.select(materialHit);
    VoxelEditor.afterRender();VoxelEditor.sampleSettings();`);
  assert.equal(run('JSON.stringify(sampledMaterialHit.sampleSource)'),'{"bg":0,"x":8,"y":8,"size":8}',
    'refresh uses the current native material patch rather than the original pick');
  run(`renderedMaterial={...materialHit,sampleSource:null,sampleSourceAmbiguous:true};
    VoxelEditor.afterRender();VoxelEditor.sampleSettings();`);
  assert.equal(run('sampledMaterialHit.sampleSource'),null,'an ambiguous render explicitly clears its former donor');
  assert.equal(run('paletteSampleFaceArt(sampledMaterialHit)'),null,'refresh never chooses a random material band');
  run(`renderedMaterial={...materialHit,face:'bottom'};delete renderedMaterial.sampleSource;
    VoxelEditor.afterRender();VoxelEditor.sampleSettings();`);
  assert.equal(run('sampledMaterialHit.face'),'bottom');
  assert.equal(run('sampledMaterialHit.sampleSource'),null,'a face without donor metadata cannot inherit the old face donor');
  assert.equal(run('sampledMaterialHit.sampleSourceAmbiguous'),false,'a later unambiguous face clears the ambiguity marker');
  run(`VoxelEditor.select(materialHit);VoxelEditor.edit('width',12);VoxelEditor.edit('front',-.2);
    VoxelEditor.edit('side-art','0,0001,0002,0003,0004,4,4,8');
    VoxelEditor.edit('left-art','0,0004,0003,0002,0001,0,0,16');
    const explicitMaterial=VoxelEditor.previewSection(room,roomSectionIni(room));
    $('#voxelLeftAuto').onclick();VoxelEditor.sampleSettings();`);
  assert.equal(run('paletteArtValue(paletteSampleFaceArt(sampledMaterialHit).art)'),
    '0,0001,0002,0003,0004,4,4,8','directional Auto preserves an explicitly painted shared side');
  run('undo()');assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),run('explicitMaterial'));
  run(`redo();$('#voxelSideAuto').onclick();
    renderedMaterial={...materialHit,sampleSource:{bg:0,x:8,y:8,size:8}};
    VoxelEditor.afterRender();VoxelEditor.sampleSettings();`);
  assert.equal(run('paletteArtValue(paletteSampleFaceArt(sampledMaterialHit).art)'),
    run('paletteArtValue(paletteSourceArt(renderedMaterial.sampleSource))'),'resetting shared art returns to the current native Auto patch');
  const automaticMaterial=run('VoxelEditor.previewSection(room,roomSectionIni(room))');
  assert.match(automaticMaterial,/cell:2,3 front:-0.2 width:12/);
  assert.match(automaticMaterial,/side-art:auto left-art:auto/,'Auto restores the automatic policy without touching geometry');
  run('undo();redo();VoxelEditor.apply()');
  const saved=run('mergeDioramaIni()');
  assert.deepEqual(saved.split('\n').filter(Boolean),automaticMaterial.split('\n').filter(Boolean));
  const reload=editor(fixture(),{ini:saved});assert.equal(reload.run('mergeDioramaIni()'),saved,'Auto policy survives Apply and reload');
  assert.equal(elements.get('#voxelStatus').classList.contains('error'),false);
  console.log('Voxel material artwork: exact donor refresh, ambiguous bands, face changes, explicit precedence, Auto reset, Undo/Redo and reload passed.');
}

/* Undo commits and ends live map/pixel strokes; a new stroke forks history
 * before Redo can replay an operation from the old branch. */
{
  const {run,elements}=editor(fixture());
  run(`setMode('2d');view={...view,x:0,y:0,scale:1};brush='cell';band=2;`);
  const map=elements.get('#map2d'),mouse=(x,y)=>({clientX:x*16+2,clientY:y*16+2,button:0,preventDefault(){}});
  map.listeners.mousedown(mouse(1,0));
  assert.equal(run('pendingOp!==null'),true);
  run('undo()');
  assert.equal(run('drag'),null);assert.equal(run('pendingOp'),null);
  for(const callback of run('window.listeners.mousemove'))callback(mouse(2,0));
  assert.equal(run('st.byCell[1]'),undefined);assert.equal(run('st.byCell[2]'),undefined,'movement after Undo cannot paint untracked cells');
  map.listeners.mousedown(mouse(3,0));run('redo()');
  assert.equal(run('st.byCell[1]'),undefined,'Redo does not replay the abandoned stroke over the new one');
  assert.equal(run('st.byCell[3]'),2);assert.equal(run('redoStack.length'),0);assert.equal(run('drag'),null);
  run(`selectCell(0,0);$('#pixelScope').value='cell';`);
  const pixels=elements.get('#pixelCanvas'),pixel=x=>({clientX:x*14+2,clientY:5*14+2,button:0,pointerId:1,preventDefault(){}});
  pixels.listeners.pointerdown(pixel(3));pixels.listeners.pointermove(pixel(5));run('undo()');pixels.listeners.pointermove(pixel(9));
  assert.equal(run('pixelDrag'),false);assert.equal(run('pixelMaskAt(room,0,L,0)'),'0'.repeat(64),'pixel drag cannot resume after Undo');
  run(`undoStack.push({label:'missing target',voxel:{room:'missing',profile:0,before:{},after:{}}});
    const failedUndoLength=undoStack.length,failedRedoLength=redoStack.length;undo();`);
  assert.equal(run('undoStack.length'),run('failedUndoLength'),'an unavailable target leaves the operation available for review');
  assert.equal(run('redoStack.length'),run('failedRedoLength'),'failed restore must not move an operation onto the other history stack');
  console.log('Map history: interrupted paint/pixel gestures, new-edit Redo branching and failed-restore retention passed.');
}

/* Compact authoring regions, hidden-cell selection, copy masks and draft
 * strokes exercise the same persisted records used by the C renderer. */
{
  const {run,elements}=editor(fixture());
  run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};
    SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.focusVoxelSelection=()=>true;
    $('#voxelMode').value='2';$('#voxelSnap').value='.025';$('#voxelPick').value='1';$('#sharedGl').width=960;$('#sharedGl').height=640;
    SharedRoomPreview.voxelTile=(x,y,face)=>({kind:'tile',x,y,face:face===3?'back':'front',priority:0,front:0,back:.3,width:16,offset:0,
      visible:false,faces:63,shape:'box',quad:[[20,20],[40,20],[40,40],[20,40]],
      frontDepthOrigin:[30,30],frontDepthHandle:[30,5],backDepthOrigin:[60,30],backDepthHandle:[60,5]});
    SharedRoomPreview.voxelObjects=()=>[];
    VoxelEditor.selectCells(Array.from({length:2048},(_,i)=>[i%64,Math.floor(i/64)]));
    VoxelEditor.convert('slab');`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/cell:0,0 size:64,32 front:0.2 back:0.3 shape:box/,'2048 hidden cells collapse into one authored region');
  assert.equal(run('roomConfig(room).voxel'),undefined,'conversion remains preview-only');
  run(`VoxelEditor.edit('shape','curve');VoxelEditor.selectCells([[8,9]]);VoxelEditor.edit('top-art','0,0001,0001,0001,0001,4,4,8');`);
  const carved=run('VoxelEditor.previewSection(room,roomSectionIni(room))');
  assert.match(carved,/cell:8,9 .*top-art:0,0001,0001,0001,0001,4,4,8 .*shape:curve shape-span:0,512/,'editing one cell retains the original connected curve domain');
  run(`$('#voxelResetProperty').value='art';VoxelEditor.resetProperty();`);
  assert.doesNotMatch(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/top-art:/);
  assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room)).split("\\n").filter(l=>l.startsWith("voxel-cell")).length'),1,'removing a local artwork edit re-joins the shared profile');
  run(`VoxelEditor.edit('faces','front+top');VoxelEditor.sampleSettings();VoxelEditor.selectCells([[70,9],[71,9]]);
    VoxelEditor.edit('offset',7);$('#voxelCopyDepth').checked=true;$('#voxelCopyArt').checked=false;$('#voxelCopyShape').checked=false;VoxelEditor.applySample();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/cell:70,9 size:2,1 front:0.2 back:0.3/);
  assert.doesNotMatch(run('VoxelEditor.previewSection(room,roomSectionIni(room)).split("\\n").find(l=>l.includes("cell:70,9"))'),/shape:|faces:/,'copy mask preserves omitted target properties');
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room)).split("\\n").find(l=>l.includes("cell:70,9"))'),/offset:7/,'depth-only paste preserves target horizontal offset');
  run(`$('#voxelKeepThickness').checked=true;VoxelEditor.edit('front',.1);`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/cell:70,9 size:2,1 front:0.1 back:0.2/,'moving a plane can preserve thickness');
  run(`$('#voxelKeepThickness').checked=false;VoxelEditor.edit('shape','taper');VoxelEditor.edit('front-end',.2);VoxelEditor.edit('back-end',.2);VoxelEditor.apply();`);
  const applied=run('mergeDioramaIni()');const reload=editor(fixture(),{ini:applied});assert.equal(reload.run('mergeDioramaIni()'),applied,'compact shapes survive editor reload');
  run(`VoxelEditor.selectCells([[90,9]]);VoxelEditor.sampleSettings();$('#voxelTool').value='paint';$('#voxelTool').onchange();
    let brushX=91;SharedRoomPreview.voxelPick=()=>SharedRoomPreview.voxelTile(brushX,9,0);
    VoxelEditor.pointerDown({button:0,pointerId:8,clientX:30,clientY:30,preventDefault(){}});
    brushX=92;VoxelEditor.pointerMove({clientX:40,clientY:30,preventDefault(){}});VoxelEditor.endGesture();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/cell:91,9 size:2,1 front:0 back:0.3/);
  run('undo()');assert.equal(run('VoxelEditor.pending()'),false,'one Undo removes the entire two-cell brush stroke');
  run('redo()');assert.equal(run('VoxelEditor.pending()'),true);run('VoxelEditor.discard()');
  run(`VoxelEditor.selectCells([[8,9]]);VoxelEditor.sampleSettings();$('#voxelCopyDepth').checked=false;$('#voxelCopyShape').checked=true;
    $('#voxelTool').value='paint';$('#voxelTool').onchange();let shapeY=10;
    SharedRoomPreview.voxelPick=()=>SharedRoomPreview.voxelTile(91,shapeY,0);
    VoxelEditor.pointerDown({button:0,pointerId:10,clientX:30,clientY:30,preventDefault(){}});
    shapeY=11;VoxelEditor.pointerMove({clientX:30,clientY:40,preventDefault(){}});VoxelEditor.endGesture();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/cell:91,10 size:1,2 shape:curve shape-span:160,32/,'shape brush connects the whole stroke instead of restarting each cell');
  run(`undo();VoxelEditor.discard();$('#voxelCopyDepth').checked=true;$('#voxelCopyShape').checked=false;`);
  run(`$('#voxelTool').value='select';$('#voxelTool').onchange();VoxelEditor.select(SharedRoomPreview.voxelTile(90,9,3));
    VoxelEditor.pointerDown({button:0,pointerId:9,clientX:60,clientY:5,preventDefault(){}});
    VoxelEditor.pointerMove({clientX:60,clientY:-20,preventDefault(){}});VoxelEditor.endGesture();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/cell:90,9 back:0.4/,'back-face dragging follows its own projected depth origin');
  run('undo();undo();redo()');assert.equal(run('mergeDioramaIni()'),applied,'applied Undo/Redo cannot resurrect an obsolete draft redo');
  assert.equal(run('VoxelEditor.canRedoPreview()'),false);
  run('VoxelEditor.discard();VoxelEditor.navigate(0)');assert.match(elements.get('#voxelSelection').textContent,/576 tiles/);
  assert.throws(()=>run(`VoxelEditor.parse('voxel-cell',{cell:'0,0',shape:'taper','front-end':'.3','back-end':'.1'})`),/Bottom back/);
  console.log('Voxel conversion: compact rectangles, hidden selection, connected profiles, copy masks, thickness lock, brush undo and back-face handles passed.');
}
{
  const records=['voxel-cell:us+jp = cell:0,0 size:64,64 width:12'];
  for(let i=0;i<240;i++)records.push(`voxel-cell:us+jp = cell:${2+i%16*3},${2+Math.floor(i/16)*3} auto:1`);
  const {run}=editor(fixture(),{ini:'[layers:01:01]\n'+records.join('\n')+'\n'});
  assert.equal(run('VoxelEditor.lines(room).length'),241,'valid ordered hole masks must not expand past the C record budget');
  const encoded=run('mergeDioramaIni()');assert.equal(editor(fixture(),{ini:encoded}).run('mergeDioramaIni()'),encoded);
  const opposite=editor(fixture(),{ini:'[layers:01:01]\nvoxel-cell:us = cell:0,0 size:4,4 width:8\nvoxel-cell:us+jp = cell:1,1 size:2,2 width:10\nvoxel-cell:jp = cell:0,0 size:4,4 width:8\n'});
  const oppositeText=opposite.run('mergeDioramaIni()');
  const again=editor(fixture(),{ini:oppositeText});
  assert.equal(again.run('VoxelRecords.resolve(roomConfig(room).voxel.cells[0],1,1).width'),10);
  assert.equal(again.run('VoxelRecords.resolve(roomConfig(room).voxel.cells[1],1,1).width'),8,'different terrain overlap order survives shared-line merging');
  const prefix=editor(fixture(),{ini:'[layers:01:01]\nvoxel-object:jp = source:AAAA mode:flat\nvoxel-object:us+jp = source:B571 mode:extruded thickness:.2\nvoxel-object:us+jp = source:C572 mode:flat\n'});
  assert.equal(prefix.run('VoxelEditor.lines(room).length'),3,'extra terrain prefix must not duplicate a shared suffix');
  const object=editor(fixture(),{ini:'[layers:01:01]\nvoxel-object = source:B571 parent:0000 animation:4000 mode:flat\nvoxel-object = source:B571 mode:extruded thickness:.2\n'});
  object.run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};SharedRoomPreview.validatePolicyDocument=()=>{};
    VoxelEditor.select({kind:'object',source:0xB571,parent:0,animation:0x4000,mode:'extruded',canExtrude:true,widthScale:1});VoxelEditor.edit('width',.5);VoxelEditor.apply();`);
  assert.match(object.run('mergeDioramaIni()'),/source:B571 parent:0000 animation:4000 mode:extruded thickness:0.2 width:0.5/,'editing a wildcard-governed object retains the complete winning rule');
  object.run('VoxelEditor.resetSelected();VoxelEditor.apply()');
  assert.match(object.run('mergeDioramaIni()'),/source:B571 parent:0000 animation:4000 mode:auto/,'Auto reset masks an earlier wildcard family rule');
  console.log('Voxel codec: ordered masks, terrain-specific precedence, bounded round trip and wildcard family inheritance/reset passed.');
}

/* An attached pull moves a shared tip in XYZ while retaining a source-world
 * base. Real UI handlers use projected C handle vectors; geometry stays draft. */
{
  const {run,elements}=editor(fixture(),{ini:'[layers:01:01]\nvoxel-cell = cell:2,3 size:4,1 front:.1 back:.3 width:12 backing:fill shape:curve shape-span:48,16\n'});
  run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};SharedRoomPreview.validatePolicyDocument=()=>{};
    SharedRoomPreview.focusVoxelSelection=()=>true;SharedRoomPreview.voxelObjects=()=>[];
    SharedRoomPreview.voxelTile=(x,y)=>({kind:'tile',x,y,face:'front',priority:0,front:0,back:.3,width:16,offset:0,
      quad:[[100,40],[120,40],[120,60],[100,60]],faces:63,shape:'box'});
    let attachedProjectionArgs;
    SharedRoomPreview.voxelBendHandles=(...args)=>{attachedProjectionArgs=args;return {supported:true,anchor:[90,50],tip:[180,50],handles:[
      {axis:'x',origin:[180,50],end:[220,50],step:16},{axis:'y',origin:[180,50],end:[180,90],step:16},
      {axis:'z',origin:[180,50],end:[150,20],step:.1,fallback:true}]};};
    $('#sharedGl').width=960;$('#sharedGl').height=640;$('#voxelMode').value='2';$('#voxelSnap').value='.025';
    VoxelEditor.selectCells([[2,3],[3,3],[4,3],[5,3]]);$('#voxelTool').value='attached';$('#voxelTool').onchange();`);
  assert.equal(run('VoxelEditor.pending()'),false,'showing the attached gizmo does not author a bend');
  assert.equal(elements.get('#voxelPullFields').hidden,false);
  assert.equal(elements.get('#voxelDepthControls').hidden,true,'attached tool keeps its controls distinct from face-depth editing');
  assert(elements.get('#voxelOverlay').children.some(node=>node.textContent==='Fixed base'));
  assert(elements.get('#voxelOverlay').children.some(node=>node.textContent==='Z control'),'collapsed projected axis is identified as a screen control');
  assert(elements.get('#voxelOverlay').children.some(node=>node.attributes['stroke-dasharray']==='4 3'),'screen-control axis is dashed');
  run(`$('#voxelPullAnchor').value='right';$('#voxelPullAnchor').onchange();VoxelEditor.afterRender();
    VoxelEditor.pointerDown({button:0,pointerId:11,clientX:220,clientY:50,preventDefault(){}});
    VoxelEditor.pointerMove({clientX:240,clientY:50,preventDefault(){}});
    VoxelEditor.pointerMove({clientX:260,clientY:50,preventDefault(){}});VoxelEditor.endGesture();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/bend:x,96,32,16,0,0/,'X drag follows the projected native-pixel axis');
  assert.doesNotMatch(run('mergeDioramaIni()'),/bend:/,'attached pull stays in the preview until Apply');
  run('undo()');assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/bend:x,96,32,0,0,0/,'one Undo reverses all pointer moves in the X drag');
  run(`redo();VoxelEditor.afterRender();VoxelEditor.pointerDown({button:0,pointerId:12,clientX:180,clientY:90,preventDefault(){}});
    VoxelEditor.pointerMove({clientX:180,clientY:130,preventDefault(){}});VoxelEditor.endGesture();VoxelEditor.afterRender();
    VoxelEditor.pointerDown({button:0,pointerId:13,clientX:150,clientY:20,preventDefault(){}});
    VoxelEditor.pointerMove({clientX:120,clientY:-10,preventDefault(){}});VoxelEditor.endGesture();VoxelEditor.afterRender();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/front:0.1 back:0.3 width:12 backing:fill shape:curve shape-span:48,16 bend:x,96,32,16,16,0.1/,'XYZ tip shifts retain both source depths, width and shape domain');
  assert.equal(run('JSON.stringify(attachedProjectionArgs)'),JSON.stringify([32,48,64,16,1,96,32,16,16,.1]),'projection gets the unchanged base and actual XYZ offsets');
  run("$('#voxelPullReset').onclick()");assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/bend:x,96,32,0,0,0/,'tip reset preserves the chosen base and full source span');
  run('undo()');assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/bend:x,96,32,16,16,0.1/);
  assert.equal(run('VoxelEditor.apply()'),true);
  const saved=run('mergeDioramaIni()'),reopened=editor(fixture(),{ini:saved});
  assert.equal(reopened.run('mergeDioramaIni()'),saved,'atomic bend survives save/reload');
  reopened.run(`SharedRoomPreview.voxelBendHandles=()=>null;VoxelEditor.select({kind:'tile',x:2,y:3,face:'front',front:.1,back:.3,width:12});
    $('#voxelTool').value='attached';$('#voxelTool').onchange();`);
  assert.equal(reopened.elements.get('#voxelPullAnchor').value,'right','reopening a bent limb restores its authored base');
  assert.equal(Number(reopened.elements.get('#voxelPullX').value),16);
  run(`VoxelEditor.selectCells([[3,3]]);VoxelEditor.edit('top-art','0,0001,0001,0001,0001,4,4,8');VoxelEditor.apply();`);
  assert.equal(run('new Set(roomConfig(room).voxel.cells[0].map(r=>r.bend)).size'),1,'a local art edit preserves the shared bend token across all fragments');
  assert.equal(run("VoxelRecords.resolve(roomConfig(room).voxel.cells[0],2,3).bend"),'x,96,32,16,16,0.1');
  run(`VoxelEditor.sampleSettings();VoxelEditor.selectCells([[10,5],[11,5]]);$('#voxelCopyDepth').checked=false;$('#voxelCopyShape').checked=true;VoxelEditor.applySample();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/cell:10,5 size:2,1 .*bend:x,192,160,16,16,0.1/,'copying an attachment rebases its source span and retains right anchoring');
  run(`VoxelEditor.discard();VoxelEditor.selectCells([[3,3]]);$('#voxelResetProperty').value='bend';VoxelEditor.resetProperty();VoxelEditor.apply();`);
  assert.equal(run("VoxelRecords.resolve(roomConfig(room).voxel.cells[0],3,3).bend"),undefined);
  assert.match(run("VoxelRecords.resolve(roomConfig(room).voxel.cells[0],3,3)['top-art']"),/4,4,8$/,'resetting attachment retains artwork');
  assert.equal(run("VoxelRecords.resolve(roomConfig(room).voxel.cells[0],2,3).bend"),'x,96,32,16,16,0.1','reset stays inside the selected cell');
  run('undo()');assert.equal(run("VoxelRecords.resolve(roomConfig(room).voxel.cells[0],3,3).bend"),'x,96,32,16,16,0.1');
  run(`VoxelEditor.selectCells([[10,1],[10,2],[10,3]]);$('#voxelTool').value='attached';$('#voxelTool').onchange();`);
  assert.equal(elements.get('#voxelPullAnchor').value,'bottom','a vertical selection exposes its bottom base without interpreting artwork');
  run(`$('#voxelPullY').onfocus();$('#voxelPullY').value='-8';$('#voxelPullY').oninput();$('#voxelPullY').onchange();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/bend:y,64,16,0,-8,0/,'vertical attachments support upward tip movement');
  for(const invalid of ['z,0,16,0,0,0','x,0,0,0,0,0','x,0,16,257,0,0','x,0,16,0,0,1.21','y,0.5,16,0,0,0'])
    assert.throws(()=>run(`VoxelEditor.parse('voxel-cell',{cell:'0,0',bend:${JSON.stringify(invalid)}})`));
  assert.equal(run("VoxelEditor.parse('voxel-cell',{cell:'0,0',bend:'y,100,20,-0.5,8,-1.2'}).bend"),'y,100,20,-0.5,8,-1.2');
  console.log('Attached pull: explicit base, projected XYZ drags, shared spans, artwork carving, copy/reset, draft undo and reload passed.');
}

/* Camera gestures remain available while a Voxel draft is active, and never
 * change authored geometry or put camera navigation into edit history. */
{
  const {run,elements}=editor(fixture());
  run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};
    SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.voxelObjects=()=>[];
    const cameraTile={kind:'tile',x:2,y:3,face:'front',front:0,back:.3,width:16,offset:0,
      quad:[[20,20],[40,20],[40,40],[20,40]],depthHandle:[30,5]};
    SharedRoomPreview.voxelPick=()=>({...cameraTile});SharedRoomPreview.voxelTile=()=>({...cameraTile});
    $('#voxelMode').value='2';$('#voxelSnap').value='.025';$('#voxelPick').value='3';
    $('#sharedGl').width=960;$('#sharedGl').height=640;$('#sharedGl').clientWidth=960;$('#sharedGl').clientHeight=640;
    $('#sharedYaw').value='0';$('#sharedPitch').value='0';$('#sharedDistance').value='1';
    setMode('shared');$('#voxelEdit').onclick();VoxelEditor.select(cameraTile);VoxelEditor.edit('front','-.1');
    const beforeCameraDraft=VoxelEditor.previewSection(room,roomSectionIni(room));
    const beforeCameraApplied=mergeDioramaIni(),beforeCameraHistory=undoStack.length;
    const beforeCameraPlayer=[$('#previewPlayerX').value,$('#previewPlayerY').value];
    const pointer=(button,shiftKey,x,y,id=1)=>({button,shiftKey,pointerId:id,clientX:x,clientY:y,
      preventDefault(){this.prevented=true;}});
    const orbitStart=pointer(1,true,100,100);$('#sharedGl').listeners.pointerdown(orbitStart);
    $('#sharedGl').listeners.pointermove(pointer(1,true,140,120));`);
  assert.equal(run('orbitStart.prevented'),true);
  assert.equal(run("$('#sharedGl').hasPointerCapture(1)"),true);
  assert.equal(Number(elements.get('#sharedYaw').value),.14);
  assert.equal(Number(elements.get('#sharedPitch').value),.06);
  assert.equal(run("JSON.stringify(beforeCameraPlayer)===JSON.stringify([$('#previewPlayerX').value,$('#previewPlayerY').value])"),true,'Shift-middle does not place a receiver');
  assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room))===beforeCameraDraft'),true);
  run(`$('#sharedGl').listeners.pointerup(pointer(1,true,140,120));
    const wheelEvent={deltaY:-120,deltaMode:0,preventDefault(){this.prevented=true;}};
    $('#sharedGl').listeners.wheel(wheelEvent);`);
  assert.equal(run("$('#sharedGl').hasPointerCapture(1)"),false);
  assert.equal(run('wheelEvent.prevented'),true);
  assert(Number(elements.get('#sharedDistance').value)<1,'wheel up moves the preview closer');
  assert.equal(elements.get('#sharedGl').listenerOptions.wheel.passive,false);
  run(`$('#sharedGl').listeners.wheel({deltaY:1e6,deltaMode:1,preventDefault(){}});
    $('#sharedGl').listeners.wheel({deltaY:1e6,deltaMode:1,preventDefault(){}});`);
  assert.equal(Number(elements.get('#sharedDistance').value),2.5,'wheel zoom is bounded');
  run(`$('#sharedGl').listeners.pointerdown(pointer(1,true,100,100,2));
    $('#sharedGl').listeners.pointercancel(pointer(1,true,100,100,2));
    $('#sharedGl').listeners.pointermove(pointer(1,true,200,200,2));`);
  assert.equal(Number(elements.get('#sharedYaw').value),.14,'cancel ends camera motion');
  assert.equal(run("$('#sharedGl').hasPointerCapture(2)"),false);
  run(`$('#sharedGl').listeners.pointerdown(pointer(1,true,100,100,3));
    for(const listener of window.listeners.blur)listener({});`);
  assert.equal(run("$('#sharedGl').hasPointerCapture(3)"),false,'window blur releases capture');
  assert.equal(run('VoxelEditor.pending()'),true);
  assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room))===beforeCameraDraft'),true);
  assert.equal(run('mergeDioramaIni()===beforeCameraApplied'),true);
  assert.equal(run('undoStack.length===beforeCameraHistory'),true);
  run(`undo()`);assert.equal(run('VoxelEditor.pending()'),false,'camera input did not add draft history entries');
  console.log('Shared camera input: Shift-middle orbit, wheel zoom, receiver isolation, capture cleanup and draft preservation passed.');
}

/* Legacy plane controls commit a single gesture and stay undoable while a
 * dropdown/range/number control or the Settings dialog retains focus. */
{
  const {run,elements}=editor(fixture());
  run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};
    SharedRoomPreview.validatePolicyDocument=()=>{};$('#settingsMenu').hidden=true;
    const historyKey=(key,target,shiftKey=false)=>{const event={key,metaKey:true,shiftKey,target,
      preventDefault(){this.prevented=true;},stopPropagation(){},stopImmediatePropagation(){}};
      for(const listener of window.listeners.keydown)listener(event);return !!event.prevented;};
    const planeInput=(id,value)=>{$('#'+id).value=String(value);$('#'+id).oninput({target:$('#'+id)});};
    const strategy=$('#planeStrategy');strategy.tagName='SELECT';strategy.value='voxel';strategy.onchange({target:strategy});`);
  assert.equal(run('undoStack.length'),1);
  assert.equal(run('selectedPlaneEdit().setVoxel'),true);
  run("EditorLayout.modalOpen=()=>true");
  assert.equal(run("historyKey('z',$('#planeStrategy'))"),true,'select focus in Settings routes project Undo');
  assert.equal(run('selectedPlaneEdit().setVoxel'),false);
  run("historyKey('z',$('#planeStrategy'),true)");
  assert.equal(run('selectedPlaneEdit().setVoxel'),true);
  run("planeInput('planeDepth',24);planeInput('planeDepth',35);planeInput('planeDepth',41)");
  assert.equal(run('undoStack.length'),1,'slider input is pending until the gesture ends');
  run("$('#planeDepth').tagName='INPUT';$('#planeDepth').type='range';historyKey('z',$('#planeDepth'))");
  assert.equal(run('selectedPlaneEdit().voxel'),.18,'Undo finalizes and reverses the full slider drag');
  run("historyKey('y',$('#planeDepth'))");assert.equal(run('selectedPlaneEdit().voxel'),.41);
  run("$('#planeResetShape').onclick()");assert.equal(run('selectedPlaneEdit().setVoxel'),false);
  run('undo()');assert.equal(run('selectedPlaneEdit().voxel'),.41);
  run("planeInput('virtualZ',34);planeInput('virtualZ',45);$('#virtualZ').listeners.change({})");
  assert.equal(run('roomConfig(room).virtual[0].z'),.45);
  run('undo()');assert.equal(run('roomConfig(room).virtual[0].setZ'),false);
  run('redo()');assert.equal(run('roomConfig(room).virtual[0].z'),.45);
  run("$('#virtualReset').onclick()");assert.equal(run('roomConfig(room).virtual[0].setZ'),false);
  run('undo()');assert.equal(run('roomConfig(room).virtual[0].z'),.45);
  run("planeInput('planeAlpha',128);$('#planeAlpha').listeners.blur({});$('#room').value='1';$('#room').onchange();undo()");
  assert.equal(run('room.map'),1,'Undo navigates to the edited room');
  assert.equal(run('selectedPlaneEdit().setAlpha'),false);
  for(const [type,tagName] of [['number','INPUT'],['checkbox','INPUT'],['radio','INPUT']]) {
    run(`redo();$('#planeAlpha').tagName=${JSON.stringify(tagName)};$('#planeAlpha').type=${JSON.stringify(type)}`);
    assert.equal(run("historyKey('z',$('#planeAlpha'))"),true,`${type} focus routes authoring Undo`);
    assert.equal(run('selectedPlaneEdit().setAlpha'),false);
  }
  for(const [type,tagName] of [['text','INPUT'],['search','INPUT'],['','TEXTAREA']]) {
    run(`$('#textHistory').tagName=${JSON.stringify(tagName)};$('#textHistory').type=${JSON.stringify(type)}`);
    const length=run('undoStack.length');
    assert.equal(run("historyKey('z',$('#textHistory'))"),false,'native text Undo remains unconsumed');
    assert.equal(run('undoStack.length'),length);
  }
  assert.equal(elements.get('#settingsMenu').hidden,true);
  console.log('Plane settings history: grouped sliders, focused shortcuts, shape/reset/far-plane controls and room restoration passed.');
}

/* Native semantic groups keep source membership; one shared affine transform
 * changes the whole shape without replacing per-cell artwork or depth. */
{
  const ini='[layers:01:01]\nvoxel-cell = cell:2,3 size:2,2 front:.1 back:.3 width:12 shape:taper shape-span:48,32 front-end:.2 back-end:.3 bend:x,32,64,0,0,0 top-art:0,0010,0011,0012,0013,4,4,8\n';
  const {run,elements}=editor(fixture(),{ini});
  run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};
    SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.voxelObjects=()=>[];
    $('#voxelMode').value='2';$('#voxelSnap').value='.025';$('#voxelPick').value='3';$('#sharedGl').width=960;$('#sharedGl').height=640;
    const groupTile=(x=2,y=3)=>({kind:'tile',x,y,face:'top',front:.1,back:.3,width:16,offset:0,transformSupported:true,
      quad:[[80,80],[120,80],[120,120],[80,120]],depthHandle:[100,60]});
    SharedRoomPreview.voxelTile=(x,y)=>groupTile(x,y);SharedRoomPreview.voxelPick=()=>groupTile();
    let groupQueries=0;SharedRoomPreview.voxelGroup=()=>{groupQueries++;return {supported:true,status:'ok',kind:1,label:'Stump',
      bounds:{x:2,y:3,w:2,h:2},cells:[[2,3],[3,3],[2,4],[3,4]],pivotDepth:.2,transformSupported:true};};
    SharedRoomPreview.voxelTransformHandles=(...args)=>{window.groupHandleArgs=args;return {supported:true,pivot:[180,140],handles:[
      {axis:'x',origin:[180,140],end:[260,140],step:16},
      {axis:'y',origin:[180,140],end:[180,220],step:16},
      {axis:'z',origin:[180,140],end:[120,80],step:.1,fallback:true}]};};
    const groupPointer=(x,y,shiftKey=false)=>({button:0,pointerId:7,clientX:x,clientY:y,shiftKey,preventDefault(){}});
    setMode('shared');$('#voxelEdit').onclick();VoxelEditor.pointerDown(groupPointer(100,100));`);
  assert.equal(elements.get('#voxelSelectScope').value,'whole');
  assert.match(elements.get('#voxelSelection').textContent,/Stump · 4 tiles/);
  assert.equal(run('groupQueries'),1);
  run("$('#voxelTool').value='transform';$('#voxelTool').onchange()");
  assert.equal(elements.get('#voxelTransformFields').hidden,false);
  assert.equal(elements.get('#voxelTransformLock').checked,false,'narrowing an axis does not also change height or depth');
  run("$('#voxelTransformSx').onfocus();$('#voxelTransformSx').value='50';$('#voxelTransformSx').oninput();$('#voxelTransformSx').onchange()");
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/transform:48,80,0.2,0,0,0,0.5,1,1/);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/front:0.1 back:0.3 width:12/);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/shape:taper shape-span:48,32 front-end:0.2 back-end:0.3 bend:x,32,64,0,0,0/);
  assert.equal(run('VoxelEditor.lines(room,JSON.parse(JSON.stringify(roomConfig(room).voxel))).length'),1,'applied source remains unchanged during preview');
  run('VoxelEditor.afterRender()');
  assert(elements.get('#voxelOverlay').children.some(node=>node.attributes.id==='voxelTransformPivotMarker'));
  assert(elements.get('#voxelOverlay').children.some(node=>node.textContent==='Z control'));
  run(`VoxelEditor.pointerDown(groupPointer(260,140));VoxelEditor.pointerMove(groupPointer(280,140));
    VoxelEditor.pointerMove(groupPointer(300,140));VoxelEditor.endGesture();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/transform:48,80,0.2,8,0,0,0.5,1,1/);
  run('undo()');assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/transform:48,80,0.2,0,0,0,0.5,1,1/,'one Undo reverses the complete group move drag');
  run(`redo();VoxelEditor.afterRender();VoxelEditor.pointerDown(groupPointer(180,220));
    VoxelEditor.pointerMove(groupPointer(180,180));VoxelEditor.endGesture();VoxelEditor.afterRender();
    VoxelEditor.pointerDown(groupPointer(120,80));VoxelEditor.pointerMove(groupPointer(90,50));VoxelEditor.endGesture();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/transform:48,80,0.2,8,-8,0.05,0.5,1,1/);
  run("$('#voxelTransformLock').checked=true;VoxelEditor.resizeTransform('sy',50)");
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/transform:48,80,0.2,8,-8,0.05,0.25,0.5,0.5/,'proportional resize preserves existing axis ratios');
  run("VoxelEditor.chooseTransformPivot('center')");
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/transform:48,64,0.2,8,0,0.05,0.25,0.5,0.5/,'pivot rebase preserves the existing affine positions');
  assert.equal(run('VoxelEditor.apply()'),true);
  const saved=run('mergeDioramaIni()');assert.equal(editor(fixture(),{ini:saved}).run('mergeDioramaIni()'),saved);
  run("VoxelEditor.selectCells([[2,3]]);VoxelEditor.edit('side-art','0,0020,0021,0022,0023,0,0,16');VoxelEditor.apply()");
  assert.equal(run("VoxelRecords.resolve(roomConfig(room).voxel.cells[0],3,4).transform"),'48,64,0.2,8,0,0.05,0.25,0.5,0.5','art carving preserves the shared neighbor pivot');
  assert.equal(run("VoxelRecords.resolve(roomConfig(room).voxel.cells[0],3,4)['side-art']"),undefined);
  run(`VoxelEditor.selectWhole(groupTile());$('#voxelTool').value='select';$('#voxelTool').onchange();VoxelEditor.selectPicked(groupTile(),true)`);
  assert.equal(elements.get('#voxelSelection').textContent,'Select a surface','Shift-click toggles the entire object off');
  run("VoxelEditor.selectWhole(groupTile());VoxelEditor.refineSelection(true)");assert.match(elements.get('#voxelSelection').textContent,/12 tiles/);
  run('VoxelEditor.refineSelection(false)');assert.match(elements.get('#voxelSelection').textContent,/4 tiles/);
  run("$('#voxelSelectScope').value='tile';VoxelEditor.selectPicked(groupTile(),true)");assert.match(elements.get('#voxelSelection').textContent,/3 tiles/);
  run(`SharedRoomPreview.voxelGroup=()=>({status:'too-large',reason:'Continuous floor needs a rectangle.'});VoxelEditor.selectWhole(groupTile());`);
  assert.match(elements.get('#voxelSelection').textContent,/1 tile/);assert.match(run('VoxelEditor.status()'),/Continuous floor/);
  run(`VoxelEditor.select({...groupTile(),transformSupported:false,transformReason:'Water remains native.'});$('#voxelTool').value='transform';$('#voxelTool').onchange()`);
  assert.equal(elements.get('#voxelTransformFields').disabled,true);assert.match(elements.get('#voxelTransformHint').textContent,/Water remains native/);
  assert.throws(()=>run('VoxelEditor.setTransform({px:48,py:80,pz:.2,dx:8,dy:0,dz:0,sx:1,sy:1,sz:1})'),/Water remains native/);
  run(`VoxelEditor.select(groupTile());$('#voxelTransformReset').onclick();VoxelEditor.apply()`);
  assert.equal(run("VoxelRecords.resolve(roomConfig(room).voxel.cells[0],2,3).transform"),undefined);
  assert.match(run("VoxelRecords.resolve(roomConfig(room).voxel.cells[0],2,3)['side-art']"),/0020/);
  assert.equal(run("VoxelRecords.resolve(roomConfig(room).voxel.cells[0],3,4).transform"),'48,64,0.2,8,0,0.05,0.25,0.5,0.5');
  for(const invalid of ['1,2,0,0,0,0,1,1','8193,0,0,0,0,0,1,1,1','0,0,2.01,0,0,0,1,1,1','0,0,0,257,0,0,1,1,1','0,0,0,0,0,1.21,1,1,1','0,0,0,0,0,0,0,1,1','0,0,0,0,0,0,1,4.1,1'])
    assert.throws(()=>run(`VoxelEditor.parse('voxel-cell',{cell:'0,0',transform:${JSON.stringify(invalid)}})`));
  console.log('Whole-object editing: semantic click/Shift selection, refinement, shared pivot XYZ move/resize, artwork preservation, native guards and project roundtrip passed.');
}

/* Combining already positioned groups composes one frozen outer affine with
 * their individual transforms, so neither relative placement nor local scale
 * is erased; repeated preview events must not multiply transformations. */
{
  const {run,elements}=editor(fixture(),{ini:'[layers:01:01]\nvoxel-cell = cell:2,3 transform:40,64,.2,4,0,0,.5,1,1 top-art:0,0010,0011,0012,0013,0,0,16\nvoxel-cell = cell:3,3 transform:56,64,.2,-2,8,0,1,2,1\n'});
  run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};SharedRoomPreview.validatePolicyDocument=()=>{};
    SharedRoomPreview.voxelTransformHandles=()=>null;SharedRoomPreview.voxelObjects=()=>[];
    SharedRoomPreview.voxelTile=(x,y)=>({kind:'tile',x,y,front:.1,back:.3,width:16,transformSupported:true});
    VoxelEditor.selectCells([[2,3],[3,3]]);$('#voxelTool').value='transform';$('#voxelTool').onchange();
    const initialMixed=mergeDioramaIni();
    VoxelEditor.setTransform({px:48,py:64,pz:.2,dx:8,dy:0,dz:0,sx:1,sy:1,sz:1});
    VoxelEditor.setTransform({px:48,py:64,pz:.2,dx:16,dy:0,dz:0,sx:1,sy:1,sz:1});`);
  let preview=run('VoxelEditor.previewSection(room,roomSectionIni(room))');
  assert.match(preview,/cell:2,3 .*transform:48,64,0.2,16,0,0,0.5,1,1/);
  assert.match(preview,/cell:3,3 .*transform:48,64,0.2,14,8,0,1,2,1/);
  run('VoxelEditor.resizeTransform("sx",50)');preview=run('VoxelEditor.previewSection(room,roomSectionIni(room))');
  assert.match(preview,/cell:2,3 .*transform:48,64,0.2,16,0,0,0.25,1,1/);
  assert.match(preview,/cell:3,3 .*transform:48,64,0.2,15,8,0,0.5,2,1/);
  assert.match(elements.get('#voxelTransformSummary').textContent,/keeps existing placements/);
  assert.throws(()=>run('VoxelEditor.setTransform({px:48,py:64,pz:.2,dx:0,dy:0,dz:0,sx:1,sy:4,sz:1})'),/sy/,'a composed result beyond native limits rejects the whole operation');
  assert.equal(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),preview);
  run('VoxelEditor.discard()');assert.equal(run('mergeDioramaIni()===initialMixed'),true);
  run(`VoxelEditor.sampleSettings();VoxelEditor.selectCells([[10,5],[11,5]]);$('#voxelCopyDepth').checked=false;
    $('#voxelCopyTransform').checked=true;VoxelEditor.applySample();`);
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/cell:10,5 size:2,1 transform:168,96,0.2,4,0,0,0.5,1,1/,'copying a transform rebases its pivot into the target bounds');
  console.log('Mixed group transforms: frozen composition, noncumulative preview, bounds rejection, isolated copy mask and pivot rebasing passed.');
}

/* Focus follows the displayed world bounds, while authoring membership and
 * future pivot domains remain anchored to the original native cells. */
{
  const {run}=editor(fixture(),{ini:'[layers:01:01]\nvoxel-cell = cell:2,3 size:2,2 transform:48,80,.2,80,40,0,.5,.5,1\n'});
  run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};SharedRoomPreview.validatePolicyDocument=()=>{};
    SharedRoomPreview.voxelObjects=()=>[];SharedRoomPreview.voxelTransformHandles=()=>null;
    SharedRoomPreview.voxelTile=(x,y)=>({kind:'tile',x,y,front:.1,back:.3,width:16,offset:0});
    SharedRoomPreview.focusVoxelSelection=bounds=>{window.focusedGroup=bounds;return true;};
    VoxelEditor.selectCells([[2,3],[3,3],[2,4],[3,4]],{focus:true});`);
  assert.equal(run('JSON.stringify(window.focusedGroup)'),JSON.stringify({x:120,y:104,width:16,height:16}));
  run(`VoxelEditor.setTransform({px:48,py:80,pz:.2,dx:-80,dy:-40,dz:0,sx:.5,sy:.5,sz:1});$('#voxelFocus').onclick();`);
  assert.equal(run('JSON.stringify(window.focusedGroup)'),JSON.stringify({x:-40,y:24,width:16,height:16}));
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/cell:2,3 size:2,2 transform:48,80/,'Focus never shifts the authored cells or pivot');
  run(`VoxelEditor.discard();loadIniText('[layers:01:01]\\nvoxel-cell = cell:2,3 transform:40,64,.2,4,0,0,.5,1,1\\nvoxel-cell = cell:3,3 transform:56,64,.2,-2,8,0,1,2,1\\n','focus.ini');
    VoxelEditor.selectCells([[2,3],[3,3]]);$('#voxelFocus').onclick();`);
  assert.equal(run('JSON.stringify(window.focusedGroup)'),JSON.stringify({x:40,y:40,width:22,height:32}),'mixed placements contribute their independently transformed extents');
  run(`loadIniText('[layers:01:01]\\nvoxel-cell = cell:2,3 width:32 offset:4 bend:x,32,48,16,8,0 transform:40,64,.2,20,-10,0,2,.5,1\\n','focus.ini');
    VoxelEditor.selectCells([[2,3]]);$('#voxelFocus').onclick();`);
  assert.equal(run('JSON.stringify(window.focusedGroup)'),JSON.stringify({x:36,y:46,width:96,height:12}),'Focus applies width, offset, curved pull then the final affine');
  console.log('Group focus: positive/negative moves, mixed placements, width/offset/bend order and stable source membership passed.');
}

/* Native solids keep closed, coherent component transforms. A local authored
 * surface can move independently; partially selecting untouched native wood
 * cannot silently tear it away from an otherwise transformed stump. */
{
  const {run}=editor(fixture(),{ini:'[layers:01:01]\nvoxel-cell = cell:3,3 front:.1 back:.3 top-art:0,0010,0011,0012,0013,0,0,16\n'});
  run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};SharedRoomPreview.validatePolicyDocument=()=>{};
    SharedRoomPreview.voxelObjects=()=>[];SharedRoomPreview.voxelTransformHandles=()=>null;
    SharedRoomPreview.voxelTile=(x,y)=>({kind:'tile',x,y,front:.1,back:.3,width:16,offset:0,
      nativeGeometry:x!==3,transformSupported:true});
    let membershipQueries=0;SharedRoomPreview.voxelGroup=()=>{membershipQueries++;return {supported:true,status:'ok',label:'Stump',
      cells:[[2,3],[3,3],[2,4],[3,4]],transformSupported:true};};
    const nativeTransform={px:48,py:80,pz:.2,dx:8,dy:0,dz:0,sx:.5,sy:1,sz:1};
    VoxelEditor.selectCells([[2,3]]);`);
  assert.throws(()=>run('VoxelEditor.setTransform(nativeTransform)'),/Select the whole classified object/);
  assert.equal(run('VoxelEditor.pending()'),false,'partial native membership fails before a draft is staged');
  assert.throws(()=>run('VoxelEditor.setTransform({...nativeTransform,dx:16})'),/Select the whole classified object/);
  assert.equal(run('membershipQueries'),1,'a failed membership result is cached until the selection changes');
  run(`VoxelEditor.selectCells([[2,3],[3,3],[2,4],[3,4]]);
    VoxelEditor.setTransform({...nativeTransform,dx:0,sx:1});`);
  assert.equal(run('VoxelEditor.pending()'),false,'unchanged zero movement / 100 percent resize does not author an identity token');
  run(`VoxelEditor.setTransform(nativeTransform);
    VoxelEditor.setTransform({...nativeTransform,dx:16});VoxelEditor.afterRender();`);
  assert.equal(run('membershipQueries'),2,'a complete native component is queried once across preview input and render frames');
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/cell:3,3 .*top-art:0,0010,0011,0012,0013,0,0,16 transform:48,80,0.2,16,0,0,0.5,1,1/,'authored members receive the same group transform without losing artwork');
  run('VoxelEditor.discard();VoxelEditor.selectCells([[3,3]]);VoxelEditor.setTransform(nativeTransform)');
  assert.equal(run('membershipQueries'),2,'an independently authored surface subset does not require native component membership');
  run(`VoxelEditor.discard();loadIniText('[layers:01:01]\\nvoxel-cell = cell:2,3 transform:40,64,.2,8,0,0,1,1,1\\nvoxel-cell = cell:3,3 transform:56,64,.2,0,0,0,1,1,1\\n','mixed-native.ini');
    VoxelEditor.selectCells([[2,3],[3,3],[2,4],[3,4]]);`);
  assert.throws(()=>run('VoxelEditor.setTransform(nativeTransform)'),/one shared move\/resize transform/,'one native component cannot receive incompatible composed transforms');
  assert.equal(run('VoxelEditor.pending()'),false);
  run(`loadIniText('[layers:01:01]\\nvoxel-cell = cell:2,3 size:2,2 transform:48,80,.2,8,0,0,.5,1,1\\n','reset-native.ini');
    VoxelEditor.selectCells([[2,3]]);`);
  assert.throws(()=>run("VoxelEditor.edit('transform',undefined)"),/Select the whole classified object/,'partial Reset move/resize uses the same guard');
  assert.throws(()=>run('VoxelEditor.resetSelected()'),/Select the whole classified object/,'Reset selected cannot bypass native coherence');
  assert.throws(()=>run("VoxelEditor.edit('backing','fill')"),/backing-only overrides/,'a repair edit cannot silently promote a native transform into a box');
  assert.equal(run('VoxelEditor.pending()'),false);
  run(`VoxelEditor.sampleSettings();VoxelEditor.selectCells([[2,4]]);$('#voxelCopyDepth').checked=false;$('#voxelCopyTransform').checked=true;`);
  assert.throws(()=>run('VoxelEditor.applySample()'),/Select the whole classified object/,'copying a rebased transform onto one native member is rejected atomically');
  assert.equal(run('VoxelEditor.pending()'),false);
  run("VoxelEditor.selectCells([[2,3]]);VoxelEditor.edit('top-art','0,0020,0021,0022,0023,0,0,16')");
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/top-art:0,0020,0021,0022,0023,0,0,16 transform:48,80,0.2,8,0,0,0.5,1,1/,'local artwork preserving the common transform remains editable');
  run("VoxelEditor.selectCells([[2,3],[3,3],[2,4],[3,4]]);VoxelEditor.edit('transform',undefined)");
  assert.doesNotMatch(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/transform:/,'whole-group reset succeeds');
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/top-art:0,0020/,'whole transform reset retains local artwork');
  run(`VoxelEditor.discard();loadIniText('[layers:01:01]\\nvoxel-cell = cell:3,3 front:.1 back:.3 transform:48,80,.2,8,0,0,.5,1,1\\n','partial-authored.ini');
    VoxelEditor.selectCells([[3,3]]);$('#voxelResetProperty').value='depth';`);
  assert.throws(()=>run('VoxelEditor.resetProperty()'),/Select the whole classified object/,'removing the last authored geometry fields must not create a partial native transform');
  assert.equal(run('VoxelEditor.pending()'),false);
  console.log('Native group preflight: complete component membership, shared canonical transform, authored subsets, copy/reset guards, no-op identity and cached queries passed.');
}

/* Art Auto tokens stay serialized reset instructions without turning a
 * native transform into a prism or blocking its rear-copy ownership. */
{
  const autoArt='back-art:auto front-art:auto top-art:auto side-art:auto left-art:auto right-art:auto bottom-art:auto';
  const {run}=editor(fixture(),{ini:`[layers:01:01]\nvoxel-cell = cell:2,3 size:2,2 ${autoArt}\n`});
  run(`SharedRoomPreview.validateScenery=()=>{};SharedRoomPreview.validateEffects=()=>{};SharedRoomPreview.validatePolicyDocument=()=>{};
    SharedRoomPreview.voxelObjects=()=>[];SharedRoomPreview.voxelTransformHandles=()=>null;
    SharedRoomPreview.voxelTile=(x,y)=>({kind:'tile',x,y,front:.1,back:.3,width:16,offset:0,
      nativeGeometry:true,transformSupported:true});
    SharedRoomPreview.voxelGroup=()=>({supported:true,status:'ok',label:'Stump',
      cells:[[2,3],[3,3],[2,4],[3,4]],transformSupported:true});
    const autoTransform={px:48,py:80,pz:.2,dx:8,dy:0,dz:0,sx:.5,sy:1,sz:1};
    VoxelEditor.selectCells([[2,3]]);`);
  assert.throws(()=>run('VoxelEditor.setTransform(autoTransform)'),/Select the whole classified object/,
    'Auto surface tokens do not bypass native whole-object membership');
  assert.equal(run('VoxelEditor.pending()'),false);
  run('VoxelEditor.selectCells([[2,3],[3,3],[2,4],[3,4]]);VoxelEditor.setTransform(autoTransform)');
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/back-art:auto/,
    'BackArt Auto is accepted without deleting its serialized reset token');
  assert.match(run('VoxelEditor.previewSection(room,roomSectionIni(room))'),/transform:48,80,0.2,8,0,0,0.5,1,1/);
  assert.equal(run('VoxelEditor.apply()'),true);
  const saved=run('mergeDioramaIni()');
  assert.equal(editor(fixture(),{ini:saved}).run('mergeDioramaIni()'),saved,'Auto plus native transform round-trips');
  for(const backing of ['backing:auto','backing:none','backing:fill','backing:replace',
      'back-art:0,0010,0011,0012,0013,0,0,16']) {
    const ini=`[layers:01:01]\nvoxel-cell = cell:2,3 size:2,2 ${backing}\n`;
    run(`loadIniText(${JSON.stringify(ini)},'explicit-backing.ini');VoxelEditor.selectCells([[2,3],[3,3],[2,4],[3,4]])`);
    assert.throws(()=>run('VoxelEditor.setTransform(autoTransform)'),/backing-only overrides/,
      `${backing} remains an explicit backing instruction`);
    assert.equal(run('VoxelEditor.pending()'),false);
  }
  console.log('Art Auto transforms: native group membership, rear-art reset allowance, serialization and explicit backing authority passed.');
}

/* Final-battle material uses the same project/undo path as scenery. */
{
  const data=fixture();data.rooms[0]={...data.rooms[0],group:7,map:8};
  const {run,elements}=editor(data,{ini:'; retained\n[layers:07:08]\nbg1-policy = edge:world\n',view:{environmentalEffects:false}});
  assert.equal(elements.get('#sharedEffects').checked,false);
  assert(!manifest.includes('sharedFinalBattle'),'no room-specific enable switch');
  run('SharedRoomPreview.validateScenery=()=>{};NativeBloomEditor.refresh();');
  assert.equal(elements.get('#nebula-apply').disabled,false);
  run("$('#nebula-strength').value='1.2';$('#nebula-radius').value='11';$('#nebula-player').checked=true;$('#nebula-enemies').checked=false;$('#nebula-apply').onclick();");
  run("$('#nebula-dust').value='.45';$('#nebula-dust-scale').value='1.7';$('#nebula-dust-speed').value='3';$('#nebula-dust-blue').value='#123456';$('#nebula-dust-rose').value='#abcdef';$('#nebula-apply').onclick();");
  const exported=run('mergeDioramaIni()');
  assert.match(exported,/native-bloom = strength:1.2 radius:11 .*receivers:2/);
  assert.match(exported,/dust:0.45 dust-scale:1.7 dust-speed:3 dust-blue:123456 dust-rose:abcdef/);
  assert.match(exported,/; retained/);
  const reloaded=editor(data,{ini:exported});
  assert.equal(reloaded.run('roomConfig(room).nativeBloom.radius'),11);
  assert.equal(reloaded.run("roomConfig(room).nativeBloom['dust-blue']"),'123456');
  run('undo();undo()');assert.doesNotMatch(run('mergeDioramaIni()'),/native-bloom/);
  run('redo();redo()');assert.equal(run('mergeDioramaIni()'),exported);
  elements.get('#nebula-dust').listeners.click({shiftKey:true,preventDefault(){}});
  assert.equal(Number(elements.get('#nebula-dust').value),.3);
  elements.get('#nebula-radius').listeners.click({shiftKey:true,preventDefault(){}});
  assert.equal(Number(elements.get('#nebula-radius').value),13);
  run("$('#nebula-apply').onclick();");assert.equal(run('roomConfig(room).nativeBloom.radius'),13);
  run("$('#nebula-reset').onclick();");assert.doesNotMatch(run('mergeDioramaIni()'),/native-bloom/);
  run("$('#room').value='1';$('#room').onchange();NativeBloomEditor.refresh();");
  assert.equal(elements.get('#nebula-apply').disabled,true);
  run('undo()');assert.equal(run('room.map'),8);
  assert.equal(run('roomConfig(room).nativeBloom.receivers'),2);
}

/* Enclosure controls share ordinary project persistence and undo, while
 * preserving dormant BG authoring for the disabled state. */
{
  const data=fixture();data.rooms[0]={...data.rooms[0],group:6,map:6};
  const {run,elements}=editor(data,{ini:'; preserved\n[layers:06:06]\nbg1-policy = edge:clamp\n'});
  run('SharedRoomPreview.validateScenery=()=>{};TrunkEditor.refresh();');
  assert.equal(elements.get('#trunk-section').hidden,false);
  assert.equal(run('trunkEnabled(room)'),true);
  run("$('#trunk-depth').value='.32';$('#trunk-recess').value='.18';$('#trunk-frost').value='.6';$('#trunk-apply').onclick();");
  const saved=run('mergeDioramaIni()');
  assert.match(saved,/trunk = enabled:1 depth:0.32 recess:0.18 wrap:1 gust:1 frost:0.6 bark:1/);
  assert.match(saved,/bg1-policy = edge:clamp/);assert.match(saved,/; preserved/);
  assert.equal(editor(data,{ini:saved}).run('roomConfig(room).trunk.recess'),.18);
  run('undo()');assert.equal(run('roomConfig(room).trunk'),undefined);
  run('redo()');assert.equal(run('mergeDioramaIni()'),saved);
  run("$('#trunk-enabled').value='0';$('#trunk-apply').onclick();");
  assert.equal(run('trunkEnabled(room)'),false);
  run("$('#trunk-depth').value='1';$('#trunk-apply').onclick();");
  assert.equal(run('roomConfig(room).trunk.depth'),.32,'invalid values leave the prior settings intact');
  run("$('#trunk-reset').onclick();");assert.equal(run('trunkEnabled(room)'),true);
  run("$('#room').value='1';$('#room').onchange();TrunkEditor.refresh();");
  assert.equal(elements.get('#trunk-section').hidden,true);
  run('undo()');assert.equal(run('room.map'),6);assert.equal(run('trunkEnabled(room)'),false);
}

/* Same ROM room, independent scenery identities, including cross-scene undo. */
{
  const data=fixture(),base={...data.rooms[0],group:7,map:1,section:'',sceneLabel:'1 A — faces'};
  data.rooms=[base,{...base,section:'completion',sceneLabel:'1 B — completion scenery'}];
  const {run,elements}=editor(data,{ini:'; keep scene comments\n[layers:07:01]\nbg1-policy = edge:clamp\n[layers:07:01:completion]\nbg1-policy = edge:mirror\n'});
  assert.match(elements.get('#room').children[0].textContent,/1 A — faces/);
  assert.match(elements.get('#room').children[1].textContent,/1 B — completion scenery/);
  assert.equal(run("roomConfig(DATA.rooms[0]).policy[0].edge"),'clamp');
  assert.equal(run("roomConfig(DATA.rooms[1]).policy[0].edge"),'mirror');
  assert.equal(run('bucket(DATA.rooms[0],0)===bucket(DATA.rooms[1],0)'),false);
  assert.equal(run('stampBucket(DATA.rooms[0],0)===stampBucket(DATA.rooms[1],0)'),false);
  run("selectCell(0,0);applySelectionBand(0); $('#room').value='1';$('#room').onchange();");
  assert.equal(run('Object.keys(bucket(room,0).byCell).length'),0);
  run('undo();');
  assert.equal(run('room.section'),'');
  run("redo(); $('#room').value='1';$('#room').onchange();selectCell(0,0);applySelectionBand(2);");
  const document=run('mergeDioramaIni()');
  assert.match(document,/\[layers:07:01:completion\]/);
  assert.match(document,/keep scene comments/);
  const reloaded=editor(data,{ini:document});
  assert.equal(reloaded.run('bucket(DATA.rooms[0],0).byCell[0]'),0);
  assert.equal(reloaded.run('bucket(DATA.rooms[1],0).byCell[0]'),2);
  assert.equal(reloaded.run('roomConfig(DATA.rooms[1]).policy[0].edge'),'mirror');
  run("stampBucket(room,0).cells['-1,0']=paletteTile(L,0);const bStamp=mergeDioramaIni();");
  const stamped=editor(data,{ini:run('bStamp')});
  assert.equal(stamped.run("!!stampBucket(DATA.rooms[0],0).cells['-1,0']"),false);
  assert.equal(stamped.run("!!stampBucket(DATA.rooms[1],0).cells['-1,0']"),true);
  console.log('Death Heim A/B: separate policy/depth/tile stores, selection, undo and INI reload passed');
}

/* Policy controls edit a whole transaction; the C boundary is mocked here,
 * while the full room gate below exercises real planner acceptance and pixels. */
{
const policy=editor(fixture()),run=policy.run;
run(`let rejectPolicy=false,policyValidations=0;
  const defaultPolicy={valid:true,role:1,source:1,edge:'mirror',motion:'normal',
    horizontal:{mode:'fixed',left:80,right:80},vertical:{mode:'available',top:0,bottom:0},
    bands:[{y0:0,y1:80,anchor:'screen',edge:'repeat',motion:'fill',horizontal:{mode:'inherit',left:0,right:0}}],
    cameraX:64,cameraY:47,width:512,height:256};
  SharedRoomPreview.policyPlan=(defaults=false)=>[0,1].map(bg=>({...cloneBgPolicy(defaultPolicy),
    ...(defaults?{}:cloneBgPolicy(roomConfig(room).policy[bg]))}));
  SharedRoomPreview.validateScenery=text=>{policyValidations++;parseBgPolicyDocument(text);if(rejectPolicy)throw Error('Bands overlap across camera travel.');};
  SharedRoomPreview.validatePolicyDocument=text=>parseBgPolicyDocument(text);
  SharedRoomPreview.validateEffects=()=>{};
  BackgroundPolicyEditor.refresh();`);
assert.match(policy.elements.get('#bgPolicyEdge').children[0].textContent,/Mirror/);
assert.equal(run('ProjectEditor.dirty()'),false);
const effectsBefore=run('EffectEditor.text()');
run(`$('#bgPolicyEdge').value='world';$('#bgPolicyEdge').onchange();
  $('#bgPolicyHorizontal').value='available';$('#bgPolicyHorizontal').onchange();`);
assert.equal(run('BackgroundPolicyEditor.pending()'),true);
assert.equal(run('ProjectEditor.save()'),null);
assert.match(policy.elements.get('#projectStatus').textContent,/Apply or discard background policy drafts/);
assert.match(policy.elements.get('#projectStatus').textContent,/Fillmore room 1 \(01:01\) BG1/);
assert.equal(policy.elements.get('#projectStatus').classList.contains('error'),true);
assert.equal(policy.elements.get('#projectStatus').attributes.role,'alert');
assert.equal(policy.elements.get('#settingsDlg').open,true);
assert.equal(policy.elements.get('#bgPolicyEdge').value,'world','save preserves the draft for review');
run('EditorLayout.finishSettings()');
run(`$('#bgPolicyApply').onclick()`);
assert.equal(run('BackgroundPolicyEditor.pending()'),false);
assert.equal(run('undoStack.length'),1);
assert.equal(run('ProjectEditor.dirty()'),true);
assert.match(run('mergeDioramaIni()'),/bg1-policy = edge:world horizontal:available/);
assert.equal(run('roomConfig(room).policy[1].edge'),undefined);
assert.equal(run('EffectEditor.text()'),effectsBefore);
run('undo()');assert.equal(run('ProjectEditor.dirty()'),false);
run('redo()');assert.equal(run('roomConfig(room).policy[0].edge'),'world');
run(`$('#bgPolicyEdge').value='repeat';$('#bgPolicyEdge').onchange();setLayer(1)`);
assert.equal(run('BackgroundPolicyEditor.pending()'),true,'draft survives switching backgrounds');
assert.match(policy.elements.get('#bgPolicyDrafts').textContent,/01:01.*BG1/);
run(`$('#room').value='1';$('#room').onchange()`);
assert.equal(run('room.map'),2);
assert.equal(policy.elements.get('#bgPolicyApply').disabled,true);
const beforeDraftReview=run('mergeDioramaIni()'),draftHistory=run('undoStack.length');
assert.equal(run('ProjectEditor.save()'),null,'a different room\'s draft also prevents incomplete saves');
assert.equal(run('room.map'),1,'blocked save selects the room needing attention');
assert.equal(run('bgIndex'),0,'blocked save selects the background needing attention');
assert.equal(policy.elements.get('#bgPolicyEdge').value,'repeat');
assert.equal(run('mergeDioramaIni()'),beforeDraftReview,'review leaves all applied scenery intact');
assert.equal(run('undoStack.length'),draftHistory,'review does not apply the draft');
assert.equal(policy.elements.get('#settingsDlg').open,true);
run('EditorLayout.finishSettings()');
run('setLayer(0)');assert.equal(policy.elements.get('#bgPolicyEdge').value,'repeat');
run(`$('#bgPolicyDiscard').onclick()`);assert.equal(run('BackgroundPolicyEditor.pending()'),false);
assert.equal(run('roomConfig(room).policy[0].edge'),'world');
run(`$('#bgPolicyPainted').onclick()`);
assert.deepEqual(JSON.parse(run('JSON.stringify(roomConfig(room).policy[0].bands)')),[]);
assert.match(run('mergeDioramaIni()'),/vertical:available bands:0/);
run(`const custom={edge:'mirror',horizontal:{mode:'fixed',left:24,right:48},bands:[
    {anchor:'screen',y0:0,y1:112,edge:'mirror',motion:'normal',horizontal:{mode:'inherit',left:0,right:0}},
    {anchor:'screen',y0:112,y1:224,edge:'repeat',motion:'fill',horizontal:{mode:'fixed',left:16,right:32}}]};
  BackgroundPolicyEditor.apply(custom);`);
const beforeInvalid=run('mergeDioramaIni()'),history=run('undoStack.length');
assert.equal(run(`BackgroundPolicyEditor.apply({...custom,horizontal:{mode:'fixed',left:129,right:0}})`),false);
assert.equal(run('mergeDioramaIni()'),beforeInvalid);
run('rejectPolicy=true');assert.equal(run('BackgroundPolicyEditor.apply({...custom,edge:"raw"})'),false);
assert.match(policy.elements.get('#bgPolicyStatus').textContent,/Bands overlap/);
assert.equal(run('mergeDioramaIni()'),beforeInvalid);assert.equal(run('undoStack.length'),history);
run('rejectPolicy=false');
assert.throws(()=>run(`loadIniText('[layers:01:01]\\nbg1-policy = bands:1\\n','broken.ini')`),/missing a declared row band/);
assert.equal(run('mergeDioramaIni()'),beforeInvalid,'invalid import preserves current scenery');
assert.throws(()=>run(`parseBgPolicyDocument('[layers:01:01]\\nbg1-policy:jp = edge:mirror')`),/base room section/);
assert.throws(()=>run(`parseBgPolicyDocument('[layers:01:01:aitos-waterfall]\\nbg1-policy = edge:mirror')`),/base room section/);

run(`$('#terrain').value='1';$('#terrain').onchange()`);
assert.equal(run('roomConfig(room).policy[0].horizontal.left'),24,'policy is shared across terrain');
run(`$('#bgPolicyGuides').checked=true;BackgroundPolicyEditor.refresh();BackgroundPolicyEditor.drawGuides()`);
const context=policy.elements.get('#map2d').getContext();
assert(context.labels.some(l=>l.text.includes('policy limits')));
assert(context.labels.some(l=>l.text.includes('Band 2')));
const documents={...run('ProjectEditor.files()')};
assert(run('ProjectEditor.save()'));
assert.equal(policy.elements.get('#projectStatus').classList.contains('error'),false);
assert.equal(policy.elements.get('#projectStatus').attributes.role,'status');
assert.deepEqual({...await run('ActionProjectArchive.decode(document.exportedParts[0])')},documents);
assert.equal(run('ProjectEditor.dirty()'),false);
run(`$('#room').value='1';$('#room').onchange();undo()`);
assert.equal(run('room.map'),1,'policy undo selects the edited room');
assert.equal(run('bgIndex'),0);
run('redo()');assert.equal(run('mergeDioramaIni()'),documents['diorama-layers.ini']);
run(`$('#bgPolicyReset').onclick()`);assert.equal(run('roomIniLines(room).some(line=>line.includes("policy"))'),false);
run(`ProjectEditor.load(${JSON.stringify(documents)},'policies.zip')`);
assert.equal(run('mergeDioramaIni()'),documents['diorama-layers.ini']);
assert.equal(run('EffectEditor.text()'),effectsBefore);
// Whole-BG reset clears that BG's pending policy draft and restores it on
// undo, while the other BG's unapplied controls remain available for review.
run(`setLayer(1);$('#bgPolicyEdge').value='mirror';$('#bgPolicyEdge').onchange();
  setLayer(0);$('#bgPolicyEdge').value='transparent';$('#bgPolicyEdge').onchange();
  const beforeBackgroundReset=mergeDioramaIni(),backgroundResetHistory=undoStack.length;
  $('#resetBackground').onclick();`);
assert.equal(run('undoStack.length'),run('backgroundResetHistory')+1);
assert.equal(run('BackgroundPolicyEditor.pendingTargets().map(t=>t.bg).join(",")'),'1');
run('undo();');
assert.equal(run('mergeDioramaIni()'),run('beforeBackgroundReset'));
assert.equal(policy.elements.get('#bgPolicyEdge').value,'transparent');
assert.equal(run('BackgroundPolicyEditor.pendingTargets().map(t=>t.bg).sort().join(",")'),'0,1');
run('redo();setLayer(1);');
assert.equal(policy.elements.get('#bgPolicyEdge').value,'mirror');
console.log('Background policy controls: defaults, drafts, fill removal, caps/bands, native rejection, guides, undo, terrain sharing and project persistence passed');
}

/* Saving a project must keep every room/terrain and both documents, and must
 * never hide effect-only edits or destroy work after a failed/cancelled load. */
{
const project=editor(fixture()),pj=project.run;
pj(`SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=text=>{if(text.includes('INVALID'))throw Error('Effects rejected at line 3.');};
  loadIniText('# preserved comment\\n[unrelated]\\nname=森\\n','scenery.ini');setLayer(0);
  selectOnlyTile(0,0);applySelectionBand(0);
  $('#terrain').value='1';$('#terrain').onchange();selectOnlyTile(1,0);applySelectionBand(2);
  $('#room').value='1';$('#room').onchange();selectOnlyTile(2,0);applySelectionBand(0);
  EffectEditor.placeEmitter('soft-light',64,96);`);
assert.equal(pj('ProjectEditor.dirty()'),true);
assert.equal(project.elements.get('#saveState').textContent,'Unsaved changes');
const projectFiles={...pj('ProjectEditor.files()')};
assert.match(projectFiles['diorama-layers.ini'],/name=森/);
assert.match(projectFiles['diorama-layers.ini'],/layers:01:02/);
assert.match(projectFiles['diorama-layers.ini'],/bg1-virtual:jp/);
const projectBytes=pj('ProjectEditor.save()');
assert(projectBytes);
assert.deepEqual({...await pj('ActionProjectArchive.decode(document.exportedParts[0])')},projectFiles);
assert.equal(pj('ProjectEditor.dirty()'),false);
assert.equal(project.elements.get('#saveState').textContent,'Matches saved project');
const firstDownloadUrl=project.elements.get('#projectSave').href;
assert(pj('ProjectEditor.save()'),'an unchanged project can be saved again');
assert.notEqual(project.elements.get('#projectSave').href,firstDownloadUrl);
assert.equal(pj('document.downloadCount'),2,'each save prepares exactly one ZIP');
assert.deepEqual({...await pj('ActionProjectArchive.decode(document.exportedParts[0])')},projectFiles);
assert.equal(pj('document.revokedUrls.includes($("#projectSave").href)'),false,'the current download stays alive');
pj(`EffectEditor.editEmitter(EffectEditor.selected(),{intensity:'.5'});`);
assert.equal(pj('editorHasUnexportedChanges()'),false);
assert.equal(pj('ProjectEditor.dirty()'),true,'effect-only edits are unsaved');
assert.equal(project.elements.get('#saveState').textContent,'Unsaved changes');
pj('undo()');assert.equal(pj('ProjectEditor.dirty()'),false);
pj('redo()');assert.equal(pj('ProjectEditor.dirty()'),true);
pj(`$('#exportDownload').onclick()`);
assert.equal(pj('ProjectEditor.dirty()'),true,'scenery export cannot mark effects saved');
const failedSaveBefore=pj('EffectEditor.text()');
pj(`const originalDownloadClick=$('#projectSave').click;$('#projectSave').click=()=>{throw Error('download blocked');};ProjectEditor.save();$('#projectSave').click=originalDownloadClick;`);
assert.equal(pj('ProjectEditor.dirty()'),true);
assert.equal(pj('EffectEditor.text()'),failedSaveBefore);
assert.match(project.elements.get('#projectStatus').textContent,/download blocked/);
assert(pj(`$('#projectSave').onclick({preventDefault(){throw Error('valid save was prevented');}})`),
  'a pointer save succeeds after a failed download');
const revisedFiles={...await pj('ActionProjectArchive.decode(document.exportedParts[0])')};
assert.equal(revisedFiles['action-effects.ini'],failedSaveBefore,'second save includes the latest effect edit');
assert.equal(pj('ProjectEditor.dirty()'),false);
pj('undo()');assert.equal(pj('ProjectEditor.dirty()'),true);
pj('redo()');assert.equal(pj('ProjectEditor.dirty()'),false);
// Restore the earlier savepoint so rejection tests continue with unsaved edits.
pj('EffectEditor.restore('+JSON.stringify(projectFiles['action-effects.ini'])+');EffectEditor.markSaved();EffectEditor.restore('+JSON.stringify(failedSaveBefore)+');');
const beforeDraftSave=pj('document.downloadCount'),blockedPointer={preventDefault(){this.prevented=true;}};
pj('const savedPendingCheck=BackgroundPolicyEditor.pending;BackgroundPolicyEditor.pending=()=>true;');
assert.equal(project.elements.get('#projectSave').onclick(blockedPointer),null);
assert.equal(blockedPointer.prevented,true,'a rejected pointer save cannot download the previous ZIP');
assert.equal(pj('document.downloadCount'),beforeDraftSave);
pj('BackgroundPolicyEditor.pending=savedPendingCheck;');
const rejectedFiles={...projectFiles,'action-effects.ini':'[effects]\nversion=1\nINVALID'};
assert.throws(()=>pj(`ProjectEditor.load(${JSON.stringify(rejectedFiles)},'bad.zip')`),/Effects rejected/);
assert.equal(pj('EffectEditor.text()'),failedSaveBefore);
assert.equal(pj('ProjectEditor.dirty()'),true);
const tooManySpans='[layers:01:01]\n'+['us','jp'].map((terrain,t)=>Array.from({length:512},(_,cell)=>{
  const x=cell%32,y=Math.floor(cell/32);
  return `bg1-virtual:${terrain} = cells:${x},${y}-${x},${y} band:${(x+y+t)%2?2:0}\n`;
}).join('')).join('');
assert.throws(()=>pj(`ProjectEditor.load(${JSON.stringify({...projectFiles,'diorama-layers.ini':tooManySpans})})`),/Maximum 512/);
assert.equal(pj('mergeDioramaIni()'),projectFiles['diorama-layers.ini'],'failed scenery load retains every previous edit');
assert.equal(pj('EffectEditor.text()'),failedSaveBefore);
assert.equal(pj('ProjectEditor.dirty()'),true);
const legacyFiles=Object.entries(projectFiles).map(([name,text])=>({name,size:Buffer.byteLength(text),text:async()=>text}));
project.elements.get('#projectLoad').files=legacyFiles;
pj('document.confirmAnswer=false;');
await pj("$('#projectLoad').onchange({target:$('#projectLoad')})");
assert.equal(pj('EffectEditor.text()'),failedSaveBefore);
assert.match(pj('document.confirmMessage'),/unsaved scenery and effects/);
assert.match(project.elements.get('#projectStatus').textContent,/cancelled/);
pj('document.confirmAnswer=true;');
await pj("$('#projectLoad').onchange({target:$('#projectLoad')})");
assert.deepEqual({...pj('ProjectEditor.files()')},projectFiles);
assert.equal(pj('ProjectEditor.dirty()'),false);
assert.equal(pj('undoStack.length+redoStack.length'),0);
assert.equal(project.elements.get('#saveState').textContent,'Loaded project');
project.elements.get('#projectLoad').files=[{name:'saved-project.zip',size:projectBytes.length,
  arrayBuffer:async()=>projectBytes.buffer}];
await pj("$('#projectLoad').onchange({target:$('#projectLoad')})");
assert.deepEqual({...pj('ProjectEditor.files()')},projectFiles);
assert.equal(project.elements.get('#iniName').textContent,'saved-project.zip');
assert.equal(project.elements.get('#projectLoad').value,'');
const reopen=editor(fixture()),rp=reopen.run;
rp('SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};');
rp(`ProjectEditor.load(${JSON.stringify(projectFiles)},'reopened.zip')`);
assert.deepEqual({...rp('ProjectEditor.files()')},projectFiles);
rp(`$('#room').value='1';$('#room').onchange();$('#terrain').value='1';$('#terrain').onchange();
  EffectEditor.editEmitter(EffectEditor.mapEmitters()[0].id,{intensity:'.25'});`);
const unload={preventDefault(){this.prevented=true;}};
for(const callback of reopen.run('window.listeners.beforeunload'))callback(unload);
assert.equal(unload.prevented,true);
assert.equal(unload.returnValue,'');
rp('undo()');assert.equal(rp('ProjectEditor.dirty()'),false);
rp(`let saveKeyHandled=false;for(const callback of window.listeners.keydown)callback({key:'s',metaKey:true,
  target:$('#nativeFrame'),preventDefault(){saveKeyHandled=true;}});`);
assert.equal(rp('saveKeyHandled'),true,'Cmd-S saves the project even when a control has focus');
assert.equal(reopen.elements.get('#saveState').textContent,'Matches saved project');
console.log('Project save/load: all rooms/terrains, both INIs, ZIP and two-file imports, effect-only dirty state, undo, cancelled/rejected loads and failed-download retention passed');
}

const {run, elements} = editor(fixture());
assert.deepEqual(elements.get('#terrain').children.map(option => option.textContent),
  ['US', 'Japanese', 'European']);
run(String.raw`loadIniText('# keep\n[layers:01:01]\nbg1-virtual = cells:0,0-0,0 band:0\n'
  + 'obj2 = z:0.7\n[layers:01:01:camera:0]\nbg1 = z:0.8\n', 'custom.ini');
  setLayer(0);`);
const original = run('mergeDioramaIni()');
run(`nativeCamera.x=128; nativeFrame=9; setLayer(1);
  $('#terrain').value='1'; $('#terrain').onchange();`);
assert.equal(run('room.map'), 1);
assert.equal(run('bgIndex'), 1);
assert.equal(run('nativeCamera.x'), 128);
assert.equal(run('nativeFrame'), 9);
assert.equal(run('nativeDecodedLayers().layers[0].cellId[0]'), 1);
assert.equal(run('mergeDioramaIni()'), original);
assert.match(elements.get('#terrainInfo').textContent, /512 map cells/);
run("$('#terrain').value='2'; $('#terrain').onchange();");
assert.equal(run('nativeDecodedLayers().layers[0].cellId[0]'), 0);
assert.ok(run('nativeDecodedLayers().layers[0].words[0] & 0x2000'));
assert.equal(run('mergeDioramaIni()'), original);
run(`setLayer(0); brush='cell'; beginOp('terrain edit'); paintCell(2,0,2); commitOp();
  $('#terrain').value='0'; $('#terrain').onchange();`);
const edited = run('mergeDioramaIni()');
assert.match(edited, /bg1-virtual:eu = cells:2,0-2,0 band:2/);
assert.equal((edited.match(/\[layers:01:01\]/g) || []).length, 1);
assert.match(edited, /obj2 = z:0.7/);
assert.match(edited, /\[layers:01:01:camera:0\]\nbg1 = z:0.8/);
run(`$('#room').value='1'; $('#room').onchange();
  $('#terrain').value='1'; $('#terrain').onchange(); undo();`);
assert.equal(run('room.map'), 1);
assert.equal(run('room.terrainProfile'), 2);
assert.equal(run('L.cellId[0]'), 0);
assert.equal(run('mergeDioramaIni()'), original);
run('redo()');
assert.equal(run('mergeDioramaIni()'), edited);
assert.equal(run('bucket(terrainRoom(DATA.rooms[0],0),0) === bucket(room,0)'), false);
assert.equal(run("captureEditorSavepoint('exported'); $('#terrain').value='2'; $('#terrain').onchange(); configDirty"),
  false);
/* Selection must not create edits; Deselect must not erase saved ones. */
run("brush='select'; selectCell(0,0); selectCell(1,0);");
const beforeDeselect=run('mergeDioramaIni()');
run('deselect()');
assert.equal(run('selectedCells.size'),0);
assert.equal(run('pixelCell'),null);
assert.equal(run('mergeDioramaIni()'),beforeDeselect);
run("$('#selPrio').onclick();");
assert.equal(run('mergeDioramaIni()'),beforeDeselect);
run("band=0; $('#applyBand').onclick();");
assert.notEqual(run('mergeDioramaIni()'),beforeDeselect);
run('undo()');
assert.equal(run('mergeDioramaIni()'),beforeDeselect);

/* One black pixel on one cell leaves all other transparent pixels alone.
 * Native CHR/palette reads never consult the presentation mask. */
run("deselect(); selectCell(0,0); $('#pixelScope').value='cell'; beginOp('pixel'); editPixel(3,5); commitOp();");
assert.equal(run('pixelIsBlack(pixelMaskAt(room,0,L,0),3,5)'),true);
assert.equal(run('pixelIsBlack(pixelMaskAt(room,0,L,0),4,5)'),false);
assert.equal(run('pixelIsBlack(pixelMaskAt(room,0,L,1),3,5)'),false);
assert.equal(run('pixelOriginal(L,0,3,5)'),null);
const pixelSaved=run('mergeDioramaIni()');
assert.match(pixelSaved,/bg1-pixels:eu = cell:0,0 black:[0-9A-F]{64}/);
run('undo()');
assert.equal(run('pixelIsBlack(pixelMaskAt(room,0,L,0),3,5)'),false);
run('redo()');
assert.equal(run('mergeDioramaIni()'),pixelSaved);
run('deselect()');
assert.equal(run('mergeDioramaIni()'),pixelSaved);
run(`loadIniText(${JSON.stringify(pixelSaved)},'pixels.ini'); setLayer(0); selectCell(0,0);`);
assert.equal(run('pixelIsBlack(pixelMaskAt(room,0,L,0),3,5)'),true);
run("$('#pixelScope').value='id'; pixelBulk('whole'); $('#pixelScope').value='cell'; beginOp('restore'); editPixel(3,5,false); commitOp();");
assert.equal(run('pixelIsBlack(pixelMaskAt(room,0,L,0),3,5)'),false);
assert.equal(run('pixelIsBlack(pixelMaskAt(room,0,L,1),3,5)'),true);
run("pixelBulk('reset');");
assert.equal(run('pixelIsBlack(pixelMaskAt(room,0,L,0),3,5)'),true);
run(String.raw`loadIniText('[layers:01:01]\nbg1 = transparent:black\n','fill.ini'); setLayer(0);`);
assert.match(run('mergeDioramaIni()'),/transparent:black/);
run("selectCell(0,0); $('#pixelScope').value='cell';");
const pointerCanvas=elements.get('#pixelCanvas');
const event=(x,y)=>({clientX:x*14+2,clientY:y*14+2,button:0,pointerId:1,preventDefault(){}});
const historyBefore=run('undoStack.length');
pointerCanvas.listeners.pointerdown(event(3,5));
pointerCanvas.listeners.pointermove(event(9,5));
pointerCanvas.listeners.pointerup(event(9,5));
assert.equal(run('undoStack.length'),historyBefore+1);
for(let x=3;x<=9;x++)assert.equal(run(`pixelIsBlack(pixelMaskAt(room,0,L,0),${x},5)`),true);
run('undo()');
assert.equal(run('pixelMaskAt(room,0,L,0)'), '0'.repeat(64));

console.log('Deselect, selection-only gestures, partial pixels, undo and INI round trips passed');

console.log('Regional terrain selection, scoped INI, caches and cross-room undo passed');

/* Different BG1 terrain gets isolated masks, bands, stamps, bounds and
 * clipboards. BG2 and unused definition changes share a single authoring set. */
const familiesData=fixture();
const unused=Buffer.from(familiesData.blobs[familiesData.rooms[0].bg[0].metatiles],'base64');
unused.writeUInt16BE(0x2000,16); // metatile 2 never occurs in the map
familiesData.blobs.push(unused.toString('base64'));
familiesData.rooms[0].terrainVariants[2]={profile:2,
  bg1:{...familiesData.rooms[0].bg[0],metatiles:familiesData.blobs.length-1},
  changedCells:0,changedMetatiles:1};
// Room 2 shares its JP/EU variant instead of US/EU.
familiesData.rooms[1]={...familiesData.rooms[1],terrainVariants:[
  ...familiesData.rooms[1].terrainVariants.slice(0,2),
  {...familiesData.rooms[1].terrainVariants[1],profile:2}]};
const families=editor(familiesData);
assert.equal(families.run('editFamilies(room,0).length'),2);
assert.equal(families.run('editFamilies(room,1).length'),1);
assert.equal(families.run('editFamily(room,0).mask'),5);
families.run(`loadIniText('[layers:01:01]\\n'
  +'bg1-pixels = cell:0,0 black:'+ 'FFFF'.repeat(16)+'\\n'
  +'bg1-virtual = metatile:00 band:0\\n'
  +'bg1 = z:0.6\\n', 'us-default.ini');setLayer(0);`);
const familyIni=families.run('mergeDioramaIni()');
assert.match(familyIni,/bg1-pixels:us\+eu = cell:0,0/);
assert.match(familyIni,/bg1-virtual:us\+eu = metatile:00 band:0/);
families.run(`selectRectangle(0,0,0,0);copyTiles();stampTiles(-1,0);
  $('#terrain').value='2';$('#terrain').onchange();`);
assert.equal(families.run('stampBucket(room,0).cells["-1,0"]!==undefined'),true);
assert.equal(families.run('pixelIsBlack(pixelMaskAt(room,0,L,0),3,5)'),true);
assert.equal(families.run('tileClipboard.key===keyOf(room,0)'),true);
families.run(`$('#terrain').value='1';$('#terrain').onchange();`);
assert.equal(families.run('pixelMaskAt(room,0,L,0)'), '0'.repeat(64));
assert.equal(families.run('Object.keys(bucket(room,0).byId).length'),0);
assert.equal(families.run('Object.keys(stampBucket(room,0).cells).length'),0);
assert.equal(families.run('mapBounds(room,0,L).x0'),0);
assert.equal(families.run('stampTiles(-2,0)'),false); // frozen US art cannot leak into JP
families.run(`selectCell(0,0);$('#pixelScope').value='cell';
  beginOp('JP pixel');editPixel(4,5);commitOp();
  $('#terrain').value='0';$('#terrain').onchange();undo();`);
assert.equal(families.run('room.terrainProfile'),1); // undo restores the edited family
assert.equal(families.run('pixelIsBlack(pixelMaskAt(room,0,L,0),4,5)'),false);
families.run('redo()');
const savedFamilies=families.run('mergeDioramaIni()');
assert.match(savedFamilies,/bg1-pixels:jp = cell:0,0/);
assert.equal((savedFamilies.match(/bg1-stamp:us\+eu =/g)||[]).length,1);
families.run(`loadIniText(${JSON.stringify(savedFamilies)},'families.ini');setLayer(0);`);
assert.equal(families.run('mergeDioramaIni()'),savedFamilies);
assert.equal(families.run('resolvedPlane("bg1").z'),0.6);
families.run(`setLayer(1);selectCell(0,0);$('#pixelScope').value='cell';
  beginOp('shared BG2 pixel');editPixel(1,1);commitOp();
  $('#terrain').value='2';$('#terrain').onchange();`);
assert.equal(families.run('pixelIsBlack(pixelMaskAt(room,1,L,0),1,1)'),true);
assert.match(families.run('mergeDioramaIni()'),/bg2-pixels:us\+jp\+eu = cell:0,0/);
families.run(`loadIniText('[layers:01:02]\\n'
  +'bg1-pixels:ge = cell:0,0 black:'+ '8000'.repeat(16)+'\\n', 'german.ini');
  $('#room').value='1';$('#room').onchange();setLayer(0);`);
assert.match(families.run('mergeDioramaIni()'),/bg1-pixels:jp\+eu = cell:0,0/);
families.run(`$('#terrain').value='1';$('#terrain').onchange();`);
assert.equal(families.run('pixelIsBlack(pixelMaskAt(room,0,L,0),0,0)'),true);
families.run(`$('#terrain').value='0';$('#terrain').onchange();`);
assert.equal(families.run('pixelMaskAt(room,0,L,0)'), '0'.repeat(64));
families.run(`loadIniText('','regional-capacity.ini');$('#room').value='0';$('#room').onchange();
  setLayer(0);for(let id=0;id<255;id++)pixelBucket(room,0).byId[id]='F'.repeat(64);
  $('#terrain').value='1';$('#terrain').onchange();pixelBucket(room,0).byId[0]='F'.repeat(64);
  selectRectangle(0,0,1,0);`);
assert.equal(families.run('regionalPixelCount(room,0)'),255); // equal saved records count once
const beforeRegionalCapacity=families.run('mergeDioramaIni()');
const beforeRegionalHistory=families.run('undoStack.length');
assert.equal(families.run('fillSelectedTransparency()'),false);
assert.equal(families.run('mergeDioramaIni()'),beforeRegionalCapacity);
assert.equal(families.run('undoStack.length'),beforeRegionalHistory);
console.log('Regional family sharing, unused definitions, scoped pixels/stamps/bounds and German alias passed');

/* Context menus preserve an existing range, target a new tile without
 * painting, and use ordinary delta operations for every mutation. */
const contextEditor=editor(fixture()),cm=contextEditor.run,cmElements=contextEditor.elements;
const cmCanvas=cmElements.get('#map2d'),cmMenu=cmElements.get('#tileMenu');
const cmPoint=(x,y)=>({clientX:cm(`view.x+(${x}*16+8)*view.scale`),
  clientY:cm(`view.y+(${y}*16+8)*view.scale`),button:2,
  preventDefault(){this.prevented=true;},stopPropagation(){this.stopped=true;}});
const cmOpen=(x,y)=>{
  const ev=cmPoint(x,y);cmCanvas.listeners.mousedown(ev);cmCanvas.listeners.contextmenu(ev);
  assert.equal(ev.prevented,true);assert.equal(cmMenu.hidden,false);return ev;
};
const cmAction=name=>cmElements.get(`#tileAction${name}`).onclick();
cm(`loadIniText('','context.ini');setLayer(0);actor.show=false;
  selectRectangle(1,1,3,2);brush='class';`);
const cmOriginal=cm('mergeDioramaIni()'),cmWords=Buffer.from(cm('L.words.buffer'));
cmOpen(2,1);
assert.equal(cm('selectedCells.size'),6);
assert.equal(cm('JSON.stringify(selectionRect)'),JSON.stringify({x0:1,y0:1,x1:4,y1:3}));
assert.equal(cm('mergeDioramaIni()'),cmOriginal);
assert.equal(cm('undoStack.length'),0);
assert.equal(cm('pixelCell'),34);
assert.equal(cmElements.get('#tileActionPaste').disabled,true);
assert.equal(cmElements.get('#tileActionPriority').attributes['aria-checked'],'false');
cmAction('Priority');
assert.equal(cmMenu.hidden,true);
assert.equal(cm('selectedCells.size'),6);
assert.equal(cm('undoStack.length'),1);
assert.equal(cm('Object.keys(st.byId).length'),0); // class brush does not broaden a menu action
assert.equal(cm('Object.keys(st.byCell).length'),6);
assert.equal(cm('st.byCell[0]'),undefined);
assert.deepEqual(Buffer.from(cm('L.words.buffer')),cmWords); // authentic tile bits are immutable
cmOpen(2,1);assert.equal(cmElements.get('#tileActionPriority').attributes['aria-checked'],'true');
cmAction('Priority');assert.equal(cm('st.byCell[34]'),1);
cm('undo()');assert.equal(cm('st.byCell[34]'),2);
cm('undo()');assert.equal(cm('mergeDioramaIni()'),cmOriginal);
cmOpen(2,1);cmAction('Far');assert.equal(cm('st.byCell[34]'),0);
cmOpen(2,1);cmAction('ResetBand');assert.equal(cm('Object.keys(st.byCell).length'),0);
cm('undo()');assert.equal(cm('st.byCell[34]'),0);
cm('undo()');assert.equal(cm('mergeDioramaIni()'),cmOriginal);
cmOpen(2,1);cmAction('Copy');
assert.equal(cm('tileClipboard.w'),3);assert.equal(cm('tileClipboard.h'),2);
assert.equal(cm('mergeDioramaIni()'),cmOriginal);
cmOpen(5,4);assert.equal(cm('selectedCells.size'),1);assert.equal(cm('pixelCell'),133);
cmAction('Paste');assert.equal(cm('Object.keys(stampBucket(room,0).cells).length'),6);
assert.equal(cm('selectedStampKeys.size'),6);
assert.equal(cm('stampBucket(room,0).cells["5,4"].id'),0);
const cmPasted=cm('mergeDioramaIni()');
cm('undo()');assert.equal(cm('mergeDioramaIni()'),cmOriginal);
cm('redo()');assert.equal(cm('mergeDioramaIni()'),cmPasted);
cmOpen(6,4);assert.equal(cm('selectedStampKeys.size'),6);
cmAction('Priority');
assert.equal(cm('stampBucket(room,0).cells["5,4"].bands.every(b=>b===2)'),true);
cm('undo()');assert.equal(cm('mergeDioramaIni()'),cmPasted);
cmOpen(6,4);cmAction('Fill');
assert.equal(cm('stampBucket(room,0).cells["5,4"].black'),'F'.repeat(64));
assert.equal(cm('pixelMaskAt(room,0,L,0)'), '0'.repeat(64));
cm('undo()');assert.equal(cm('mergeDioramaIni()'),cmPasted);
cmOpen(6,4);cmAction('Remove');
assert.equal(cm('Object.keys(stampBucket(room,0).cells).length'),0);
cm('undo()');assert.equal(cm('mergeDioramaIni()'),cmPasted);
cmOpen(-1,0); // empty edge space is a valid destination without discarding selected tiles
assert.equal(cmElements.get('#tileActionPixels').disabled,true);
assert.equal(cmElements.get('#tileActionPaste').disabled,false);
cmAction('Paste');assert.equal(cm('mapBounds(room,0,L).x0'),-1);
assert.equal(cm('selectedStampKeys.size'),6);
cm('undo()');assert.equal(cm('mergeDioramaIni()'),cmPasted);
cmOpen(0,0);cmAction('Pixels');assert.equal(cm('pixelCell'),0);
assert.equal(cm('document.activeElement.selector'),'#pixelBlack');
assert.equal(cm('mergeDioramaIni()'),cmPasted);
cmOpen(0,0);cmAction('Stamp');assert.equal(cm('brush'),'stamp');
assert.equal(cm('JSON.stringify(stampHover)'), '[0,0]');
cmOpen(0,0);cmAction('Deselect');assert.equal(cm('selectedCells.size'),0);
assert.equal(cm('brush'),'select');assert.equal(cm('mergeDioramaIni()'),cmPasted);
/* A right click never pans or paints, including the Mac control-click gesture. */
cm(`brush='pan';const viewBeforeContext=JSON.stringify(view);`);cmOpen(2,2);
assert.equal(cm('drag'),null);assert.equal(cm('JSON.stringify(view)'),cm('viewBeforeContext'));
cm('closeTileMenu();brush="cell";window.navigator={platform:"MacIntel"};');
const controlClick={...cmPoint(2,2),button:0,ctrlKey:true};
cmCanvas.listeners.mousedown(controlClick);
assert.equal(cm('drag'),null);assert.equal(cm('mergeDioramaIni()'),cmPasted);
/* The menu stays inside the viewport, supports keyboard navigation, and
 * closes without losing selection on Escape, outside clicks or view changes. */
const edgeEvent={...cmPoint(2,2),clientX:958,clientY:638};
cmCanvas.listeners.contextmenu(edgeEvent);
assert.equal(cmMenu.style.left,'692px');assert.equal(cmMenu.style.top,'212px');
const cmKey=key=>({key,preventDefault(){this.prevented=true;},stopPropagation(){this.stopped=true;}});
cmMenu.listeners.keydown(cmKey('End'));
assert.equal(cm('document.activeElement.selector'),'#tileActionDeselect');
cmMenu.listeners.keydown(cmKey('Home'));
assert.equal(cm('document.activeElement.selector'),'#tileActionAddEffect');
const cmSelectionBeforeEsc=cm('selectedCells.size'),cmEsc=cmKey('Escape');
cmMenu.listeners.keydown(cmEsc);
assert.equal(cmEsc.stopped,true);assert.equal(cmMenu.hidden,true);
assert.equal(cm('selectedCells.size'),cmSelectionBeforeEsc);
const menuKeyboard={...cmKey('F10'),shiftKey:true};cmCanvas.listeners.keydown(menuKeyboard);
assert.equal(cmMenu.hidden,false);assert.equal(menuKeyboard.prevented,true);
for(const listener of cm('window.listeners.mousedown'))listener({target:cmElements.get('#tileActionCopy')});
assert.equal(cmMenu.hidden,false); // menu actions are not mistaken for outside clicks
for(const listener of cm('window.listeners.mousedown'))listener({target:cmElements.get('#room')});
assert.equal(cmMenu.hidden,true);
cmOpen(0,0);
for(const listener of cm('window.listeners.wheel'))listener({target:cmElements.get('#tileActionCopy')});
assert.equal(cmMenu.hidden,false); // a short viewport can scroll the menu itself
for(const listener of cm('window.listeners.wheel'))listener({target:cmCanvas});
assert.equal(cmMenu.hidden,true);
cmOpen(0,0);cm('setLayer(1)');assert.equal(cmMenu.hidden,true);
cmOpen(0,0);assert.equal(cmElements.get('#tileActionPaste').disabled,true);
cm('setMode("native")');assert.equal(cmMenu.hidden,true);
const cmNativeEvent=cmPoint(0,0);cmCanvas.listeners.contextmenu(cmNativeEvent);
assert.equal(cmNativeEvent.prevented,undefined);
console.log('Right-click selection, priority/bands, copy/paste, transparency, undo and keyboard menu passed');

/* Authoring gestures use the same undo history without changing scenery.
 * C parser/resolver behavior is covered by the native/WASM room gate. */
const mist=editor(fixture());
mist.run(`loadIniText('','mist.ini');setLayer(0);
  SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
  SharedRoomPreview.collisionGrid=()=>({width:16,height:16,cells:new Uint8Array(256)});
  $('#floorMistDraw').onclick();`);
const mistCanvas=mist.elements.get('#map2d');
const mistPoint=(x,y)=>({button:0,
  clientX:mist.run(`view.x+(${x}*16+2)*view.scale`),clientY:mist.run(`view.y+(${y}*16+2)*view.scale`)});
const mistScenery=mist.run('mergeDioramaIni()');
mistCanvas.listeners.mousedown(mistPoint(2,3));
for(const fn of mist.run('window.listeners.mousemove'))fn(mistPoint(8,9));
for(const fn of mist.run('window.listeners.mouseup'))fn({});
const mistText=mist.run('EffectEditor.text()');
assert.match(mistText,/ground-mist:/);
assert.match(mistText,/x=88\ny=104\nwidth=112\nheight=112/);
assert.equal(mist.run('undoStack.length'),1);
assert.equal(mist.run('mergeDioramaIni()'),mistScenery);
mist.run('undo()');assert.doesNotMatch(mist.run('EffectEditor.text()'),/ground-mist:/);
mist.run('redo()');assert.equal(mist.run('EffectEditor.text()'),mistText);
mist.run(`$('#floorMistErase').onclick();`);
mistCanvas.listeners.mousedown(mistPoint(4,5));
for(const fn of mist.run('window.listeners.mouseup'))fn({});
assert.doesNotMatch(mist.run('EffectEditor.text()'),/ground-mist:/);
mist.run('undo()');assert.equal(mist.run('EffectEditor.text()'),mistText);
mist.run(`EffectEditor.paintFloorRect(0,0,32,4,false)`);
assert.equal(mist.run('EffectEditor.text()'),mistText);
assert.match(mist.elements.get('#effectStatus').textContent,/512/);
mist.run(`$('#terrain').value='1';$('#terrain').onchange();draw2d();`);
assert.equal(mist.elements.get('#effectSource').children.length,0);
mist.run(`$('#terrain').value='0';$('#terrain').onchange();draw2d();`);
assert.equal(mist.elements.get('#effectSource').children.length,1);
assert.equal(mist.run('EffectEditor.text()'),mistText);
mist.run(`$('#emittermist-height').value='32';
  EffectEditor.updateSources({memory:{buffer:new ArrayBuffer(4)},RoomPreview_EffectCount:()=>0});`);
assert.equal(mist.elements.get('#emittermist-height').value,'32','a redraw must preserve an uncommitted inspector input');
mist.run(`$('#emittermist-height').onchange({target:$('#emittermist-height')});`);
assert.match(mist.run('EffectEditor.text()'),/mist-height=32/);
mist.run('undo()');assert.equal(mist.run('EffectEditor.text()'),mistText);
console.log('Mist brush: one-step undo/redo, region erase, terrain isolation, size bound and unchanged scenery passed');
/* Native handles use sparse member records and never paint scenery. */
const nativeEditor=editor(fixture()),nr=nativeEditor.run,nc=nativeEditor.elements.get('#map2d');
nr(`loadIniText('','native.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
  const buffer=new ArrayBuffer(32);new Uint8Array(buffer).set([0,...new TextEncoder().encode('forest-forward'),0]);
  EffectEditor.updateSources({memory:{buffer},RoomPreview_EffectCount:()=>1,RoomPreview_KindName:()=>1,
    RoomPreview_SourceValue:(i,f)=>f===1?1:0,RoomPreview_ReachSupported:()=>0,RoomPreview_MemberCount:()=>1,
    RoomPreview_MemberValue:(i,m,f)=>[1,200,180,80,120,1][f]});
  $('#effectSource').value='member:01:01:0:forest-forward:00000001';$('#effectSource').onchange({target:$('#effectSource')});
  $('#emitterMapEdit').onclick();`);
assert.equal(nativeEditor.elements.get('#nativeShapeControls').hidden,false);
assert.equal(nativeEditor.elements.get('#receiverControls').hidden,false);
const nativeScenery=nr('mergeDioramaIni()'),nativeBefore=nr('EffectEditor.text()');
const np=(x,y)=>({button:0,clientX:nr(`view.x+${x}*view.scale`),clientY:nr(`view.y+${y}*view.scale`)});
nc.listeners.mousedown(np(200,180));for(const fn of nr('window.listeners.mousemove'))fn(np(232,196));
assert.equal(nr('EffectEditor.text()'),nativeBefore);
for(const fn of nr('window.listeners.mouseup'))fn({});
assert.match(nr('EffectEditor.text()'),/member:01:01:0:forest-forward:00000001/);
assert.match(nr('EffectEditor.text()'),/offset-x=32\noffset-y=16\nwidth-scale=1\nlength-scale=1/);
assert.equal(nr('mergeDioramaIni()'),nativeScenery);
const nativeMoved=nr('EffectEditor.text()');nr('undo()');assert.equal(nr('EffectEditor.text()'),nativeBefore);
nr('redo()');assert.equal(nr('EffectEditor.text()'),nativeMoved);
nr(`$('#nativeAngle').value='12';$('#nativeAngle').onchange({target:$('#nativeAngle')});`);
assert.match(nr('EffectEditor.text()'),/angle=12/);
nr(`$('#effectReset').onclick()`);assert.doesNotMatch(nr('EffectEditor.text()'),/member:/);
nr('undo()');assert.match(nr('EffectEditor.text()'),/angle=12/);
console.log('Native member controls: stable IDs, drag commit/undo, direction, reset and unchanged scenery passed');

/* Complete field extraction is transactional, preserves exact untouched text,
 * and config geometry supplies the bases for existing map handles. */
const fieldEditor=editor(fixture()),fr=fieldEditor.run;
const fieldData=fs.readFileSync(path.join(root,'assets/effects/forest-ray-field.ini'),'utf8')
  .split('\n').filter(line=>line&&!line.startsWith('[')&&!line.startsWith('#')&&!line.startsWith('version=')&&!line.startsWith('enabled='))
  .join('\n')+'\n';
fr(`loadIniText('','complete.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
  SharedRoomPreview.rayFieldDefinition=()=>${JSON.stringify(fieldData)};
  SharedRoomPreview.rayFieldMapScale=()=>[2,1];
  const fieldBuffer=new ArrayBuffer(40);new Uint8Array(fieldBuffer).set(new TextEncoder().encode('forest-canopy\0'),1);
  EffectEditor.updateCatalogue({memory:{buffer:fieldBuffer},RoomPreview_KindName:()=>1,RoomPreview_ReachSupported:()=>0,
    RoomPreview_CatalogueCount:()=>1,RoomPreview_CatalogueValue:(i,f)=>[0x46000000,1,0,0,768,544,0,12,2,1][f],
    RoomPreview_CatalogueMemberValue:(i,m,f)=>[m+1,240+m*100,0,112,544,1][f]});
  EffectEditor.openModal('source:01:01:0:forest-canopy:46000000');$('#effectDefinitionCreate').onclick();`);
assert.equal(fieldEditor.elements.get('#effectDefinitionControls').hidden,false);
assert.match(fr('EffectEditor.text()'),/\[field:01:01:0:ray-field:46000000\]/);
assert.equal(fr('undoStack.length'),0);
fr(`EffectEditor.editEmitter(EffectEditor.selected(),{'ray-1':'900 60 .75 .5 1 0','origin-y':'80','ray-count':3});`);
assert.equal(fr('EffectEditor.mapEmitters().find(e=>e.kind==="forest-canopy"&&!e.family).x'),1800);
assert.equal(fr('EffectEditor.mapEmitters().find(e=>e.kind==="forest-canopy"&&!e.family).y'),80);
assert.equal(fr('EffectEditor.mapEmitters().filter(e=>e.kind==="forest-canopy"&&!e.family).length'),3);
assert.doesNotMatch(fr('EffectEditor.text()'),/^ray-4=/m);
fr(`$('#effectInspectorClose').onclick()`);
assert.doesNotMatch(fr('EffectEditor.text()'),/\[field:/);
assert.equal(fr('EffectEditor.mapEmitters().filter(e=>e.kind==="forest-canopy"&&!e.family).length'),12);
fr(`EffectEditor.openModal('source:01:01:0:forest-canopy:46000000');$('#effectDefinitionCreate').onclick();$('#effectInspectorApply').onclick()`);
const completeText=fr('EffectEditor.text()');assert.equal(fr('undoStack.length'),1);
assert.match(completeText,/profile-2=/);assert.match(completeText,/leaf-shape=/);
fr('undo()');assert.doesNotMatch(fr('EffectEditor.text()'),/\[field:/);
fr('redo()');assert.equal(fr('EffectEditor.text()'),completeText);
fr(`EffectEditor.removeEffect('field:01:01:0:ray-field:46000000')`);
assert.match(fr('EffectEditor.text()'),/enabled=0/,'disabling a definition must not restore its native fallback');
fr('undo()');assert.equal(fr('EffectEditor.text()'),completeText);
fr(`EffectEditor.selectEmitter('field:01:01:0:ray-field:46000000');$('#effectReset').onclick();
  EffectEditor.placeEmitter('ray-field',640,320);`);
assert.match(fr('EffectEditor.text()'),/origin-y=320/);assert.match(fr('EffectEditor.text()'),/^ray-1=320 /m);
assert.match(fr('EffectEditor.text()'),/witness-count=0/);
console.log('Complete ray-field extraction, editing, handle alignment, apply/cancel/undo, disable/reset and two-axis placement passed');


/* Complete water definitions retain linked contacts and native member bases. */
const waterEditor=editor(fixture()),wr=waterEditor.run;
const waterData=fs.readFileSync(path.join(root,'assets/effects/cave-water-field.ini'),'utf8')
 .split('\n').filter(line=>line&&!/^[;#[]/.test(line)&&!line.startsWith('version=')&&!line.startsWith('enabled=')).join('\n')+'\n';
wr(`loadIniText('','water.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 SharedRoomPreview.waterFieldDefinition=()=>${JSON.stringify(waterData)};SharedRoomPreview.waterFieldMapScale=()=>[2,4];
 const waterBuffer=new ArrayBuffer(40);new Uint8Array(waterBuffer).set(new TextEncoder().encode('cave-water\0'),1);
 EffectEditor.updateCatalogue({memory:{buffer:waterBuffer},RoomPreview_KindName:()=>1,RoomPreview_ReachSupported:()=>0,
 RoomPreview_CatalogueCount:()=>1,RoomPreview_CatalogueValue:(i,f)=>[0xc2000200,1,0,0,768,544,0,7,1,1][f],
 RoomPreview_CatalogueMemberValue:(i,m,f)=>[m+1,440,896,880,16,0][f]});
 EffectEditor.openModal('source:01:01:0:cave-water:c2000200');$('#effectDefinitionCreate').onclick();`);
assert.match(wr('EffectEditor.text()'),/\[field:01:01:0:water-field:c2000200\]/);
assert.match(wr('EffectEditor.text()'),/contour-3=.*127/);
wr(`EffectEditor.editEmitter(EffectEditor.selected(),{'pool-1':'20 500 600'});`);
assert.equal(wr('EffectEditor.mapEmitters().find(e=>e.kind==="cave-water"&&!e.family).x'),260);
wr(`$('#effectInspectorClose').onclick()`);assert.doesNotMatch(wr('EffectEditor.text()'),/\[field:/);
wr(`EffectEditor.openModal('source:01:01:0:cave-water:c2000200');$('#effectDefinitionCreate').onclick();$('#effectInspectorApply').onclick()`);
assert.equal(wr('undoStack.length'),1);
wr(`EffectEditor.removeEffect('field:01:01:0:water-field:c2000200')`);
assert.equal(wr('EffectEditor.mapEmitters().find(e=>e.kind==="cave-water"&&!e.family).enabled'),false);
wr(`undo();EffectEditor.selectEmitter('field:01:01:0:water-field:c2000200');$('#effectReset').onclick();EffectEditor.placeEmitter('water-field',640,320);`);
assert.match(wr('EffectEditor.text()'),/counts=1 0 0 0/);assert.match(wr('EffectEditor.text()'),/pool-1=296 344 80/);
assert.match(wr('EffectEditor.text()'),/components=1/);
console.log('Complete water contacts, contour gaps, marker bases, apply/cancel/undo, disable/reset and owning-layer placement passed');

/* Linked moon field lives in BG2 coordinates; drag and modal edits share undo. */
const moonEditor=editor(fixture()),mr=moonEditor.run;
const moonData=fs.readFileSync(path.join(root,'assets/effects/moon-field.ini'),'utf8')
 .split('\n').filter(line=>line&&!/^[;#[]/.test(line)&&!line.startsWith('version=')&&!line.startsWith('enabled=')).join('\n')+'\n';
mr(`loadIniText('','moon.ini');setLayer(1);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 SharedRoomPreview.moonFieldDefinition=()=>${JSON.stringify(moonData)};
 const moonBuffer=new ArrayBuffer(40);new Uint8Array(moonBuffer).set(new TextEncoder().encode('moonlight\0'),1);
 EffectEditor.updateCatalogue({memory:{buffer:moonBuffer},RoomPreview_KindName:()=>1,RoomPreview_ReachSupported:()=>0,
 RoomPreview_CatalogueCount:()=>1,RoomPreview_CatalogueValue:(i,f)=>[0xb1000002,1,112,62,768,194,0,0,1,1,1][f]});
 EffectEditor.openModal('source:01:01:0:moonlight:b1000002');$('#effectDefinitionCreate').onclick();`);
assert.match(mr('EffectEditor.text()'),/\[field:01:01:0:moon-field:b1000002\]/);
assert.equal(mr('EffectEditor.mapEmitters().length'),1);
assert.equal(mr('EffectEditor.mapEmitters()[0].x'),112);
assert.equal(mr('EffectEditor.mapEmitters()[0].y'),62);
mr(`EffectEditor.editEmitter(EffectEditor.selected(),{x:130,y:80,width:24,height:24});`);
assert.match(mr('EffectEditor.text()'),/^anchor=130 80$/m);
assert.equal(mr('EffectEditor.mapEmitters()[0].x'),130);
mr(`$('#effectInspectorClose').onclick()`);assert.doesNotMatch(mr('EffectEditor.text()'),/\[field:/);
mr(`EffectEditor.openModal('source:01:01:0:moonlight:b1000002');$('#effectDefinitionCreate').onclick();
 EffectEditor.editEmitter(EffectEditor.selected(),{'low-1':'-1 .5 .8','ray-color':'.1 .2 .3','witness-count':0});
 $('#effectInspectorApply').onclick();`);
assert.equal(mr('undoStack.length'),1);
assert.match(mr('EffectEditor.text()'),/^witness-2=/m,'fixed optional witness slots must survive disabling validation');
const moonSaved=mr('EffectEditor.text()');mr('undo()');assert.doesNotMatch(mr('EffectEditor.text()'),/\[field:/);mr('redo()');assert.equal(mr('EffectEditor.text()'),moonSaved);
mr(`view={x:0,y:0,scale:1};brush='effects';$('#effectGuides').checked=true;EffectEditor.selectEmitter('field:01:01:0:moon-field:b1000002');
 EmitterMapTools.begin({clientX:112,clientY:62});EmitterMapTools.move({clientX:132,clientY:82});EmitterMapTools.finish();`);
assert.match(mr('EffectEditor.text()'),/^anchor=132 82$/m);
mr('undo()');assert.equal(mr('EffectEditor.text()'),moonSaved);
mr(`EffectEditor.removeEffect('field:01:01:0:moon-field:b1000002')`);
assert.equal(mr('EffectEditor.mapEmitters()[0].enabled'),false);
mr(`undo();EffectEditor.selectEmitter('field:01:01:0:moon-field:b1000002');$('#effectReset').onclick();EffectEditor.placeEmitter('moon-field',96,48);`);
assert.match(mr('EffectEditor.text()'),/^anchor=96 48$/m);assert.match(mr('EffectEditor.text()'),/^dimensions=0 0 0 0$/m);
assert.match(mr('EffectEditor.text()'),/^witness-count=0$/m);
console.log('Complete moon definition, BG2 anchor drag, apply/cancel/undo, component vectors and generic placement passed');

/* Castle definitions retain source validation and all linked surface styles. */
const castleEditor=editor(fixture()),csr=castleEditor.run;
const castleData=fs.readFileSync(path.join(root,'assets/effects/castle-3-field.ini'),'utf8')
 .split('\n').filter(line=>line&&!/^[;#[]/.test(line)&&!line.startsWith('version=')&&!line.startsWith('enabled=')).join('\n')+'\n';
csr(`loadIniText('','castle.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 SharedRoomPreview.castleFieldDefinition=()=>${JSON.stringify(castleData)};
 const castleBuffer=new ArrayBuffer(40);new Uint8Array(castleBuffer).set(new TextEncoder().encode('castle-light\0'),1);
 EffectEditor.updateCatalogue({memory:{buffer:castleBuffer},RoomPreview_KindName:()=>1,RoomPreview_ReachSupported:()=>0,
 RoomPreview_CatalogueCount:()=>1,RoomPreview_CatalogueValue:(i,f)=>[0xca000001,1,512,480,768,80,0,0,1,1][f]});
 EffectEditor.openModal('source:01:01:0:castle-light:ca000001');$('#effectDefinitionCreate').onclick();`);
assert.match(csr('EffectEditor.text()'),/\[field:01:01:0:castle-field:ca000001\]/);
csr(`EffectEditor.editEmitter(EffectEditor.selected(),{'upper-color':'.6 .2 .3','dust-counts':'12 24'});
 $('#effectInspectorClose').onclick()`);
assert.doesNotMatch(csr('EffectEditor.text()'),/\[field:/);
csr(`EffectEditor.openModal('source:01:01:0:castle-light:ca000001');$('#effectDefinitionCreate').onclick();
 EffectEditor.editEmitter(EffectEditor.selected(),{'upper-color':'.6 .2 .3','source-count':10});$('#effectInspectorApply').onclick();`);
assert.equal(csr('undoStack.length'),1);const castleSaved=csr('EffectEditor.text()');
assert.match(castleSaved,/^source-11=/m);
csr('undo()');assert.doesNotMatch(csr('EffectEditor.text()'),/\[field:/);csr('redo()');assert.equal(csr('EffectEditor.text()'),castleSaved);
csr(`EffectEditor.openModal('source:01:01:0:castle-light:ca000001');$('#effectDefinitionCreate').onclick()`);
assert.match(csr('EffectEditor.text()'),/^upper-color=.6 .2 .3$/m,'reopening keeps edits');
csr(`$('#effectInspectorClose').onclick();EffectEditor.selectEmitter('field:01:01:0:castle-field:ca000001');$('#effectReset').onclick();EffectEditor.placeEmitter('castle-field',96,160)`);
assert.match(csr('EffectEditor.text()'),/^source-count=1$/m);assert.match(csr('EffectEditor.text()'),/^source-1=0 96 160 68 76 104 162/m);
assert.match(csr('EffectEditor.text()'),/^dimensions=0 0 0 0$/m);
console.log('Complete castle definition, surface placement, source validation, apply/cancel/undo and reopening passed');

/* Marsh definitions retain source validation and all linked surface styles. */
const marshEditor=editor(fixture()),msr=marshEditor.run;
const marshData=fs.readFileSync(path.join(root,'assets/effects/marsh-field.ini'),'utf8')
 .split('\n').filter(line=>line&&!/^[;#[]/.test(line)&&!line.startsWith('version=')&&!line.startsWith('enabled=')).join('\n')+'\n';
msr(`loadIniText('','marsh.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 SharedRoomPreview.marshFieldDefinition=()=>${JSON.stringify(marshData)};
 const marshBuffer=new ArrayBuffer(40);new Uint8Array(marshBuffer).set(new TextEncoder().encode('blood-water\0'),1);
 EffectEditor.updateCatalogue({memory:{buffer:marshBuffer},RoomPreview_KindName:()=>1,RoomPreview_ReachSupported:()=>0,
 RoomPreview_CatalogueCount:()=>1,RoomPreview_CatalogueValue:(i,f)=>[0xb1000000,1,512,480,768,80,0,0,1,1][f]});
 EffectEditor.openModal('source:01:01:0:blood-water:b1000000');$('#effectDefinitionCreate').onclick();`);
assert.match(msr('EffectEditor.text()'),/\[field:01:01:0:marsh-field:b1000000\]/);
msr(`EffectEditor.editEmitter(EffectEditor.selected(),{'span-1':'176 800','insect-count':'2','water-color':'.6 .2 .3'});
 $('#effectInspectorClose').onclick()`);
assert.doesNotMatch(msr('EffectEditor.text()'),/\[field:/);
msr(`EffectEditor.openModal('source:01:01:0:blood-water:b1000000');$('#effectDefinitionCreate').onclick();
 EffectEditor.editEmitter(EffectEditor.selected(),{'water-color':'.6 .2 .3','detail-witness-count':0});$('#effectInspectorApply').onclick();`);
assert.equal(msr('undoStack.length'),1);const marshSaved=msr('EffectEditor.text()');
assert.match(marshSaved,/^detail-witness-2=/m);
msr('undo()');assert.doesNotMatch(msr('EffectEditor.text()'),/\[field:/);msr('redo()');assert.equal(msr('EffectEditor.text()'),marshSaved);
msr(`EffectEditor.openModal('source:01:01:0:blood-water:b1000000');$('#effectDefinitionCreate').onclick()`);
assert.match(msr('EffectEditor.text()'),/^water-color=.6 .2 .3$/m,'reopening keeps edits');
msr(`$('#effectInspectorClose').onclick();EffectEditor.selectEmitter('field:01:01:0:marsh-field:b1000000');$('#effectReset').onclick();EffectEditor.placeEmitter('marsh-field',96,160)`);
assert.match(msr('EffectEditor.text()'),/^span-1=64 128$/m);assert.match(msr('EffectEditor.text()'),/^surface=160 168 191 6$/m);
assert.match(msr('EffectEditor.text()'),/^dimensions=0 0 0 0$/m);
console.log('Complete marsh definition, surface placement, source validation, apply/cancel/undo and reopening passed');

/* Atmosphere definitions expose all sources/regions, with transactional editing. */
const atmosphereEditor=editor(fixture()),atmosRun=atmosphereEditor.run;
const atmosphereData=fs.readFileSync(path.join(root,'assets/effects/cave-atmosphere-field.ini'),'utf8')
 .split('\n').filter(line=>line&&!/^[;#[]/.test(line)&&!line.startsWith('version=')&&!line.startsWith('enabled=')).join('\n')+'\n';
atmosRun(`loadIniText('','atmosphere.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 SharedRoomPreview.atmosphereFieldDefinition=()=>${JSON.stringify(atmosphereData)};
 const atmosphereBuffer=new ArrayBuffer(40);new Uint8Array(atmosphereBuffer).set(new TextEncoder().encode('cave-light\0'),1);
 EffectEditor.updateCatalogue({memory:{buffer:atmosphereBuffer},RoomPreview_KindName:()=>1,RoomPreview_ReachSupported:()=>0,
 RoomPreview_CatalogueCount:()=>1,RoomPreview_CatalogueValue:(i,f)=>[0xc2000200,1,0,0,768,544,0,0,1,1][f],
 RoomPreview_CatalogueGuideCount:()=>1,RoomPreview_CatalogueGuideValue:(i,g,f)=>[640,320,384,256][f]});
 EffectEditor.openModal('source:01:01:0:cave-light:c2000200');$('#effectDefinitionCreate').onclick();`);
assert.match(atmosRun('EffectEditor.text()'),/\[field:01:01:0:atmosphere-field:c2000200\]/);
assert.match(atmosRun('EffectEditor.text()'),/floor-area=880 1120 1760 1248/);
atmosRun(`EffectEditor.editEmitter(EffectEditor.selected(),{'ambient-1':'640 320 192 128 0 .8 .4 0'});$('#effectInspectorClose').onclick();`);
assert.equal(atmosRun('EffectEditor.text()'),'[effects]\nversion=1\n');
atmosRun(`EffectEditor.openModal('source:01:01:0:cave-light:c2000200');$('#effectDefinitionCreate').onclick();$('#effectInspectorApply').onclick();`);
assert.equal(atmosRun('undoStack.length'),1);
atmosRun(`EffectEditor.removeEffect('field:01:01:0:atmosphere-field:c2000200')`);
assert.equal(atmosRun('EffectEditor.mapEmitters().find(e=>e.kind==="cave-light").enabled'),false);
atmosRun(`undo();EffectEditor.selectEmitter('field:01:01:0:atmosphere-field:c2000200');$('#effectReset').onclick();EffectEditor.placeEmitter('atmosphere-field',640,320);`);
assert.match(atmosRun('EffectEditor.text()'),/counts=1 1 0 0 0/);assert.match(atmosRun('EffectEditor.text()'),/ambient-1=640 320 128 96 0 0.5 0.5 0/);
assert.match(atmosRun('EffectEditor.text()'),/components=5/);assert.match(atmosRun('EffectEditor.text()'),/area-1=512 224 768 416/);
console.log('Complete atmosphere extraction, modal apply/cancel/undo, source disable/reset and generic placement passed');

/* Native dimming is spatially selectable and extracts atomically into a box. */
const exposureEditor=editor(fixture()),exr=exposureEditor.run;
exr(`loadIniText('','exposure.ini');setLayer(0);room.map=2;room.bg[0].pagesWide=8;room.bg[0].pagesHigh=5;
 SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 const exposureBuffer=new ArrayBuffer(16384),exposureBytes=new Uint8Array(exposureBuffer);
 exposureBytes.set(new TextEncoder().encode('cave-light\\0'),1);
 exposureBytes.set(new TextEncoder().encode(${JSON.stringify(atmosphereData)}+'\\0'),64);
 const exposureApi={memory:{buffer:exposureBuffer},RoomPreview_KindName:()=>1,RoomPreview_ReachSupported:()=>0,
 RoomPreview_AtmosphereFieldText:()=>64,RoomPreview_CatalogueCount:()=>1,
 RoomPreview_CatalogueValue:(i,f)=>[0xc2000200,1,0,0,768,544,0,0,1,1][f]};
 EffectEditor.updateCatalogue(exposureApi);
 const nativeBox=EffectEditor.mapEmitters().find(e=>e.kind==='exposure');`);
assert.deepEqual(JSON.parse(exr('JSON.stringify([nativeBox.x,nativeBox.y,nativeBox.width,nativeBox.height,nativeBox.fade])')),[1424,960,1248,640,[320,448,0,0]]);
assert.equal(exr('EffectEditor.text()'),'[effects]\nversion=1\n');
exr(`EffectEditor.openModal(nativeBox.id);`);
assert.match(exr('EffectEditor.text()'),/^dimming=0$/m);assert.match(exr('EffectEditor.text()'),/^brightness=0.55$/m);
exr(`EffectEditor.editEmitter(nativeBox.id,{brightness:.3});$('#effectInspectorClose').onclick();`);
assert.equal(exr('EffectEditor.text()'),'[effects]\nversion=1\n');assert.equal(exr('undoStack.length'),0);
exr(`EffectEditor.openModal(nativeBox.id);$('#exposureBrightness').onchange({target:{value:'60'}});$('#effectInspectorApply').onclick();`);
assert.equal(exr('undoStack.length'),1);assert.match(exr('EffectEditor.text()'),/^brightness=0.6$/m);
assert.match(exr('EffectEditor.text()'),/floor-area=880 1120 1760 1248/);
exr('undo()');assert.equal(exr('EffectEditor.text()'),'[effects]\nversion=1\n');
assert.equal(exr("EffectEditor.mapEmitters().filter(e=>e.kind==='exposure').length"),1);
exr('redo()');assert.equal(exr("EffectEditor.mapEmitters().filter(e=>e.kind==='exposure').length"),1);
exr(`EffectEditor.paintExposureRect(2,3,9,14);$('#effectInspectorClose').onclick();`);
assert.equal(exr('undoStack.length'),1,'cancel drawing leaves no box');
exr(`EffectEditor.paintExposureRect(2,3,9,14);$('#effectInspectorApply').onclick();`);
assert.equal(exr('undoStack.length'),2);
assert.match(exr('EffectEditor.text()'),/width=128/);assert.match(exr('EffectEditor.text()'),/height=192/);
exr(`EffectEditor.editEmitter(EffectEditor.selected(),{'fade-top':8});EffectEditor.resetValues(EffectEditor.selected(),['fade-top']);`);
assert.equal(exr("EffectEditor.mapEmitters().find(e=>e.id===EffectEditor.selected()).fade[1]"),64);
console.log('Native dimming guides, light-box extraction, brightness, drawn areas, cancel/undo and fade reset passed');

/* The point-and-click workflow is independent of the effects brush and does
 * not require visiting a source in the preview before configuring it. */
const ui=editor(fixture()),ur=ui.run,uc=ui.elements.get('#map2d');
ur(`loadIniText('','modal.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
  $('#effectGuides').checked=true;$('#emitterPreset').value='soft-light';`);
const up=(x,y,extras={})=>({button:0,clientX:ur(`view.x+${x}*view.scale`),
  clientY:ur(`view.y+${y}*view.scale`),preventDefault(){},...extras});
const umove=(x,y)=>{for(const fn of ur('window.listeners.mousemove'))fn(up(x,y));};
const uup=()=>{for(const fn of ur('window.listeners.mouseup'))fn({});};
const uopen=(x,y)=>uc.listeners.contextmenu(up(x,y));
const uchange=(id,value)=>{const input=ui.elements.get('#'+id);input.value=value;input.onchange({target:input});};
const uempty=ur('EffectEditor.text()'),uscenery=ur('mergeDioramaIni()'),uhistory=ur('undoStack.length');
uopen(197,143);ur(`$('#tileActionAddEffect').onclick()`);
assert.equal(ui.elements.get('#effectInspector').open,true);
assert.match(ur('EffectEditor.text()'),/x=197\ny=143/);
uchange('emitterPreset','particle-area');uchange('emitterparticles','7');uchange('emitterwidth','2048');uchange('emitterheight','64');
assert.match(ur('EffectEditor.text()'),/particle-area:/);
assert.doesNotMatch(ur('EffectEditor.text()'),/soft-light:/);
assert.equal(ur('undoStack.length'),uhistory,'modal drafts must not add history entries');
ur(`$('#effectInspectorClose').onclick()`);
assert.equal(ur('EffectEditor.text()'),uempty);
assert.equal(ur('undoStack.length'),uhistory);
uopen(197,143);ur(`$('#tileActionAddEffect').onclick()`);
uchange('emitterparticles','7');uchange('emitterwidth','2048');uchange('emitterheight','64');
const uid=ur('EffectEditor.selected()');ur(`$('#effectInspectorApply').onclick()`);
const uadded=ur('EffectEditor.text()');
assert.equal(ur('undoStack.length'),uhistory+1);
assert.equal(ur('mergeDioramaIni()'),uscenery);
ur('undo()');assert.equal(ur('EffectEditor.text()'),uempty);
ur('redo()');assert.equal(ur('EffectEditor.text()'),uadded);
// Pick and drag a marker with the ordinary tile selection tool.
ur(`$('#bSelect').onclick()`);uc.listeners.mousedown(up(197,143));umove(220,160);
assert.equal(ur('EffectEditor.text()'),uadded);uup();
assert.match(ur('EffectEditor.text()'),/x=220\ny=160/);
const umoved=ur('EffectEditor.text()');
uc.listeners.mousedown(up(1244,192));umove(1308,208);uup();
assert.match(ur('EffectEditor.text()'),/x=252\ny=168\nwidth=2112\nheight=80/);
ur('undo()');assert.equal(ur('EffectEditor.text()'),umoved);
// Cancel, Escape and view changes all roll the draft back.
uopen(220,160);ur(`$('#tileActionEditEffect').onclick()`);uchange('effectIntensity','2');
ui.elements.get('#effectInspector').listeners.cancel({preventDefault(){}});
assert.equal(ur('EffectEditor.text()'),umoved);
uopen(220,160);ur(`$('#tileActionEditEffect').onclick()`);uchange('effectIntensity','3');
ur('setLayer(1)');assert.equal(ur('EffectEditor.text()'),umoved);ur('setLayer(0)');
// Apply and preview centres on the marker and uses the shared renderer.
uopen(220,160);ur(`$('#tileActionEditEffect').onclick()`);uchange('effectIntensity','1.5');
ur(`$('#effectInspectorPreview').onclick()`);
assert.equal(ur('mode'),'shared');assert.equal(ur('nativeCamera.x'),92);
assert.equal(ur('nativeCamera.y'),31,'preview clamps to the native room bounds');
assert.equal(ui.elements.get('#effectInspector').open,false);
ur(`setMode('2d')`);uopen(220,160);ur(`$('#tileActionDeleteEffect').onclick()`);
assert.doesNotMatch(ur('EffectEditor.text()'),/emitter:/);ur('undo()');
assert.equal(ur('EffectEditor.selected()'),uid);
// Overlapping emitters remain individually selectable in the menu.
ur(`EffectEditor.placeEmitter('motes',220,160)`);const uother=ur('EffectEditor.selected()');uopen(220,160);
assert.equal(ui.elements.get('#tileEffectChoiceRow').hidden,false);
assert.equal(ui.elements.get('#tileEffectChoice').children.length,2);
uchange('tileEffectChoice',uid);ur(`$('#tileActionDeleteEffect').onclick()`);
assert.equal(ur('EffectEditor.mapEmitters().length'),1);assert.equal(ur('EffectEditor.mapEmitters()[0].id'),uother);
// Default members are loaded for the whole map, including offscreen members;
// a layer's scroll ratio is inverted for map edits, never written into the recipe.
ur(`let catalogueCalls=0;
  const catBuffer=new ArrayBuffer(80),catBytes=new Uint8Array(catBuffer);
  catBytes.set(new TextEncoder().encode('forest-forward\0'),1);
  catBytes.set(new TextEncoder().encode('cave-drips\0'),24);
  const catalogue={memory:{buffer:catBuffer},RoomPreview_CatalogueCount:()=>{catalogueCalls++;return 2;},
    RoomPreview_KindName:k=>k===1?1:24,RoomPreview_ReachSupported:()=>0,
    RoomPreview_CatalogueValue:(i,f)=>[1,i+1,0,0,32,120,0,1,2,1][f],
    RoomPreview_CatalogueMemberValue:(i,m,f)=>[1,i?100:400,100,32,120,1][f]};
  EffectEditor.updateCatalogue(catalogue);EffectEditor.updateCatalogue(catalogue);
  EffectEditor.selectEmitter('member:01:01:0:forest-forward:00000001');`);
assert.equal(ur('catalogueCalls'),3,'one count per loop and one termination check, then cached');
assert.equal(ur('EffectEditor.mapEmitters().filter(e=>e.native).length'),2,'only spatial members have markers; family controls stay in the inspector');
uopen(800,100);ur(`$('#tileActionEditEffect').onclick()`);
assert.equal(ui.elements.get('#effectFamilyOpen').hidden,false);
uchange('nativeAngle','12');ur(`$('#effectFamilyOpen').onclick()`);
assert.equal(ur('EffectEditor.selected()'),'source:01:01:0:forest-forward:00000001');
assert.match(ur('EffectEditor.text()'),/angle=12/);
ur(`$('#effectInspectorClose').onclick();$('#bSelect').onclick()`);
uc.listeners.mousedown(up(800,100));umove(820,110);uup();
assert.match(ur('EffectEditor.text()'),/offset-x=10\noffset-y=10/);
// Drips can resize in length only; unsupported width and X must stay put.
ur(`EffectEditor.selectEmitter('member:01:01:0:cave-drips:00000001')`);
uc.listeners.mousedown(up(200,220));umove(250,250);uup();
assert.match(ur('EffectEditor.text()'),/offset-x=0\noffset-y=0\nlength-scale=1.25/);
uopen(200,100);ur(`$('#tileActionDeleteEffect').onclick()`);
assert.match(ur('EffectEditor.text()'),/enabled=0/);
assert.equal(ur('EffectEditor.mapEmitters().find(e=>e.kind==="cave-drips"&&!e.family).enabled'),false);
uopen(200,100);ur(`$('#tileActionEditEffect').onclick();$('#effectReset').onclick();$('#effectInspectorApply').onclick()`);
assert.doesNotMatch(ur('EffectEditor.text()'),/member:01:01:0:cave-drips/);
assert.equal(ur('mergeDioramaIni()'),uscenery);
// Preview here works on empty map and does not create an effect.
const ubeforePreview=ur('EffectEditor.text()');uopen(300,190);ur(`$('#tileActionPreview').onclick()`);
assert.equal(ur('mode'),'shared');assert.equal(ur('nativeCamera.x'),172);
assert.equal(ur('EffectEditor.text()'),ubeforePreview);
console.log('Effect map workflow: context add/edit/delete/preview, modal apply/cancel/undo, ordinary drag/resize, overlapping markers and whole-room defaults passed');


/* Emitter handles edit only on release. Animation parameters and pattern seeds
 * remain attached to a stable source across move/resize/duplicate/undo. */
const emitter=editor(fixture()),er=emitter.run,ec=emitter.elements.get('#map2d');
er(`loadIniText('','emitters.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
  $('#emitterPreset').value='motes';$('#emitterMapPlace').onclick();`);
const ep=(x,y,extras={})=>({button:0,clientX:er(`view.x+${x}*view.scale`),
  clientY:er(`view.y+${y}*view.scale`),...extras});
const emove=ev=>{for(const fn of er('window.listeners.mousemove'))fn(ev);};
const eup=()=>{for(const fn of er('window.listeners.mouseup'))fn({});};
ec.listeners.mousedown(ep(109,118,{altKey:true}));eup();
assert.match(er('EffectEditor.text()'),/x=112\ny=112\nwidth=96\nheight=64/);
const emitterId=er('EffectEditor.selected()');
for(const [id,value] of [['emitterSizeMin','1'],['emitterSizeMax','2'],['emitterTravelX','80'],
  ['emitterTravelY','-96'],['emitterWander','5'],['emitterSpread','.5'],['emitterSeed','42']]) {
  er(`$('#${id}').value='${value}';$('#${id}').onchange({target:$('#${id}')});`);
}
er(`$('#emitterColorEndEnabled').checked=true;$('#emitterColorEndEnabled').onchange({target:$('#emitterColorEndEnabled')});
  $('#emitterColorEnd').value='#91bedf';$('#emitterColorEnd').onchange({target:$('#emitterColorEnd')});`);
assert.match(er('EffectEditor.text()'),/size-min=1\nsize-max=2\ntravel-x=80\ntravel-y=-96\nwander=5\nspread=.5\nseed=42\ncolor-end=91bedf/);
assert.equal(er('EffectEditor.selected()'),emitterId);
er(`$('#emitterMapEdit').onclick();`);
const beforeMove=er('EffectEditor.text()'),emitterScenery=er('mergeDioramaIni()');
let emitterHistory=er('undoStack.length');
ec.listeners.mousedown(ep(112,112,{altKey:true}));emove(ep(175,159,{altKey:true}));
assert.equal(er('EffectEditor.text()'),beforeMove,'drag draft must not change the document');
assert.equal(er('undoStack.length'),emitterHistory);
eup();
const movedEmitter=er('EffectEditor.text()');
assert.match(movedEmitter,/x=176\ny=160/);
assert.equal(er('undoStack.length'),emitterHistory+1);
assert.equal(er('EffectEditor.selected()'),emitterId);
assert.equal(er('mergeDioramaIni()'),emitterScenery);
er('undo()');assert.equal(er('EffectEditor.text()'),beforeMove);
er('redo()');assert.equal(er('EffectEditor.text()'),movedEmitter);
emitterHistory=er('undoStack.length');
ec.listeners.mousedown(ep(224,192));emove(ep(272,240));eup();
const resizedEmitter=er('EffectEditor.text()');
assert.match(resizedEmitter,/x=200\ny=184\nwidth=144\nheight=112/);
assert.match(resizedEmitter,/size-min=1\nsize-max=2/,'resizing area must not scale particles');
assert.equal(er('undoStack.length'),emitterHistory+1);
ec.listeners.mousedown(ep(200,184));eup();
assert.equal(er('undoStack.length'),emitterHistory+1,'picking is not an edit');
ec.listeners.mousedown(ep(200,184));emove(ep(300,280));er('deselect()');eup();
assert.equal(er('EffectEditor.text()'),resizedEmitter);
assert.equal(er('brush'),'select');
er(`$('#emitterMapEdit').onclick();`);
ec.listeners.mousedown(ep(200,184));emove(ep(300,280));
for(const fn of er('window.listeners.blur'))fn({});eup();
assert.equal(er('EffectEditor.text()'),resizedEmitter,'window blur cancels the draft');
ec.listeners.mousedown(ep(200,184));emove(ep(300,280));
er(`$('#terrain').value='1';$('#terrain').onchange();`);eup();
assert.equal(er('EffectEditor.text()'),resizedEmitter,'room/terrain change cancels the draft');
er(`$('#terrain').value='0';$('#terrain').onchange();
  SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{throw Error('test budget rejection');};`);
ec.listeners.mousedown(ep(200,184));emove(ep(300,280));eup();
assert.equal(er('EffectEditor.text()'),resizedEmitter);
assert.match(emitter.elements.get('#effectStatus').textContent,/budget rejection/);
er('SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};');
er(`$('#emitterSeedShuffle').onclick();`);
assert.equal(er('EffectEditor.selected()'),emitterId);
const shuffledEmitter=er('EffectEditor.text()');
assert.notEqual(shuffledEmitter,resizedEmitter);
er('undo()');assert.equal(er('EffectEditor.text()'),resizedEmitter);
er(`$('#emitterDuplicate').onclick();`);
assert.notEqual(er('EffectEditor.selected()'),emitterId);
assert.equal((er('EffectEditor.text()').match(/seed=42/g)||[]).length,2);
er('undo()');assert.equal(er('EffectEditor.text()'),resizedEmitter);
er(`$('#emitterAutoRise').onclick();`);assert.doesNotMatch(er('EffectEditor.text()'),/travel-y=/);
er('undo()');assert.equal(er('EffectEditor.text()'),resizedEmitter);
const emitterMenuEvent={...ep(200,184),preventDefault(){this.prevented=true;}};
ec.listeners.contextmenu(emitterMenuEvent);
assert.equal(emitterMenuEvent.prevented,true);
assert.equal(er('tileMenu.hidden'),false,'effect tools also expose the context menu');
assert.equal(emitter.elements.get('#tileActionEditEffect').hidden,false);
console.log('Emitter controls and handles: atomic moves/resizes, stable IDs, parameters, snapping, cancel, terrain isolation and undo passed');

/* BG2 coordinates have their own markers; changing foreground camera or map
 * tabs must not reinterpret the stored anchor. One drag remains one edit. */
{
const anchored=editor(fixture()),ar=anchored.run,ac=anchored.elements.get('#map2d');
ar(`loadIniText('','anchors.ini');setLayer(1);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
  $('#effectGuides').checked=true;$('#emitterPreset').value='light-fan';`);
const ap=(x,y)=>({button:0,clientX:ar(`view.x+${x}*view.scale`),
  clientY:ar(`view.y+${y}*view.scale`),preventDefault(){}});
ac.listeners.contextmenu(ap(112,62));ar(`$('#tileActionAddEffect').onclick()`);
assert.equal(anchored.elements.get('#effectInspector').open,true);
assert.match(ar('EffectEditor.text()'),/x=112\ny=62\nwidth=96\nheight=64\nanchor=bg2-point\nplacement=background/);
ar(`$('#effectInspectorApply').onclick()`);
const aid=ar('EffectEditor.selected()'),anchorIni=ar('EffectEditor.text()');
assert.equal(ar('EffectEditor.mapEmitters().length'),1);
ar('setLayer(0)');assert.equal(ar('EffectEditor.mapEmitters().length'),0);
ar('setLayer(1)');assert.equal(ar('EffectEditor.mapEmitters()[0].x'),112);
ac.listeners.mousedown(ap(112,62));
for(const fn of ar('window.listeners.mousemove'))fn(ap(128,70));
for(const fn of ar('window.listeners.mouseup'))fn({});
assert.match(ar('EffectEditor.text()'),/x=128\ny=70/);
ar('undo()');assert.equal(ar('EffectEditor.text()'),anchorIni);
ar(`EffectEditor.openModal(${JSON.stringify(aid)});$('#emitterLocate').onclick()`);
assert.equal(ar('bgIndex'),1);
assert.equal(ar('EffectEditor.selected()'),aid);
assert.equal(ar('view.x+112*view.scale'),480);
assert.equal(ar('view.y+62*view.scale'),320);
const oldCamera=ar('JSON.stringify(nativeCamera)');
ar(`EffectEditor.openModal(${JSON.stringify(aid)});$('#effectInspectorPreview').onclick()`);
assert.equal(ar('JSON.stringify(nativeCamera)'),oldCamera,'BG2 preview does not guess a foreground camera');
assert.equal(ar('mode'),'shared');
ar(`setMode('2d');setLayer(1);EffectEditor.placeEmitter('water-surface',128,192)`);
assert.match(ar('EffectEditor.text()'),/anchor=bg2-raster/);
const withWater=ar('EffectEditor.text()');ar(`EffectEditor.restore(${JSON.stringify(withWater)})`);
assert.equal(ar('EffectEditor.mapEmitters().length'),2);
const waterId=ar('EffectEditor.selected()');
ar(`EffectEditor.openModal(${JSON.stringify(waterId)})`);
const anchorControl=anchored.elements.get('#emitterAnchor');anchorControl.value='bg1';anchorControl.onchange({target:anchorControl});
assert.equal(ar('EffectEditor.mapEmitters().length'),1);
ar(`$('#effectInspectorClose').onclick()`);assert.equal(ar('EffectEditor.text()'),withWater);
ar(`EffectEditor.openModal(${JSON.stringify(waterId)})`);
const waterPlacement=anchored.elements.get('#emitterPlacement');
waterPlacement.value='background-high';waterPlacement.onchange({target:waterPlacement});
ar(`$('#effectInspectorApply').onclick()`);
const highWater=ar('EffectEditor.text()');assert.match(highWater,/placement=background-high/);
ar(`EffectEditor.restore(${JSON.stringify(highWater)});EffectEditor.openModal(${JSON.stringify(waterId)})`);
assert.equal(waterPlacement.value,'background-high','water depth survives export and reload');
ar(`$('#effectInspectorClose').onclick()`);
console.log('BG2 anchors: placement, layer markers, drag/undo, map location, transactional edits, water raster and camera-preserving preview passed');
}

/* One large field replaces repeated emitter placement. Receiver edits are one
 * atomic history item, independently address scenery, player and enemies, and
 * restore inherited behavior when the override is cleared. */
const region=editor(fixture()),rr=region.run,rc=region.elements.get('#map2d');
rr(`loadIniText('','regions.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
  $('#particleAreaDraw').onclick();`);
const rp=(x,y)=>({button:0,clientX:rr(`view.x+(${x}*16+2)*view.scale`),
  clientY:rr(`view.y+(${y}*16+2)*view.scale`)});
rc.listeners.mousedown(rp(0,0));
for(const fn of rr('window.listeners.mousemove'))fn(rp(127,79));
assert.equal(rr('undoStack.length'),0);
for(const fn of rr('window.listeners.mouseup'))fn({});
const regionText=rr('EffectEditor.text()'),regionScenery=rr('mergeDioramaIni()');
assert.equal((regionText.match(/\[emitter:/g)||[]).length,1);
assert.match(regionText,/particle-area:/);assert.match(regionText,/width=2048\nheight=1280/);
assert.equal(rr('undoStack.length'),1);
rr('undo()');assert.doesNotMatch(rr('EffectEditor.text()'),/particle-area:/);
rr('redo()');assert.equal(rr('EffectEditor.text()'),regionText);
rr(`EffectEditor.placeEmitter('soft-light',128,112);`);
let regionHistory=rr('undoStack.length');
rr(`$('#effectLightTargets').checked=true;$('#effectLightPlayer').checked=true;
  $('#effectLightEnemies').checked=false;$('#effectLightTargets').onchange();`);
const receiverText=rr('EffectEditor.text()');
assert.match(receiverText,/light-scenery=1\nlight-player=1\nlight-enemies=0/);
assert.equal(rr('undoStack.length'),regionHistory+1);
rr(`$('#effectLightTargets').checked=false;$('#effectLightTargets').onchange();`);
assert.doesNotMatch(rr('EffectEditor.text()'),/light-player=/);
rr('undo()');assert.equal(rr('EffectEditor.text()'),receiverText);
rr(`SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{throw Error('invalid receiver');};
  $('#effectLightEnemies').checked=true;$('#effectLightEnemies').onchange();`);
assert.equal(rr('EffectEditor.text()'),receiverText);
assert.equal(rr('mergeDioramaIni()'),regionScenery);
rr(`SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};$('#contourDraw').onclick();`);
rc.listeners.mousedown(rp(2,3));
for(const fn of rr('window.listeners.mousemove'))fn(rp(4,2));
for(const fn of rr('window.listeners.mousemove'))fn(rp(6,3));
regionHistory=rr('undoStack.length');
for(const fn of rr('window.listeners.mouseup'))fn({});
assert.equal(rr('undoStack.length'),regionHistory+1);
assert.match(rr('EffectEditor.text()'),/wet-contour:/);
assert.match(rr('EffectEditor.text()'),/points=-32,8 0,-8 32,8/);
rr('undo()');assert.equal(rr('EffectEditor.text()'),receiverText);
console.log('Large particle regions, independent receiver masks and wet contours: atomic edits, one-step undo and unchanged scenery passed');

/* Shift-click selects an inclusive range; Shift-drag keeps the existing pan
 * gesture. Repeated endpoints keep the same anchor and never author pixels. */
const range=editor(fixture());
range.run(`loadIniText('','range.ini');setLayer(0);$('#bSelect').onclick();`);
const rangeCanvas=range.elements.get('#map2d');
const rangePoint=(x,y,options={})=>({
  clientX:range.run(`view.x+(${x}*16+2)*view.scale`),
  clientY:range.run(`view.y+(${y}*16+2)*view.scale`),button:0,...options});
const rangeUp=()=>{for(const fn of range.run('window.listeners.mouseup'))fn({});};
const rangeMove=ev=>{for(const fn of range.run('window.listeners.mousemove'))fn(ev);};
const rangeClick=(x,y,options)=>{rangeCanvas.listeners.mousedown(rangePoint(x,y,options));rangeUp();};
const rangeIni=range.run('mergeDioramaIni()');
rangeClick(2,3);rangeClick(5,6,{shiftKey:true});
assert.equal(range.run('selectedCells.size'),16);
assert.equal(range.run('JSON.stringify(selectionRect)'),JSON.stringify({x0:2,y0:3,x1:6,y1:7}));
assert.equal(range.run('JSON.stringify(selectionAnchor)'), '[2,3]');
rangeClick(0,1,{shiftKey:true});
assert.equal(range.run('selectedCells.size'),9); /* reverse horizontal and vertical */
rangeClick(6,3,{shiftKey:true});assert.equal(range.run('selectedCells.size'),5);
rangeClick(2,7,{shiftKey:true});assert.equal(range.run('selectedCells.size'),5);
assert.equal(range.run('mergeDioramaIni()'),rangeIni);
assert.equal(range.run('configDirty'),false);
assert.equal(range.run('undoStack.length'),0);
range.run('deselect()');
assert.equal(range.run('selectionAnchor'),null);
const jitter=rangePoint(4,4,{shiftKey:true});
rangeCanvas.listeners.mousedown(jitter);
rangeMove({...jitter,clientX:jitter.clientX+2,clientY:jitter.clientY+1});rangeUp();
assert.equal(range.run('selectedCells.size'),1); /* first Shift-click seeds its own anchor */
rangeClick(6,5,{shiftKey:true});assert.equal(range.run('selectedCells.size'),6);
const panStart=rangePoint(8,6,{shiftKey:true});
const oldView=range.run('({...view})'),oldSelection=range.run('JSON.stringify(selectionRect)');
rangeCanvas.listeners.mousedown(panStart);
rangeMove({...panStart,clientX:panStart.clientX+8,clientY:panStart.clientY+6});rangeUp();
assert.equal(range.run('view.x'),oldView.x+8);
assert.equal(range.run('view.y'),oldView.y+6);
assert.equal(range.run('JSON.stringify(selectionRect)'),oldSelection);
assert.equal(range.run('JSON.stringify(selectionAnchor)'), '[4,4]');
rangeClick(1,2,{ctrlKey:true});rangeClick(3,4,{shiftKey:true});
assert.equal(range.run('selectedCells.size'),9);
assert.equal(range.run('JSON.stringify(selectionAnchor)'), '[1,2]');
range.run(`$('#bSelectRect').onclick();`);rangeClick(10,8);rangeClick(11,9,{shiftKey:true});
assert.equal(range.run('selectedCells.size'),4);
range.run(`selectRectangle(0,0,1,0);copyTiles();stampTiles(-2,-1);deselect();fitView();`);
rangeClick(-2,-1);rangeClick(1,1,{shiftKey:true});
assert.equal(range.run('selectedCells.size'),4);
assert.equal(range.run('selectedStampKeys.size'),8); // two pasted cells plus six blank edge cells
assert.equal(range.run('copyTiles()'),true);
assert.equal(range.run('tileClipboard.w'),4);assert.equal(range.run('tileClipboard.h'),3);
// An unpainted edge endpoint has no native cell index. A stale drag here
// used to turn the next hover into a pan and break the pixel inspector.
range.run("$('#edgeCount').value='6';expandEdge('y0');openPixelInspector();");
rangeClick(2,-2);rangeClick(4,-6,{shiftKey:true});
assert.equal(range.run('pixelStamp'),'4,-6');
assert.equal(range.run('pixelCell'),null);
assert.equal(range.run('drag'),null);
const afterClickView=range.run('JSON.stringify(view)');
rangeMove(rangePoint(6,-4,{buttons:0}));
assert.equal(range.run('JSON.stringify(view)'),afterClickView);
assert.equal(range.elements.get('#pixelRange').hidden,false);
assert.match(range.elements.get('#pixelRangeCount').textContent,/15 selected tiles/);
const beforeRangeFill=range.run('roomSectionIni(room)');
assert.equal(range.elements.get('#pixelRangeFill').onclick(),true);
assert.match(range.elements.get('#pixelUsage').textContent,/15 \/ 256/);
assert.equal(range.run("tileSelectionPositions().every(p=>stampBucket(room,0).cells[p.join(',')].black==='F'.repeat(64))"),true);
assert.equal(range.elements.get('#pixelTransparent').disabled,true);
range.run('undo()');
assert.equal(range.run('roomSectionIni(room)'),beforeRangeFill);
assert.match(range.elements.get('#pixelUsage').textContent,/0 \/ 256/);
rangeClick(4,-6);
assert.equal(range.elements.get('#pixelRange').hidden,true);
range.elements.get('#pixelTransparent').onclick();
assert.equal(range.run('focusedMask()'),'F'.repeat(64));
range.elements.get('#pixelReset').onclick();
assert.equal(range.run('focusedMask()'),'0'.repeat(64));
// A left edge can alias a valid cell at the other end of the previous row.
rangeClick(1,1);rangeClick(-1,1,{shiftKey:true});
assert.equal(range.run('pixelStamp'),'-1,1');
assert.equal(range.run('pixelCell'),null);
rangeCanvas.listeners.mousedown(panStart);
rangeMove({...panStart,buttons:0,clientX:panStart.clientX+20});
assert.equal(range.run('drag'),null);
rangeCanvas.listeners.mousedown(panStart);
rangeMove({...panStart,buttons:1,clientX:panStart.clientX+20});
assert.equal(range.run('drag.pan'),true);
for(const fn of range.run('window.listeners.blur'))fn({});
assert.equal(range.run('drag'),null);
range.run('setLayer(1)');rangeClick(3,3,{shiftKey:true});
assert.equal(range.run('selectedCells.size'),1);
assert.equal(range.run('JSON.stringify(selectionAnchor)'), '[3,3]');
range.run(`$('#room').value='1';$('#room').onchange();`);
assert.equal(range.run('selectionAnchor'),null);
range.run(`setLayer(0);selectRectangle(0,0,0,0);copyTiles();startStamp();`);
const beforeShiftStamp=range.run('mergeDioramaIni()');
rangeClick(2,1,{shiftKey:true});
assert.equal(range.run('selectedCells.size'),6);
assert.equal(range.run('mergeDioramaIni()'),beforeShiftStamp);
range.run(`deselect();$('#bCell').onclick();`);
rangeClick(1,1,{shiftKey:true});
assert.equal(range.run('mergeDioramaIni()'),beforeShiftStamp);
console.log('Shift-click ranges, stable anchors, pasted edges and Shift-drag panning passed');

/* Bulk fill preserves opaque art and existing masks, stays cell-local even
 * with metatile scope selected, and commits originals + stamps as one undo. */
const fillData=fixture(),fillRoom=fillData.rooms[0];
const fillChars=Buffer.from(fillData.blobs[fillRoom.chars],'base64');
fillChars[0]=128; /* character zero has one opaque pixel per 8x8 quadrant */
fillData.blobs[fillRoom.chars]=fillChars.toString('base64');
const fillPalette=Buffer.from(fillData.blobs[fillRoom.palette],'base64');
fillPalette.writeUInt16LE(31,65*2);fillData.blobs[fillRoom.palette]=fillPalette.toString('base64');
fillRoom.video[0]=1;
const fill=editor(fillData);
fill.run(`loadIniText('','fill-selection.ini');setLayer(0);
  pixelBucket(room,0).byId[0]=pixelMaskSet(ZERO_PIXEL_MASK,1,1,true);
  pixelBucket(room,0).byCell[1]=pixelMaskSet(ZERO_PIXEL_MASK,0,0,true);
  selectRectangle(0,0,0,0);copyTiles();stampTiles(-1,0);
  const pastedFill=stampBucket(room,0).cells['-1,0'];
  stampBucket(room,0).cells['-1,0']={...pastedFill,
    words:[pastedFill.words[0]|0xc000,...pastedFill.words.slice(1)]};
  selectRectangle(-1,0,1,0);$('#pixelScope').value='id';
  const nativeBeforeFill=nativeFrameCanvas().getContext('2d').image.data.slice();`);
const beforeFill=fill.run('mergeDioramaIni()'),beforeFillUndo=fill.run('undoStack.length');
fill.elements.get('#pixelSelectionBlackQuick').onclick();
assert.equal(fill.run('undoStack.length'),beforeFillUndo+1);
assert.equal(fill.run('selectedCells.size'),2);assert.equal(fill.run('selectedStampKeys.size'),1);
assert.equal(fill.run('pixelIsBlack(pixelMaskAt(room,0,L,0),0,0)'),false); /* opaque red */
assert.equal(fill.run('pixelIsBlack(pixelMaskAt(room,0,L,0),1,0)'),true);
assert.equal(fill.run('pixelIsBlack(pixelMaskAt(room,0,L,1),0,0)'),true); /* prior black retained */
assert.equal(fill.run('pixelIsBlack(pixelMaskAt(room,0,L,1),8,0)'),false);
assert.equal(fill.run('pixelIsBlack(pixelMaskAt(room,0,L,2),2,2)'),false); /* unselected */
assert.equal(fill.run('pixelIsBlack(pixelMaskAt(room,0,L,2),1,1)'),true); /* inherited unchanged */
assert.equal(fill.run("pixelIsBlack(stampBucket(room,0).cells['-1,0'].black,7,7)"),false);
assert.equal(fill.run("pixelIsBlack(stampBucket(room,0).cells['-1,0'].black,0,0)"),true);
assert.deepEqual(Buffer.from(fill.run("nativeFrameCanvas().getContext('2d').image.data")),
  Buffer.from(fill.run('nativeBeforeFill')));
const afterFill=fill.run('mergeDioramaIni()');
fill.run('undo()');assert.equal(fill.run('mergeDioramaIni()'),beforeFill);
fill.run('redo()');assert.equal(fill.run('mergeDioramaIni()'),afterFill);
assert.equal(fill.run('fillSelectedTransparency()'),false); /* repeat is a no-op */
assert.equal(fill.run('undoStack.length'),beforeFillUndo+1);
fill.run(`deselect();loadIniText(${JSON.stringify(afterFill)},'filled.ini');setLayer(0);`);
assert.equal(fill.run('mergeDioramaIni()'),afterFill);
assert.equal(fill.elements.get('#pixelSelectionBlack').disabled,true);
fill.run(`loadIniText('','limit.ini');setLayer(0);selectRectangle(0,0,31,8);configDirty=false;`);
const beforeFillLimit=fill.run('mergeDioramaIni()'),beforeFillLimitUndo=fill.run('undoStack.length');
assert.equal(fill.elements.get('#pixelRangeFill').onclick(),false);
assert.match(fill.elements.get('#tileActionStatus').textContent,/uses 0 .*288.*limit is 256/);
assert.equal(fill.run('mergeDioramaIni()'),beforeFillLimit);
assert.equal(fill.run('undoStack.length'),beforeFillLimitUndo);
assert.equal(fill.run('configDirty'),false);
assert.match(fill.elements.get('#selectionPixelInfo').textContent,/limit is 256.*No pixels were changed/);
fill.run(`for(let row=0;row<8;row++)L.chars[row*2]=255;selectRectangle(0,0,0,0);`);
assert.equal(fill.run('fillSelectedTransparency()'),false); /* fully opaque tile */
assert.equal(fill.run('undoStack.length'),beforeFillLimitUndo);
console.log('Selection transparency fill, untouched art, mixed stamps, undo and atomic limits passed');

/* Rectangle gestures, frozen overlap copies, edge coordinates and persistent
 * masks exercise the same entry points as the authoring controls. */
run(`loadIniText('','stamp.ini');setLayer(0);actor.show=false;
  $('#pixelScope').value='cell';selectCell(0,0);
  beginOp('source pixels');editPixel(3,5);commitOp();
  brush='cell';beginOp('source band');paintCell(0,0,0);commitOp();deselect();
  $('#bSelectRect').onclick();`);
const mapCanvas=elements.get('#map2d');
const mapPoint=(x,y)=>({clientX:run(`view.x+(${x}*16+2)*view.scale`),
  clientY:run(`view.y+(${y}*16+2)*view.scale`),button:0});
mapCanvas.listeners.mousedown(mapPoint(0,0));
for(const fn of run("window.listeners.mousemove"))fn(mapPoint(1,1));
for(const fn of run("window.listeners.mouseup"))fn({});
assert.equal(run('selectedCells.size'),4);
const beforeCopy=run('mergeDioramaIni()');
assert.equal(run('copyTiles()'),true);
assert.equal(run('mergeDioramaIni()'),beforeCopy);
assert.equal(run('tileClipboard.w'),2);
assert.equal(run('tileClipboard.h'),2);
assert.equal(run('tileClipboard.cells[0].bands[0]'),0);
assert.equal(run('pixelIsBlack(tileClipboard.cells[0].black,3,5)'),true);
assert.equal(run('stampTiles(1,0)'),true); /* overlaps original source */
assert.equal(run('stampTiles(3,0)'),true); /* still uses the frozen clipboard */
assert.equal(run('stampBucket(room,0).cells["3,0"].bands[0]'),0);
assert.equal(run('pixelIsBlack(stampBucket(room,0).cells["3,0"].black,3,5)'),true);
assert.equal(run('stampBucket(room,0).cells["4,0"].black'), '0'.repeat(64));
assert.equal(run('stampTiles(-2,-1)'),true);
assert.equal(run('mapBounds(room,0,L).x0'),-2);
assert.equal(run('mapBounds(room,0,L).y0'),-1);
const scenerySaved=run('mergeDioramaIni()');
assert.match(scenerySaved,/bg1-map:eu = bounds:-2,-1,32,16/);
assert.match(scenerySaved,/bg1-stamp:eu = cell:-2,-1 metatile:00 words:/);
assert.match(scenerySaved,/bg1-pixels:eu = cell:-2,-1 black:[0-9A-F]{64}/);
const rawWords=Buffer.from(run('L.words.buffer'));
run('undo()');assert.equal(run('stampBucket(room,0).cells["-2,-1"]'),undefined);
run('redo()');assert.equal(run('mergeDioramaIni()'),scenerySaved);
run(`loadIniText(${JSON.stringify(scenerySaved)},'stamp.ini');setLayer(0);`);
assert.equal(run('mergeDioramaIni()'),scenerySaved);
assert.deepEqual(Buffer.from(run('L.words.buffer')),rawWords);
assert.equal(run('pixelIsBlack(stampBucket(room,0).cells["-2,-1"].black,3,5)'),true);
assert.equal(run('gameLayerSurfaces(room,0).L.originX'),-32);
assert.equal(run('gameLayerSurfaces(room,0).L.originY'),-16);
run('draw2d();startStamp();stampHover=[-2,-1];draw2d();deselect();');
run(`const mapBand=stampBucket(room,0).cells['-2,-1'].words[0]&0x2000?'high':'low';
  const expandedPixels=gameLayerSurfaces(room,0)[mapBand].getContext('2d').image.data;`);
assert.equal(run('expandedPixels[(5*544+3)*4+3]'),255);
assert.equal(run('expandedPixels[(5*544+4)*4+3]'),0);
/* Editing a pasted cell must leave its clipboard/source mask independent. */
run(`selectCell(-2,-1);beginOp('stamp pixel');editPixel(4,5);commitOp();`);
assert.equal(run('pixelIsBlack(stampBucket(room,0).cells["-2,-1"].black,4,5)'),true);
assert.equal(run('pixelIsBlack(tileClipboard.cells[0].black,4,5)'),false);
run('undo()');assert.equal(run('mergeDioramaIni()'),scenerySaved);
run(`$('#edgeCount').value='4';expandEdge('x1');`);
assert.equal(run('mapBounds(room,0,L).x1'),36);
run('undo()');assert.equal(run('mapBounds(room,0,L).x1'),32);
run(`selectRectangle(-2,-1,-1,0);removeStamps();`);
assert.equal(run('stampBucket(room,0).cells["-2,-1"]'),undefined);
run('undo()');assert.equal(run('mergeDioramaIni()'),scenerySaved);
run(`setMode('3d');setNativeCamera('x',-16);setNativeCamera('y',-16);`);
assert.equal(run('nativeCamera.x'),-16);
assert.equal(run('nativeCamera.y'),-16);
run(`setMode('native');`);
assert.equal(run('nativeCamera.x'),0);
assert.equal(run('nativeCamera.y'),0);
/* The stamped pixel is a real Diorama pixel, while native scanout ignores it. */
run(`room.video[0]=1;nativeCamera.x=0;nativeCamera.y=0;invalidateGameComposite();
  const nativeBeforeStamp=nativeFrameCanvas().getContext('2d').image.data.slice();
  selectRectangle(3,0,3,0);copyTiles();stampTiles(8,0);`);
assert.deepEqual(Buffer.from(run("nativeFrameCanvas().getContext('2d').image.data")),
  Buffer.from(run('nativeBeforeStamp')));
assert.equal(run('nativeBandSurfaces().images[0][0].data[((4)*256+131)*4+3]'),255);
/* Art comes from the copied character words and honours their flips. */
run(`const art=stampBucket(room,0).cells['8,0'];
  const entry=art.words[0],chr=(entry&1023)*32;
  L.chars[chr+2]=128;L.pal[((entry>>10)&7)*16+1]=0xff302010;`);
assert.equal(run("stampOriginal(L,stampBucket(room,0).cells['8,0'],0,1)"),0xff302010);
assert.equal(run("stampOriginal(L,{...stampBucket(room,0).cells['8,0'],words:[art.words[0]|0xc000,...art.words.slice(1)]},7,6)"),0xff302010);
run('setLayer(1)');
const beforeWrongLayer=run('mergeDioramaIni()');
assert.equal(run('stampTiles(0,0)'),false);
assert.equal(run('mergeDioramaIni()'),beforeWrongLayer);
run(`setLayer(0);selectRectangle(0,0,1,1);copyTiles();startStamp();`);
assert.equal(run('brush'),'stamp');
run('deselect()');assert.equal(run('brush'),'select');
/* Tile counts can grow past 512; coordinate/pixel failures remain atomic. */
run(`const capacityCell={...tileClipboard.cells[0],black:ZERO_PIXEL_MASK};
  for(let i=0;i<512;i++)stampBucket(room,0).cells[(i%32)+','+(i>>5)]=capacityCell;
  tileClipboard={...tileClipboard,cells:tileClipboard.cells.map(c=>({...c,black:ZERO_PIXEL_MASK}))};`);
assert.equal(run('stampTiles(0,25)'),true);
assert.ok(run('Object.keys(stampBucket(room,0).cells).length')>512);
const beforeCapacity=run('JSON.stringify(stampBucket(room,0))');
const beforeCapacityUndo=run('undoStack.length');
assert.equal(run('stampTiles(511,25)'),false);
assert.equal(run('JSON.stringify(stampBucket(room,0))'),beforeCapacity);
assert.equal(run('undoStack.length'),beforeCapacityUndo);
run(`loadIniText('','capacity.ini');setLayer(0);
  for(let i=0;i<256;i++)pixelBucket(room,0).byId[i]='F'.repeat(64);
  selectRectangle(0,0,0,0);copyTiles();`);
const beforePixelCapacity=run('mergeDioramaIni()');
assert.equal(run('stampTiles(-1,0)'),false);
assert.equal(run('mergeDioramaIni()'),beforePixelCapacity);
console.log('Rectangle copy/stamp, overlap, signed edges, masks, atomic limits and undo passed');

/* Deleting an extension tightens saved scenery without taking away the empty
 * workspace needed for more painting. Old, oversized INI bounds also tighten. */
const elasticEditor=editor(fixture()),elastic=elasticEditor.run;
elastic(`loadIniText('','elastic.ini');setLayer(0);selectRectangle(0,0,0,0);
  copyTiles();stampTiles(-6,-9);stampTiles(0,19);`);
const extendedIni=elastic('roomSectionIni(room)');
assert.match(extendedIni,/bg1-map = bounds:-6,-9,32,20/);
elastic('selectRectangle(0,19,0,19);removeStamps();');
const trimmedIni=elastic('roomSectionIni(room)');
assert.match(trimmedIni,/bg1-map = bounds:-6,-9,32,16/);
assert.equal(elastic('mapBounds(room,0,L).y1'),20);
assert.equal(elastic('sceneryBounds(room,0).y1'),16);
assert.equal(elastic('gameLayerSurfaces(room,0).L.h'),400);
assert.match(elasticEditor.elements.get('#stampInfo').textContent,/saved bounds -6,-9 to 31,15/);
elastic("setMode('3d');setNativeCamera('y',95);");
assert.equal(elastic('nativeCamera.y'),31);
elastic('undo()');assert.equal(elastic('roomSectionIni(room)'),extendedIni);
assert.equal(elasticEditor.elements.get('#nativeCameraY').max,'95');
elastic("setNativeCamera('y',95);");
elastic('redo()');assert.equal(elastic('roomSectionIni(room)'),trimmedIni);
assert.equal(elastic('nativeCamera.y'),31);
assert.equal(elasticEditor.elements.get('#nativeCameraY').max,'31');
elastic("setMode('2d');");
const staleIni=trimmedIni.replace('bounds:-6,-9,32,16','bounds:-6,-9,32,20');
elastic(`loadIniText(${JSON.stringify(staleIni)},'stale.ini');setLayer(0);`);
assert.equal(elastic('roomSectionIni(room)'),trimmedIni);
assert.equal(elastic('gameLayerSurfaces(room,0).L.h'),400);
elastic(`$('#terrain').value='1';$('#terrain').onchange();`);
assert.equal(elastic('sceneryBounds(room,0).y0'),0); // different JP terrain
elastic(`$('#terrain').value='0';$('#terrain').onchange();
  selectRectangle(-6,-9,-6,-9);removeStamps();`);
assert.doesNotMatch(elastic('roomSectionIni(room)'),/bg1-(map|stamp)/);
assert.equal(elastic('gameLayerSurfaces(room,0).L.h'),256);
elastic(`$('#edgeCount').value='4';expandEdge('y1');`);
assert.doesNotMatch(elastic('roomSectionIni(room)'),/bg1-map/);
console.log('Elastic saved bounds, stale workspace, regional isolation and deletion undo passed');

/* Empty edge cells are selectable without authoring records. A fill or pixel
 * stroke materializes transparent source art, never an arbitrary ROM tile. */
const blanksEditor=editor(fixture()),blanks=blanksEditor.run;
blanks(`loadIniText('','blank.ini');setLayer(0);actor.show=false;
  $('#edgeCount').value='2';expandEdge('x0');selectOnlyTile(-2,0);`);
const beforeBlank=blanks('roomSectionIni(room)');
assert.equal(blanks('selectedStampKeys.size'),1);
assert.equal(blanks('Object.keys(stampBucket(room,0).cells).length'),0);
assert.equal(blanks('focusedOriginal(0,0)'),null);
assert.equal(blanksEditor.elements.get('#pixelSelectionBlackQuick').disabled,false);
blanks(`openTileMenu(-2,0,40,40);`);
assert.equal(blanksEditor.elements.get('#tileActionFill').disabled,false);
blanks("$('#tileActionFill').onclick();");
assert.equal(blanks("stampBucket(room,0).cells['-2,0'].blank"),true);
assert.equal(blanks("stampBucket(room,0).cells['-2,0'].black"),'F'.repeat(64));
const filledBlank=blanks('roomSectionIni(room)');
assert.match(filledBlank,/cell:-2,0 metatile:00 words:blank bands:1,1,1,1/);
blanks('undo()');assert.equal(blanks('roomSectionIni(room)'),beforeBlank);
blanks('redo()');assert.equal(blanks('roomSectionIni(room)'),filledBlank);
blanks(`selectOnlyTile(-1,1);beginOp('partial blank');editPixel(3,5);commitOp();`);
assert.equal(blanks('focusedOriginal(3,5)'),null);
assert.equal(blanks('pixelIsBlack(focusedMask(),3,5)'),true);
assert.equal(blanks('pixelIsBlack(focusedMask(),4,5)'),false);
blanks('selectRectangle(-2,0,-1,1);copyTiles();stampTiles(-2,2);');
assert.equal(blanks("stampBucket(room,0).cells['-1,2'].blank"),true);
assert.equal(blanks("stampOriginal(L,stampBucket(room,0).cells['-1,2'],0,0)"),null);
const blankRoundTrip=blanks('roomSectionIni(room)');
blanks(`loadIniText(${JSON.stringify(blankRoundTrip)},'blank.ini');setLayer(0);`);
assert.equal(blanks('roomSectionIni(room)'),blankRoundTrip);
assert.equal(blanks("stampBucket(room,0).cells['-1,1'].blank"),true);
blanks(`selectOnlyTile(-1,1);pixelBulk('reset');`);
assert.equal(blanks('focusedOriginal(3,5)'),null);
assert.equal(blanks('focusedMask()'),'0'.repeat(64));
blanks(`selectRectangle(-2,4,-1,5);fillSelectedTransparency();`);
assert.equal(blanks('selectedStampKeys.size'),4);
assert.equal(blanks("stampBucket(room,0).cells['-2,4'].black"),'F'.repeat(64));
blanks(`loadIniText('','blank-limit.ini');setLayer(0);$('#edgeCount').value='1';expandEdge('x0');
  for(let i=0;i<512;i++)stampBucket(room,0).cells[(i%32)+','+(i>>5)]=blankTile();selectOnlyTile(-1,0);`);
const blankLimitBefore=blanks('roomSectionIni(room)'),blankLimitHistory=blanks('undoStack.length');
assert.equal(blanks('fillSelectedTransparency()'),true);
assert.equal(blanks('Object.keys(stampBucket(room,0).cells).length'),513);
assert.equal(blanks('undoStack.length'),blankLimitHistory+1);
blanks('undo();');assert.equal(blanks('roomSectionIni(room)'),blankLimitBefore);
console.log('Blank edge selection, context fill, partial pixels, copy, round trip and atomic limits passed');

/* Designer offsets are saved per BG1 terrain family and do not move as the
 * authoring workspace grows, or alter the native preview camera. */
const framingEditor=editor(fixture()),framing=framingEditor.run;
framing(`loadIniText('','framing.ini');setLayer(0);nativeCamera.x=120;nativeCamera.y=31;
  $('#framingX').value='-40';$('#framingY').value='0';$('#framingX').onchange();`);
const savedFraming=framing('roomSectionIni(room)');
assert.match(savedFraming,/framing = x:-40 y:0/);
assert.equal(framing('nativeCamera.x'),120);
assert.equal(framing('nativeCamera.y'),31);
framing(`$('#edgeCount').value='4';expandEdge('x0');expandEdge('y0');`);
assert.equal(framing('roomFraming(room).x'),-40);
assert.equal(framing('roomSectionIni(room)'),savedFraming);
framing(`$('#framingReset').onclick();`);
assert.doesNotMatch(framing('roomSectionIni(room)'),/framing =/);
framing('undo()');assert.equal(framing('roomSectionIni(room)'),savedFraming);
assert.equal(framingEditor.elements.get('#framingX').value,'-40');
framing(`$('#terrain').value='1';$('#terrain').onchange();`);
assert.equal(framing('roomFraming(room).x'),0);
framing(`loadIniText(${JSON.stringify(savedFraming)},'framing.ini');setLayer(0);
  $('#terrain').value='0';$('#terrain').onchange();`);
assert.equal(framing('roomFraming(room).x'),-40);
framing("$('#framingX').value='65';$('#framingX').onchange();");
assert.equal(framing('roomFraming(room).x'),-40);
assert.equal(framing('roomSectionIni(room)'),savedFraming);
console.log('Saved relative framing, regional isolation, elastic bounds, reset and undo passed');

/* The actual map gesture edits offsets, not the preview camera or tiles. */
const guideEditor=editor(fixture()),guide=guideEditor.run;
guide(`loadIniText('','guide.ini');setLayer(0);nativeCamera.x=120;nativeCamera.y=31;
  selectCell(0,0);startFramingTool();`);
const guideCanvas=guideEditor.elements.get('#map2d');
const guideEvent=(dx=0,dy=0)=>({button:0,preventDefault(){},
  clientX:guide('view.x+(nativeCamera.x+128)*view.scale')+dx*guide('view.scale'),
  clientY:guide('view.y+(nativeCamera.y+113)*view.scale')+dy*guide('view.scale')});
const guideMove=event=>{for(const fn of guide('window.listeners.mousemove'))fn(event);};
const guideUp=()=>{for(const fn of guide('window.listeners.mouseup'))fn({});};
const guideKey=(key,shiftKey=false)=>{for(const fn of guide('window.listeners.keydown'))
  fn({key,shiftKey,target:{tagName:'CANVAS'},preventDefault(){}});};
assert.equal(guide('brush'),'framing');
const guideInitial=guide('roomSectionIni(room)'),guideHistory=guide('undoStack.length');
guideCanvas.listeners.mousedown(guideEvent());
guideMove(guideEvent(40,-16));guideMove(guideEvent(32,-8));guideUp();
assert.match(guide('roomSectionIni(room)'),/framing = x:32 y:-8/);
assert.equal(guide('undoStack.length'),guideHistory+1);
assert.equal(guide('nativeCamera.x'),120);assert.equal(guide('nativeCamera.y'),31);
assert.equal(guide('selectedCells.size'),1);
assert.equal(guide('Object.keys(stampBucket(room,0).cells).length'),0);
guide('ctx.strokes=[];drawFramingGuide();');
const guideStrokes=guideCanvas.context.strokes.filter(s=>['#e6eaf2','#ffdc74'].includes(s.color));
assert.deepEqual({...guideStrokes[0]}, {
  x:guide('view.x+120*view.scale'),y:guide('view.y+32*view.scale'),
  w:guide('256*view.scale'),h:guide('224*view.scale'),color:'#e6eaf2'});
assert.equal(guideStrokes[1].x,guide('view.x+152*view.scale'));
assert.equal(guideStrokes[1].y,guide('view.y+24*view.scale'));
guide('undo()');assert.equal(guide('roomSectionIni(room)'),guideInitial);
guide('redo()');assert.equal(guide('roomFraming(room).x'),32);
guideKey('ArrowRight',true);assert.equal(guide('roomFraming(room).x'),48);
guideKey('ArrowDown');assert.equal(guide('roomFraming(room).y'),-7);
const beforeCancel=guide('roomSectionIni(room)'),beforeCancelHistory=guide('undoStack.length');
guideCanvas.listeners.mousedown(guideEvent());guideMove(guideEvent(200,-200));
assert.equal(guide('roomFraming(room).x'),64);assert.equal(guide('roomFraming(room).y'),-64);
guideKey('Escape');guideUp();
assert.equal(guide('roomSectionIni(room)'),beforeCancel);
assert.equal(guide('undoStack.length'),beforeCancelHistory);
assert.equal(guide('brush'),'select');
guide(`$('#framingReset').onclick();startFramingTool();`);
const noOpHistory=guide('undoStack.length');
guideCanvas.listeners.mousedown(guideEvent());guideMove(guideEvent(3,4));
guideMove(guideEvent());guideUp();
assert.equal(guide('undoStack.length'),noOpHistory);
assert.equal(guide('stampBucket(room,0).framing'),undefined);
guide(`$('#framingX').value='-12';$('#framingY').value='0';$('#framingX').onchange();`);
assert.equal(guide('mode'),'2d'); // numeric tweaks keep the guide visible
guide(`$('#terrain').value='1';$('#terrain').onchange();`);
assert.equal(guide('roomFraming(room).x'),0);
guide('setLayer(1);');assert.equal(guide('brush'),'select');
guide('ctx.strokes=[];drawFramingGuide();');assert.equal(guideCanvas.context.strokes.length,0);
guide('startFramingTool();');assert.equal(guide('bgIndex'),0);
guide(`$('#showFraming').checked=false;$('#showFraming').onchange();ctx.strokes=[];drawFramingGuide();`);
assert.equal(guide('brush'),'select');assert.equal(guideCanvas.context.strokes.length,0);
console.log('Native frame overlay, drag/nudge, limits, cancel, single-step undo and regional isolation passed');

/* Widescreen coverage uses the game's PAR and equal whole-column margins.
 * Guide preferences never author offsets, and every frame shares one anchor. */
const wideEditor=editor(fixture()),wide=wideEditor.run;
wide(`loadIniText('','wide.ini');setLayer(0);nativeCamera.x=120;nativeCamera.y=31;startFramingTool();`);
const wideIni=wide('roomSectionIni(room)'),wideHistory=wide('undoStack.length');
assert.equal(wide('framingRect(true,16/9).w'),342);
assert.equal(wide('framingRect(true,16/10).w'),308);
assert.equal(wide('framingRect(true,16/9).x'),77);
assert.equal(wide('framingRect(true,16/10).x'),94);
assert.equal(wide('framingRect(true,16/9).y'),32);
wide('ctx.strokes=[];ctx.labels=[];drawFramingGuide();');
const wideCanvas=wideEditor.elements.get('#map2d');
assert.ok(wideCanvas.context.labels.some(l=>l.text==='16:9'));
assert.ok(wideCanvas.context.labels.some(l=>l.text==='16:10'));
const cyan=wideCanvas.context.strokes.find(s=>s.color==='#65dce9');
const purple=wideCanvas.context.strokes.find(s=>s.color==='#c49aff');
assert.equal(cyan.w,wide('342*view.scale'));assert.equal(purple.w,wide('308*view.scale'));
assert.equal(cyan.x+cyan.w/2,purple.x+purple.w/2);
wide(`$('#framingPixelAspect').value='square';$('#framingPixelAspect').onchange();`);
assert.equal(wide('framingRect(true,16/9).w'),400);
assert.equal(wide('framingRect(true,16/10).w'),360);
assert.match(wideEditor.elements.get('#framingViewportInfo').textContent,/16:9: 400×224.*16:10: 360×224/);
wide(`$('#framing169').checked=false;$('#framing169').onchange();ctx.strokes=[];drawFramingGuide();`);
assert.equal(wide('framingCoverageRect().w'),360);
assert.ok(!wideCanvas.context.strokes.some(s=>s.color==='#65dce9'));
assert.ok(wideCanvas.context.strokes.some(s=>s.color==='#c49aff'));
wide(`$('#framing1610').checked=false;$('#framing1610').onchange();`);
assert.equal(wide('framingCoverageRect().w'),256);
assert.equal(wide('roomSectionIni(room)'),wideIni);assert.equal(wide('undoStack.length'),wideHistory);
wide(`$('#framing169').checked=true;$('#framing169').onchange();`);
// Drag the widescreen-only area to the left of the gold native rectangle.
const wideStart={button:0,preventDefault(){},clientX:wide('view.x+60*view.scale'),
  clientY:wide('view.y+140*view.scale')};
wideCanvas.listeners.mousedown(wideStart);
assert.equal(wide('drag.framing'),true);
for(const fn of wide('window.listeners.mousemove'))fn({...wideStart,
  clientX:wideStart.clientX+20*wide('view.scale'),clientY:wideStart.clientY-8*wide('view.scale')});
for(const fn of wide('window.listeners.mouseup'))fn({});
assert.match(wide('roomSectionIni(room)'),/framing = x:20 y:-8/);
assert.equal(wide('framingRect().x+framingRect().w/2'),
  wide('framingRect(true,16/9).x+framingRect(true,16/9).w/2'));
assert.equal(wide('framingRect().y'),wide('framingRect(true,16/10).y'));
assert.equal(wide('nativeCamera.x'),120);assert.equal(wide('nativeCamera.y'),31);
wide('undo()');assert.equal(wide('roomSectionIni(room)'),wideIni);
console.log('16:9/16:10 guide coverage, pixel aspect, toggles, shared drag and preview-only preferences passed');

wide(`$('#framingProjection').value='diorama';$('#framingProjection').onchange();`);
assert.equal(wide('framingRect(true,16/10)'),null,'do not invent a camera footprint before WASM loads');
wide('SharedRoomPreview.measure=()=>({rect:{x:32,y:-16,w:480,h:300}});');
assert.equal(wide('JSON.stringify(framingRect(true,16/10))'),'{"x":32,"y":-16,"w":480,"h":300}');
wide(`$('#framingPixelAspect').value='crt';$('#framingPixelAspect').onchange();`);
assert.equal(wide("$('#sharedPixels').value"),'1','map and renderer use the same pixel aspect');
console.log('Diorama guides consume the shared camera footprint without a parallel projection model');

/* Trim only empty authoring margins; artwork, pixel edits and framing survive. */
const trimEditor=editor(fixture()),trim=trimEditor.run;
trim(`loadIniText('','trim.ini');setLayer(0);selectRectangle(0,0,0,0);copyTiles();
  stampTiles(-2,-1);fillSelectedTransparency();
  $('#framingX').value='-20';$('#framingY').value='0';setRoomFraming();
  $('#edgeCount').value='4';expandEdge('x0');expandEdge('y1');
  selectRectangle(-6,19,-6,19);`);
const trimIni=trim('roomSectionIni(room)'),trimWorkspace=trim('JSON.stringify(mapBounds(room,0))');
assert.equal(trimEditor.elements.get('#trimEdgeSpace').disabled,false);
assert.equal(trim('trimEdgeSpace()'),true);
assert.equal(trim('roomSectionIni(room)'),trimIni);
assert.equal(trim('JSON.stringify(mapBounds(room,0))'),trim('JSON.stringify(sceneryBounds(room,0))'));
assert.equal(trim('selectedStampKeys.size'),0);assert.equal(trim('selectionAnchor'),null);
assert.equal(trim('pixelStamp'),null);assert.equal(trim('roomFraming(room).x'),-20);
assert.equal(trimEditor.elements.get('#trimEdgeSpace').disabled,true);
trim('undo()');assert.equal(trim('JSON.stringify(mapBounds(room,0))'),trimWorkspace);
trim('redo()');assert.equal(trim('roomSectionIni(room)'),trimIni);
trim(`$('#terrain').value='1';$('#terrain').onchange();expandEdge('x1');trimEdgeSpace();`);
assert.equal(trim('JSON.stringify(mapBounds(room,0))'),JSON.stringify({x0:0,y0:0,x1:32,y1:16}));
assert.equal(trim('trimEdgeSpace()'),false);
trim(`$('#terrain').value='0';$('#terrain').onchange();`);
assert.equal(trim('roomSectionIni(room)'),trimIni);
console.log('Trim unused workspace, preserved artwork/framing, original bounds, undo and regional isolation passed');

/* Applied state must describe the selection, independently of the paintbrush.
 * Export badges follow serialized data, including undo to/from a savepoint. */
const feedbackEditor=editor(fixture()),fb=feedbackEditor.run,fbElements=feedbackEditor.elements;
fb(`loadIniText('','feedback.ini');setLayer(0);actor.show=false;
  const feedbackBaseline=mergeDioramaIni();selectRectangle(2,0,3,1);setBand(0);`);
assert.equal(fb('mergeDioramaIni()'),fb('feedbackBaseline'));
assert.equal(fb('editorHasUnexportedChanges()'),false);
assert.equal(fbElements.get('#selectionSummary').textContent,'4 tiles selected');
assert.equal(fbElements.get('#selectionApplied').textContent,'Applied band: Normal');
assert.equal(fbElements.get('#selectionBand1').attributes['aria-pressed'],'true');
assert.equal(fb('pixelCell'),35); // rectangle endpoint, rather than a stale prior click
assert.match(fbElements.get('#selectionScope').textContent,/US · Diorama only/);
const fbHistory=fb('undoStack.length');
fb("$('#selectionBand2').onclick();");
assert.equal(fb('undoStack.length'),fbHistory+1);
assert.equal(fbElements.get('#selectionApplied').textContent,'Applied band: Priority');
assert.equal(fb('band'),0); // applying a selection action does not change the brush
assert.equal(fb('currentTileChanges().cells.length'),4);
assert.equal(fbElements.get('#saveState').textContent,'Unsaved changes');
fb('undo()');
assert.equal(fb('editorHasUnexportedChanges()'),false);
assert.equal(fb('currentTileChanges().cells.length'),0);
fb("redo();$('#export').onclick();");
assert.equal(fb('document.exportedText'),undefined); // opening is not a download or savepoint
assert.equal(fbElements.get('#saveState').textContent,'Unsaved changes');
assert.equal(fbElements.get('#exportText').value,fb('roomSectionIni(room)'));
await fb("$('#exportCopy').onclick();");
assert.equal(fb('document.clipboardText'),fb('roomSectionIni(room)'));
assert.equal(fbElements.get('#saveState').textContent,'Matches last copy');
fb("$('#exportClose').onclick();");
fb('undo()');
assert.equal(fbElements.get('#saveState').textContent,'Unsaved changes');
fb('redo()');
assert.equal(fbElements.get('#saveState').textContent,'Matches last copy');
fb(`selectOnlyTile(0,0);$('#pixelScope').value='cell';beginOp('one pixel');editPixel(3,5);commitOp();
  selectRectangle(0,0,1,0);`);
assert.match(fbElements.get('#selectionApplied').textContent,/Normal/);
fb(`selectedCells.add(2);refreshSelectionControls();`);
assert.match(fbElements.get('#selectionApplied').textContent,/Mixed \(Normal, Priority\)/);
assert.equal(fb('currentTileChanges().pixels'),1);

/* Pixel inspector focuses the range; closing it and comparisons are read-only.
 * Original art excludes black masks, pasted cells, edge bounds and tint. */
fb(`selectRectangle(0,0,1,0);$('#selectionPixels').onclick();`);
assert.equal(fbElements.get('#pixelInspector').hidden,false);
assert.equal(fb('pixelCell'),1);
fb("$('#pixelInspectorClose').onclick();");
assert.equal(fbElements.get('#pixelInspector').hidden,true);
assert.equal(fb('selectedCells.size'),2);
const fbCanvas=fbElements.get('#map2d');
const fbPoint=fb(`({clientX:view.x+8*view.scale,clientY:view.y+8*view.scale})`);
fbCanvas.listeners.dblclick(fbPoint);
assert.equal(fbElements.get('#pixelInspector').hidden,false);
assert.equal(fb('pixelCell'),0);
assert.equal(fb('selectedCells.size'),1);
fb("$('#pixelInspectorClose').onclick();copyTiles();");
assert.equal(fbElements.get('#selectionPaste').disabled,false);
assert.equal(fb('stampTiles(-1,0)'),true);
fb(`const beforeCompare=mergeDioramaIni();tint=true;invalidateGameComposite();
  const editedSurface=gameLayerSurfaces(room,0);
  const originalSurface=gameLayerSurfaces(room,0,true);
  $('#compareOriginal').onclick();`);
assert.equal(fb('compareOriginal'),true);
assert.equal(fb('originalSurface.L.originX'),0);
assert.equal(fb('originalSurface.L.w'),512);
assert.equal(fb('editedSurface.L.originX'),-16);
assert.equal(fb('editedSurface.L.w'),528);
assert.equal(fb('originalSurface.low.getContext("2d").image.data.some(v=>v!==0)'),false);
assert.equal(fb('editedSurface.low.getContext("2d").image.data.some(v=>v!==0)'),true);
assert.equal(fb('mergeDioramaIni()'),fb('beforeCompare'));
fb("$('#selectionBand0').onclick();");
assert.equal(fb('compareOriginal'),false);
assert.equal(fb('currentTileChanges().pasted'),1);
fb("$('#selectChanges').onclick();");
assert.equal(fb('selectedCells.size+selectedStampKeys.size'),6);
assert.ok(fb('activeSelectionPosition()'));
fb("$('#previousChange').onclick();");
assert.equal(fb('selectedCells.size+selectedStampKeys.size'),1);
assert.match(fbElements.get('#tileActionStatus').textContent,/Edit \d+ of 6/);
fb("selectOnlyTile(20,10);$('#nextChange').onclick();");
assert.equal(fb('pixelStamp'),'-1,0');
fb("$('#selectionPreview').onclick();");
assert.equal(fb('mode'),'3d');
assert.equal(fbElements.get('#pixelInspector').hidden,true);
assert.equal(fbElements.get('#selectionTools').hidden,true);
assert.equal(fbElements.get('#compareOriginal').disabled,true);
assert.equal(fb('view.scale>=2'),true);
fb("setMode('2d');selectRectangle(8,2,9,2);$('#selectionPaste').onclick();");
assert.ok(fb('stampBucket(room,0).cells["8,2"]'));
assert.equal(fb('stampBucket(room,0).cells["9,2"]'),undefined);
console.log('Selection actions, applied state, pixel inspector, original comparison, change navigation and export savepoints passed');

/* A copied room is a complete replacement, not an append-only patch. Other
 * rooms stay dirty; clipboard failures and partial selections never save them. */
const exportEditor=editor(fixture()),ex=exportEditor.run,exElements=exportEditor.elements;
const exportSource=['# file preamble','[layers:1:1] # room comment',
  '# keep this comment','obj2 = z:0.7','unknown-setting = keep',
  'bg1-map:us+jp+eu = bounds:-1,-1,32,16',
  'bg1-stamp:us+jp+eu = cell:-1,-1 metatile:00 words:0010,0010,0010,0010 bands:1,1,1,1',
  'bg1-virtual = cells:0,0-2,0 band:0',
  'bg2-virtual:us+jp+eu = cells:1,1-2,1 band:0',
  '[layers:01:02]','obj2 = z:0.9','[layers:01:01:camera:0]','bg1 = z:0.8',
  '[layers:01:01]','bg1-virtual = cells:1,0-1,0 band:2',
  'bg1-virtual:jp = cells:2,1-2,1 band:2',
  'bg1-stamp:us+jp+eu = cell:-1,-1 metatile:00 words:0020,0020,0020,0020 bands:1,1,1,1',
  ''].join('\r\n');
ex(`loadIniText(${JSON.stringify(exportSource)},'levels.ini');setLayer(0);
  beginOp('room one');paintCell(10,0,2);commitOp();
  $('#room').value='1';$('#room').onchange();
  beginOp('room two');paintCell(11,0,2);commitOp();
  $('#room').value='0';$('#room').onchange();$('#export').onclick();`);
const section=exElements.get('#exportText').value;
assert.equal((section.match(/^\[/gm)||[]).length,1);
assert.ok(section.startsWith('[layers:01:01]\n'));
assert.match(section,/# room comment\n# keep this comment\nobj2 = z:0.7/);
assert.match(section,/unknown-setting = keep/);
assert.doesNotMatch(section,/01:02|camera:0|z:0.8|file preamble/);
assert.match(section,/bg1-virtual:jp = cells:2,1-2,1 band:2/);
assert.match(section,/bg2-virtual:us\+jp\+eu = cells:1,1-2,1 band:0/);
assert.equal((section.match(/-stamp/g)||[]).length,1); // last overlapping paste wins, regions share one line
assert.match(section,/words:0020,0020,0020,0020/);
assert.equal(exElements.get('#exportDlg').open,true);
assert.equal(ex('document.exportedText'),undefined);
ex("$('#exportClose').onclick();");
assert.equal(ex('editorHasUnexportedChanges()'),true);
ex("$('#export').onclick();");
await ex("$('#exportCopy').onclick();");
assert.equal(ex('document.clipboardText'),section);
assert.equal(ex('editorHasUnexportedChanges()'),true); // room 2 still needs export
assert.equal(exElements.get('#saveState').textContent,'Unsaved changes');
ex(`$('#exportClose').onclick();$('#room').value='1';$('#room').onchange();$('#export').onclick();`);
await ex("$('#exportCopy').onclick();");
assert.equal(ex('editorHasUnexportedChanges()'),false);
ex("$('#exportClose').onclick();undo();");
assert.equal(ex('editorHasUnexportedChanges()'),true);
ex('redo()');
assert.equal(ex('editorHasUnexportedChanges()'),false);

/* A new edit with blocked clipboard access keeps its dirty state. Keyboard
 * copy is available, and editor shortcuts cannot intercept text selection. */
ex(`beginOp('another edit');paintCell(12,0,2);commitOp();$('#export').onclick();
  navigator.clipboard.writeText=async()=>{throw new Error('blocked');};`);
await ex("$('#exportCopy').onclick();");
assert.match(exElements.get('#exportStatus').textContent,/Ctrl\/Cmd-C/);
assert.equal(ex('editorHasUnexportedChanges()'),true);
assert.equal(exElements.get('#exportText').selectionEnd,exElements.get('#exportText').value.length);
ex(`$('#exportText').selectionEnd=5;$('#exportText').listeners.copy({defaultPrevented:false});`);
assert.equal(ex('editorHasUnexportedChanges()'),true);
ex(`$('#exportSelect').onclick();$('#exportText').listeners.copy({defaultPrevented:true});`);
assert.equal(ex('editorHasUnexportedChanges()'),true);
ex(`for(const callback of window.listeners.keydown)callback({key:'c',ctrlKey:true,
  target:$('#exportText'),preventDefault(){throw new Error('Editor intercepted text copy');}});
  $('#exportText').listeners.copy({defaultPrevented:false});`);
assert.equal(ex('editorHasUnexportedChanges()'),false);
ex(`$('#exportClose').onclick();beginOp('fallback copy');paintCell(13,0,2);commitOp();
  $('#export').onclick();document.copyFallbackSuccess=true;`);
await ex("$('#exportCopy').onclick();");
assert.equal(ex('document.clipboardText'),exElements.get('#exportText').value);
assert.equal(ex('editorHasUnexportedChanges()'),false);
ex("$('#exportDownload').onclick();");
assert.equal(ex('document.exportedText'),ex('mergeDioramaIni()'));
assert.equal(exElements.get('#saveState').textContent,'Matches last export');

/* Round trip the copied block alone: region bands, overlapping stamps and
 * non-owned settings survive. Resetting the last edit still emits a header. */
const exportReload=editor(fixture());
exportReload.run(`loadIniText(${JSON.stringify(section)},'one-room.ini');setLayer(0);`);
assert.equal(exportReload.run('roomSectionIni(room)'),section);
assert.equal(exportReload.run('bandAt(st,L,2,0)'),2);
assert.equal(exportReload.run('bandAt(st,L,0,0)'),0);
assert.equal(exportReload.run('bandAt(st,L,4,0)'),0);
exportReload.run("loadIniText('','empty.ini');$('#export').onclick();");
assert.equal(exportReload.elements.get('#exportText').value,'[layers:01:01]\n');
assert.equal(exportReload.run('editorHasUnexportedChanges()'),false);
console.log('Room-only export, preserved settings, overlap deduplication, clipboard fallbacks and per-room savepoints passed');

/* Highlight filters inspect resolved bands, never the brush or just ROM flags.
 * Filtering is read-only; explicit Select highlighted enables a bulk action. */
fb(`const beforeHighlight=mergeDioramaIni();deselect();setBand(0);
  $('#highlightBy').value='2';$('#highlightBy').onchange();`);
assert.equal(fb('currentHighlightedTiles().length'),4);
assert.equal(fb('selectedCells.size'),0);
assert.equal(fb('mergeDioramaIni()'),fb('beforeHighlight'));
assert.equal(fbElements.get('#nextChange').textContent,'Next match');
fb("$('#selectChanges').onclick();");
assert.equal(fb('selectedCells.size'),4);
assert.equal(fb('selectedStampKeys.size'),0);
fb("$('#highlightBy').value='0';$('#highlightBy').onchange();");
assert.equal(fb('currentHighlightedTiles().length'),1);
assert.equal(fb('currentHighlightedTiles()[0].x'),-1);
fb("$('#selectChanges').onclick();");
assert.equal(fb('selectedCells.size'),0);
assert.equal(fb('selectedStampKeys.has("-1,0")'),true);
fb("$('#editOutlines').onclick();refreshEditorFeedback();");
assert.equal(fb('showEditOutlines'),false);
assert.match(fbElements.get('#highlightSummary').textContent,/highlights hidden/);
fb("$('#highlightBy').value='modified';$('#highlightBy').onchange();");
assert.equal(fb('showEditOutlines'),true);
assert.equal(fb('currentHighlightedTiles().length'),7); // four bands, one pixel, two pastes
fb("$('#terrain').value='1';$('#terrain').onchange();");
assert.equal(fb('currentHighlightedTiles().length'),0);
fb("$('#highlightBy').value='2';$('#highlightBy').onchange();");
assert.equal(fb('currentHighlightedTiles().length'),512); // mixed priority + normal quadrants
fb("$('#highlightBy').value='1';$('#highlightBy').onchange();");
assert.equal(fb('currentHighlightedTiles().length'),512);
fb("selectOnlyTile(0,0);applySelectionBand(0);");
assert.equal(fb('currentHighlightedTiles().length'),511);
fb("$('#highlightBy').value='2';$('#highlightBy').onchange();");
assert.equal(fb('currentHighlightedTiles().length'),511);
fb('undo()');
assert.equal(fb('currentHighlightedTiles().length'),512);
fb("selectOnlyTile(0,0);copyTiles();stampTiles(0,0);applySelectionBand(1);");
assert.equal(fb('currentHighlightedTiles().length'),511); // paste hides the original priority quadrant
fb("$('#terrain').value='0';$('#terrain').onchange();");
assert.equal(fb('currentHighlightedTiles().length'),4);
fb('deselect();ctx.strokes=[];drawNow();');
assert.equal(fb('ctx.strokes.filter(s=>s.color==="#e0913a").length'),4);
fb("$('#selectChanges').onclick();ctx.strokes=[];drawNow();");
assert.equal(fb('ctx.strokes.filter(s=>s.color==="#e0913a").length'),4);
assert.equal(fb('ctx.strokes.filter(s=>s.color==="#5aa9ff").length'),4);
assert.ok(fb('ctx.strokes.find(s=>s.color==="#e0913a").w < ctx.strokes.find(s=>s.color==="#5aa9ff").w'));
fb("deselect();$('#compareOriginal').onclick();ctx.strokes=[];drawNow();");
assert.equal(fb('ctx.strokes.filter(s=>s.color==="#e0913a").length'),0);
fb("$('#highlightBy').value='modified';$('#highlightBy').onchange();ctx.strokes=[];drawNow();");
assert.equal(fb('ctx.strokes.filter(s=>s.color==="#f0c55a").length'),7);
fb(`$('#highlightBy').value='1';$('#highlightBy').onchange();$('#selectChanges').onclick();
  const beforeRejectedFill=mergeDioramaIni();$('#pixelSelectionBlackQuick').onclick();`);
assert.equal(fb('mergeDioramaIni()'),fb('beforeRejectedFill'));
assert.match(fbElements.get('#tileActionStatus').textContent,/limit is 256.*No pixels were changed/);
fb("selectedStampKeys.add('-1,0');refreshSelectionControls();$('#copyTilesQuick').onclick();");
assert.match(fbElements.get('#tileActionStatus').textContent,/Copied 33×16 tiles/);
assert.equal(fb('tileClipboard.cells.length'),528);
console.log('Modified/band highlighting, mixed quadrants, pasted overrides, regional isolation and bulk selection passed');

/* Asymmetric 4bpp artwork exercises actual pixels, quadrant flags, masks and
 * export, rather than just asserting the implementation's word permutations. */
const paletteData=fixture();
const paletteChars=Buffer.from(paletteData.blobs[0],'base64');
for(let tile=1;tile<=4;tile++)for(let y=0;y<8;y++)for(let x=0;x<8;x++) {
  const value=(tile+x*3+y*5)%16;
  for(let bit=0;bit<4;bit++)if(value&(1<<bit))
    paletteChars[tile*32+(bit>>1)*16+y*2+(bit&1)]|=1<<(7-x);
}
paletteData.blobs[0]=paletteChars.toString('base64');
const paletteColors=Buffer.alloc(0x100);
for(let row=0;row<8;row++)for(let c=1;c<16;c++)
  paletteColors.writeUInt16LE(c|((c+row)%32<<5)|((31-c)%32<<10),(row*16+c)*2);
paletteData.blobs[1]=paletteColors.toString('base64');
const paletteDefs=Buffer.from(paletteData.blobs[3],'base64');
[1,0x6002,0x8003,0xc004].forEach((word,q)=>paletteDefs.writeUInt16BE(word,q*2));
[4,3,2,1].forEach((word,q)=>paletteDefs.writeUInt16BE(word,5*8+q*2));
paletteData.blobs[3]=paletteDefs.toString('base64');
const extraIndex=paletteData.blobs.push(Buffer.alloc(64*32).toString('base64'))-1;
paletteData.rooms.forEach(r=>r.extraChars=extraIndex);
const borrowed=Buffer.from(paletteDefs);
[1,4,3,2].forEach((word,q)=>borrowed.writeUInt16BE(word,9*8+q*2));
const borrowedIndex=paletteData.blobs.push(borrowed.toString('base64'))-1;
paletteData.rooms[1]={...paletteData.rooms[1],terrainVariants:undefined,
  bg:paletteData.rooms[1].bg.map(bg=>({...bg,metatiles:borrowedIndex}))};
const incompatibleIndex=paletteData.blobs.push(Buffer.alloc(0x4000,17).toString('base64'))-1;
paletteData.rooms.push({...paletteData.rooms[1],map:3,chars:incompatibleIndex});
paletteData.rooms.push({...paletteData.rooms[1],map:4,
  animation:{target:16,stride:32,phases:2,cadence:1}});
const pal=editor(paletteData),pr=pal.run,pe=pal.elements;
pr('const untouchedPalette=mergeDioramaIni();openTilePalette();');
assert.equal(pe.get('#paletteSource').children.length,2);
assert.equal(pe.get('#paletteGrid').children.length,256);
assert.equal(pr("paletteEntries(L,'metatile').filter(e=>!e.used).length"),255);
assert.equal(pr('loadedCharacterIds(L).length'),576);
/* Magnification uses the source artwork (including flipped quadrants and
 * transparency), without selecting a stamp or changing the level. */
pr('const beforeHoverClipboard=tileClipboard,beforeHoverUndo=undoStack.length;paletteButtons[5].button.onpointerenter();');
assert.equal(pe.get('#paletteZoom').hidden,false);
assert.equal(pe.get('#paletteZoomTitle').textContent,'Tile 05 · 16×16');
assert.equal(pe.get('#paletteZoomInfo').textContent,'Unused in source map');
assert.deepEqual(Buffer.from(pe.get('#paletteZoomCanvas').getContext('2d').image.data),
  Buffer.from(pr('paletteButtons[5].button.children[0].getContext("2d").image.data')));
assert.equal(pe.get('#paletteZoom').style.left,'454px');
assert.equal(pr('tileClipboard===beforeHoverClipboard&&undoStack.length===beforeHoverUndo'),true);
assert.equal(pr('mergeDioramaIni()'),pr('untouchedPalette'));
pr('paletteButtons[5].button.onpointerleave();');
assert.equal(pe.get('#paletteZoom').hidden,true);
pr('paletteButtons[0].button.onfocus();');
assert.equal(pe.get('#paletteZoomInfo').textContent,'Used in source map');
pr('paletteButtons[0].button.onblur();');
assert.equal(pe.get('#paletteZoom').hidden,true);
pr('paletteButtons[5].button.onfocus();');
pr("$('#paletteUsage').value='unused';$('#paletteUsage').onchange();");
assert.equal(pe.get('#paletteZoom').hidden,true); // filters discard stale previews
assert.equal(pe.get('#paletteGrid').children.length,255);
assert.equal(pr('choosePaletteTile(5)'),true);
assert.equal(pr('brush'),'stamp');
assert.equal(pr('mergeDioramaIni()'),pr('untouchedPalette'));
assert.equal(pr('configDirty'),false);
assert.equal(pr('stampTiles(-1,0)'),true);
assert.equal(pr("stampBucket(room,0).cells['-1,0'].id"),5);
pr('undo()');
assert.equal(pr('mergeDioramaIni()'),pr('untouchedPalette'));
pr("$('#paletteSource').value='1';$('#paletteSource').onchange();choosePaletteTile(9);");
assert.equal(pr('JSON.stringify(tileClipboard.cells[0].words)'),JSON.stringify([0x1001,0x1004,0x1003,0x1002]));
pr("$('#paletteSource').value='2';$('#paletteSource').onchange();");
assert.equal(pr('paletteSourceIndex'),1); // incompatible banks cannot become a source
assert.equal(pr('choosePaletteTile(-1)'),false);
pr(`$('#paletteSource').value='0';$('#paletteSource').onchange();choosePaletteTile(5);
  $('#paletteKind').value='character';$('#paletteUsage').value='all';$('#paletteKind').onchange();`);
assert.equal(pe.get('#paletteGrid').children.length,576);
pr("$('#paletteRow').value='3';$('#paletteRow').onchange();paletteButtons[1].button.onpointerenter();");
assert.equal(pe.get('#paletteZoomTitle').textContent,'Piece 001 · 8×8');
assert.equal(pe.get('#paletteZoomCanvas').width,8);
assert.deepEqual(Buffer.from(pe.get('#paletteZoomCanvas').getContext('2d').image.data),
  Buffer.from(pr('paletteButtons[1].button.children[0].getContext("2d").image.data')));
pr("$('#paletteGrid').listeners.scroll();");
assert.equal(pe.get('#paletteZoom').hidden,true);
pr("$('#paletteRow').value='3';$('#paletteQuarter2').onclick();choosePaletteCharacter(0x200);");
assert.equal(pr('paletteWords[2]'),0x0e00);
assert.equal(pr('paletteQuarter'),3);
assert.equal(pr('usePaletteComposite()'),true);
assert.equal(pr('tileClipboard.cells[0].words[2]'),0x0e00);
assert.equal(pr('mergeDioramaIni()'),pr('untouchedPalette'));
pr('stampTiles(-1,0);const composedIni=mergeDioramaIni();');
const composedReload=editor(paletteData);
composedReload.run(`loadIniText(${JSON.stringify(pr('composedIni'))},'composed.ini');setLayer(0);`);
assert.equal(composedReload.run("stampBucket(room,0).cells['-1,0'].words[2]"),0x0e00);
pr(`undo();selectOnlyTile(0,0);beginOp("asymmetric mask");editPixel(2,5);commitOp();applySelectionBand(0);
  const originalTile=displayedCell(room,0,L,0,0);
  const originalPixels=Array.from({length:256},(_,i)=>stampColor(L,originalTile,i%16,i>>4));`);
for(const axis of ['h','v']) {
  assert.equal(pr(`flipSelectedTiles('${axis}')`),true);
  assert.equal(pr(`(()=>{
    const tile=displayedCell(room,0,L,0,0);
    return originalPixels.every((color,i)=>stampColor(L,tile,
      ${axis==='h'?'15-i%16':'i%16'},${axis==='v'?'15-(i>>4)':'i>>4'})===color);
  })()`),true);
  assert.equal(pr(`pixelIsBlack(displayedCell(room,0,L,0,0).black,${axis==='h'?13:2},${axis==='v'?10:5})`),true);
  const transformed=pr("JSON.stringify(displayedCell(room,0,L,0,0))");
  pr('undo()');
  assert.equal(pr('JSON.stringify(displayedCell(room,0,L,0,0))'),pr('JSON.stringify(originalTile)'));
  pr('redo()');
  assert.equal(pr('JSON.stringify(displayedCell(room,0,L,0,0))'),transformed);
  pr('undo()');
}
pr(`choosePaletteTile(5);stampTiles(1,0);selectRectangle(0,0,1,0);
  const rangeSource=tileSelectionPositions().map(([x,y])=>cloneSceneryTile(displayedCell(room,0,L,x,y)));
  const beforeRangeMirror=mergeDioramaIni();`);
assert.equal(pr("flipSelectedTiles('h',true)"),true);
assert.equal(pr(`(()=>{
  for(let x=0;x<2;x++)for(let y=0;y<16;y++)for(let px=0;px<16;px++)
    if(stampColor(L,displayedCell(room,0,L,x,0),px,y)!==stampColor(L,rangeSource[1-x],15-px,y))return false;
  return true;
})()`),true);
assert.equal(pr('displayedCell(room,0,L,0,0).bands.every(b=>b===1)'),true);
assert.equal(pr('displayedCell(room,0,L,1,0).bands.every(b=>b===0)'),true);
pr('copyTiles();const frozenClip=JSON.stringify(tileClipboard.cells);');
assert.equal(pr("flipClipboard('h')"),true);
assert.equal(pr('brush'),'stamp');
assert.equal(pr('JSON.stringify(tileClipboard.cells)'),pr('JSON.stringify(rangeSource)'));
assert.equal(pr("flipClipboard('h')"),true);
assert.equal(pr('JSON.stringify(tileClipboard.cells)'),pr('frozenClip'));
pr('stampTiles(2,0);const mirroredIni=mergeDioramaIni();');
const mirroredReload=editor(paletteData);
mirroredReload.run(`loadIniText(${JSON.stringify(pr('mirroredIni'))},'mirror.ini');setLayer(0);`);
for(let x=0;x<4;x++)assert.deepEqual(
  JSON.parse(mirroredReload.run(`JSON.stringify(displayedCell(room,0,L,${x},0))`)),
  JSON.parse(pr(`JSON.stringify(displayedCell(room,0,L,${x},0))`)));
pr("$('#terrain').value='1';$('#terrain').onchange();");
assert.equal(pr('Object.keys(stampBucket(room,0).cells).length'),0);
assert.equal(pr("flipClipboard('h')"),false);
assert.equal(pr('paletteSourceIndex'),0);
pr("$('#terrain').value='0';$('#terrain').onchange();undo();undo();");
assert.equal(pr('mergeDioramaIni()'),pr('beforeRangeMirror'));
pr('deselect();selectCell(0,0);selectCell(2,0);const beforeSparseMirror=mergeDioramaIni();');
assert.equal(pr("flipSelectedTiles('h',true)"),false);
assert.equal(pr('mergeDioramaIni()'),pr('beforeSparseMirror'));
assert.equal(pr("flipSelectedTiles('v')"),true); // scattered flips are supported
pr("openTileMenu(0,0,10,10);$('#tileActionFlipH').onclick();");
assert.equal(pr('tileMenu.hidden'),true);
pr('openPixelInspector();');
assert.equal(pr('tilePalette.hidden'),true);
pr('openTilePalette();');
assert.equal(pr('pixelInspector.hidden'),true);
pr('paletteButtons[0].button.onfocus();');
pr("setMode('3d');");
assert.equal(pr('tilePalette.hidden'),true);
assert.equal(pe.get('#paletteZoom').hidden,true);
const cap=editor(paletteData),cr=cap.run;
cr(`for(let cell=0;cell<512;cell++)stampBucket(room,0).cells[
  (cell%32)+','+(cell>>5)]=blankTile();
  $('#edgeCount').value='1';expandEdge('x0');selectOnlyTile(-1,0);
  const beforeFlipCapacity=mergeDioramaIni(),undoCapacity=undoStack.length;`);
assert.equal(cr("flipSelectedTiles('h')"),true);
assert.equal(cr('Object.keys(stampBucket(room,0).cells).length'),513);
assert.equal(cr('undoStack.length'),cr('undoCapacity')+1);
cr('undo();');assert.equal(cr('mergeDioramaIni()'),cr('beforeFlipCapacity'));
const pixelCap=editor(paletteData),pcr=pixelCap.run;
pcr(`pixelBucket(room,0).byCoord={};
  for(let x=0;x<255;x++)pixelBucket(room,0).byCoord[x+',-1']='F'.repeat(64);
  selectOnlyTile(0,0);beginOp('last mask');editPixel(2,5);commitOp();
  selectRectangle(0,0,1,0);
  const beforeFlipPixels=JSON.stringify(stampBucket(room,0).cells);`);
assert.equal(pcr('regionalPixelCount(room,0)'),256);
assert.equal(pcr("flipSelectedTiles('h',true)"),false);
assert.equal(pcr('JSON.stringify(stampBucket(room,0).cells)'),pcr('beforeFlipPixels'));
const animatedData=structuredClone(paletteData);
animatedData.rooms[0].animation={target:16,stride:32,phases:2,cadence:1};
const animated=editor(animatedData),ar=animated.run;
ar('openTilePalette();paletteButtons[0].button.onpointerenter();const phaseThumb=paletteButtons[0].button.children[0].getContext("2d").image.data.slice();');
ar('setNativeFrame(1);');
assert.notDeepEqual(Buffer.from(ar('paletteButtons[0].button.children[0].getContext("2d").image.data')),
  Buffer.from(ar('phaseThumb')));
assert.equal(ar('paletteCache.endsWith(":1")'),true);
assert.equal(ar('paletteZoom.hidden'),false);
assert.deepEqual(Buffer.from(ar('$("#paletteZoomCanvas").getContext("2d").image.data')),
  Buffer.from(ar('paletteButtons[0].button.children[0].getContext("2d").image.data')));
ar('for(const callback of window.listeners.resize)callback();');
assert.equal(ar('paletteZoom.hidden'),true);
console.log('Loaded/unused palette, compatible sources, character composition, animated thumbnails, pixel-correct flips, range/clipboard mirroring, INI round trips and atomic limits passed');

/* A copied range carries its words and edits into a different compatible room.
 * Visiting incompatible rooms leaves the clipboard and project intact. */
{
  const data=structuredClone(paletteData),destination=data.rooms[1];
  const destinationMap=data.blobs.push(Buffer.alloc(512,9).toString('base64'))-1;
  const destinationDefs=Buffer.from(data.blobs[destination.bg[0].metatiles],'base64');
  destinationDefs.writeUInt16BE(0x4004,0);
  destination.bg[0]={...destination.bg[0],map:destinationMap,
    metatiles:data.blobs.push(destinationDefs.toString('base64'))-1};
  const otherPalette=Buffer.from(data.blobs[destination.palette],'base64');
  otherPalette.writeUInt16LE(0,65*2);
  data.rooms.push({...destination,map:5,palette:data.blobs.push(otherPalette.toString('base64'))-1});
  const {run:copy,elements:controls}=editor(data);
  const goTo=index=>copy(`$('#room').value='${index}';$('#room').onchange();`);
  copy(`selectOnlyTile(0,0);$('#pixelScope').value='cell';
    beginOp('source pixels');editPixel(3,5,'black');editPixel(8,4,'transparent');commitOp();
    applySelectionBand(0);selectRectangle(0,0,1,0);$('#copyTilesQuick').onclick();
    const sourceTiles=[displayedCell(room,0,L,0,0),displayedCell(room,0,L,1,0)];
    const sourceColors=sourceTiles.map(tile=>Array.from({length:256},(_,i)=>stampColor(L,tile,i%16,i>>4)));`);
  const beforePaste=copy('mergeDioramaIni()'),sourceSection=copy('roomSectionIni(room)');
  const historyBefore=copy('undoStack.length');
  for(const index of [2,3,4]) {
    goTo(index);
    copy('selectOnlyTile(4,2);openTileMenu(4,2,10,10);');
    assert.equal(controls.get('#selectionPaste').disabled,true);
    assert.equal(controls.get('#stampQuick').disabled,true);
    assert.equal(controls.get('#tileActionPaste').disabled,true);
    assert.equal(copy('stampTiles(4,2)'),false);
    assert.equal(copy('mergeDioramaIni()'),beforePaste);
    assert.equal(copy('undoStack.length'),historyBefore);
  }

  goTo(1);
  copy('openTileMenu(4,2,10,10);');
  assert.equal(copy('displayedCell(room,0,L,4,2).id'),9);
  assert.equal(controls.get('#selectionPaste').disabled,false);
  assert.equal(controls.get('#stampQuick').disabled,false);
  assert.equal(controls.get('#tileActionPaste').disabled,false);
  copy("$('#tileActionPaste').onclick();");
  assert.equal(copy(`[4,5].every((x,i)=>{
    const tile=displayedCell(room,0,L,x,2);
    return JSON.stringify(tile)===JSON.stringify(sourceTiles[i])&&
      sourceColors[i].every((color,p)=>stampColor(L,tile,p%16,p>>4)===color);
  })`),true);
  assert.equal(copy('roomSectionIni(DATA.rooms[0])'),sourceSection);
  assert.equal(copy('undoStack.length'),historyBefore+1);
  const pastedIni=copy('mergeDioramaIni()');
  assert.match(copy('roomSectionIni(room)'),/bg1-stamp[^\n]*cell:4,2/);
  copy('undo()');
  assert.equal(copy('mergeDioramaIni()'),beforePaste);
  copy('redo()');
  assert.equal(copy('mergeDioramaIni()'),pastedIni);
  copy(`loadIniText(${JSON.stringify(pastedIni)},'cross-room.ini');`);
  assert.equal(copy('mergeDioramaIni()'),pastedIni);
}
console.log('Cross-room copy and paste, graphics/palette/animation checks, undo and INI round trip passed');

/* Large rectangular copies, repeated placement, mirroring and regional export
 * must survive reload without losing cells beyond the old 512-record cap. */
const largeEditor=editor(paletteData),lg=largeEditor.run;
lg("$('#edgeCount').value='16';expandEdge('y1');selectRectangle(0,0,31,31);");
assert.equal(lg('copyTiles()'),true);
assert.equal(lg('tileClipboard.cells.length'),1024);
assert.equal(lg('stampTiles(0,0)'),true);
assert.equal(lg('stampTiles(32,0)'),true);
assert.equal(lg("flipSelectedTiles('h',true)"),true);
assert.equal(lg('Object.keys(stampBucket(room,0).cells).length'),2048);
const largeIni=lg('roomSectionIni(room)');
assert.equal((largeIni.match(/bg1-stamp/g)||[]).length,2048);
const largeReload=editor(paletteData);
largeReload.run(`loadIniText(${JSON.stringify(largeIni)},'large.ini');setLayer(0);`);
assert.equal(largeReload.run('Object.keys(stampBucket(room,0).cells).length'),2048);
assert.equal(largeReload.run('roomSectionIni(room)'),largeIni);
lg('undo();undo();');
assert.equal(lg('Object.keys(stampBucket(room,0).cells).length'),1024);
lg('redo();redo();');assert.equal(lg('roomSectionIni(room)'),largeIni);
console.log('1024-tile copies, 2048-tile patches, mirroring, undo/redo and regional INI reload passed');

/* Delete clears original/pasted artwork and removes added edge cells, rather
 * than revealing the ROM tile beneath a replacement. Masks cannot reappear. */
const deleteData=structuredClone(paletteData);
deleteData.rooms[0].terrainVariants[2]={...deleteData.rooms[0].terrainVariants[0],profile:2};
const deleteEditor=editor(deleteData),del=deleteEditor.run,de=deleteEditor.elements;
del(`pixelBucket(room,0).byId[0]='F'.repeat(64);
  pixelBucket(room,0).byCell[0]='8000'.repeat(16);
  selectOnlyTile(0,0);copyTiles();
  const deleteBefore=roomSectionIni(room),deleteWords=L.words.slice();
  const deleteNative=nativeFrameCanvas().getContext('2d').image.data.slice();
  const deleteHistory=undoStack.length;
  openTileMenu(0,0,50,50);`);
assert.equal(de.get('#tileActionDelete').disabled,false);
assert.equal(de.get('#tileActionDelete').textContent,'Delete tile');
del("$('#tileActionDelete').onclick();");
assert.equal(del('tileMenu.hidden'),true);
assert.equal(del("stampBucket(room,0).cells['0,0'].blank"),true);
assert.equal(del("Array.from({length:256},(_,i)=>stampColor(L,displayedCell(room,0,L,0,0),i%16,i>>4)).every(c=>c===null)"),true);
assert.equal(del('undoStack.length'),del('deleteHistory')+1);
assert.equal(del('tileClipboard.cells[0].blank'),undefined);
assert.deepEqual(Buffer.from(del('L.words.buffer')),Buffer.from(del('deleteWords.buffer')));
assert.deepEqual(Buffer.from(del("nativeFrameCanvas().getContext('2d').image.data")),Buffer.from(del('deleteNative')));
const deletedIni=del('roomSectionIni(room)');
assert.match(deletedIni,/bg1-stamp:us\+eu = cell:0,0 metatile:00 words:blank/);
assert.match(deletedIni,/cell:0,0 black:0{64}/);
del('undo();');assert.equal(del('roomSectionIni(room)'),del('deleteBefore'));
del('redo();');assert.equal(del('roomSectionIni(room)'),deletedIni);
const deletedReload=editor(deleteData);
deletedReload.run(`loadIniText(${JSON.stringify(deletedIni)},'deleted.ini');setLayer(0);`);
assert.equal(deletedReload.run("stampBucket(room,0).cells['0,0'].blank"),true);
assert.equal(deletedReload.run('stampColor(L,displayedCell(room,0,L,0,0),0,0)'),null);
deletedReload.run("$('#terrain').value='1';$('#terrain').onchange();");
assert.equal(deletedReload.run('Object.keys(stampBucket(room,0).cells).length'),0);
deletedReload.run("$('#terrain').value='2';$('#terrain').onchange();");
assert.equal(deletedReload.run("stampBucket(room,0).cells['0,0'].blank"),true);
del(`loadIniText('','delete-range.ini');setLayer(0);selectOnlyTile(0,0);copyTiles();
  stampTiles(-2,-1);stampTiles(1,0);selectRectangle(-2,-1,1,0);
  const deleteRangeBefore=roomSectionIni(room),deleteRangeHistory=undoStack.length;
  openTileMenu(1,0,50,50);`);
assert.equal(de.get('#tileActionDelete').textContent,'Delete selected tiles');
del("$('#tileActionDelete').onclick();");
assert.equal(del('Object.keys(stampBucket(room,0).cells).length'),2);
assert.equal(del("stampBucket(room,0).cells['-2,-1']"),undefined);
assert.equal(del("stampBucket(room,0).cells['1,0'].blank"),true);
assert.equal(del('sceneryBounds(room,0).x0'),0);
assert.equal(del('sceneryBounds(room,0).y0'),0);
assert.equal(del('mapBounds(room,0).x0'),-2); // keep the workspace for more edits
assert.equal(del('undoStack.length'),del('deleteRangeHistory')+1);
assert.equal(del('deleteSelectedTiles()'),false); // no new history for empty cells
assert.equal(del('undoStack.length'),del('deleteRangeHistory')+1);
del('undo();');assert.equal(del('roomSectionIni(room)'),del('deleteRangeBefore'));
del('deselect();openTileMenu(-100,-100,50,50);');
assert.equal(de.get('#tileActionDelete').disabled,true);
console.log('Delete original/pasted/edge tiles, transparent masks, shared terrain, elastic bounds, one-step undo and unchanged native art passed');

/* Transparency removes opaque source pixels, rather than merely restoring
 * them. Strokes, inheritance, copies and mirrored stamps must retain cutouts. */
const cutEditor=editor(deleteData),cut=cutEditor.run,cutElements=cutEditor.elements;
cut(`selectOnlyTile(0,0);$('#pixelScope').value='cell';
  const cutOriginal=roomSectionIni(room),cutHistory=undoStack.length;
  const cutNative=nativeFrameCanvas().getContext('2d').image.data.slice();
  const cutWords=L.words.slice();$('#pixelClear').onclick();`);
assert.notEqual(cut('pixelOriginal(L,0,0,0)'),null);
assert.equal(cutElements.get('#pixelClear').attributes['aria-pressed'],'true');
assert.equal(cutElements.get('#pixelBlack').attributes['aria-pressed'],'false');
const cutCanvas=cutElements.get('#pixelCanvas');
const cutPoint=x=>({clientX:x*14+4,clientY:4,button:0,pointerId:7,preventDefault(){}});
cutCanvas.listeners.pointerdown(cutPoint(0));
cutCanvas.listeners.pointermove(cutPoint(5));
cutCanvas.listeners.pointerup(cutPoint(5));
assert.equal(cut('undoStack.length'),cut('cutHistory')+1);
for(let x=0;x<=5;x++)assert.equal(cut(`stampColor(L,displayedCell(room,0,L,0,0),${x},0)`),null);
assert.equal(cut('pixelMaskAt(room,0,L,0)'), '0'.repeat(64));
assert.notEqual(cut('stampColor(L,displayedCell(room,0,L,0,0),6,0)'),null);
assert.equal(cut('pixelTransparencyAt(room,0,L,1)'), '0'.repeat(64));
cut(`const cutBlit=new Uint8ClampedArray(8*8*4),originalBlit=new Uint8ClampedArray(8*8*4);
  blitTile(L,L.words[0],cutBlit,8,0,0,null);
  blitTile(L,L.words[0],originalBlit,8,0,0,null,0,0,ZERO_PIXEL_MASK);`);
assert.equal(cut('cutBlit[3]'),0);assert.equal(cut('originalBlit[3]'),255);
assert.deepEqual(Buffer.from(cut("nativeFrameCanvas().getContext('2d').image.data")),Buffer.from(cut('cutNative')));
assert.deepEqual(Buffer.from(cut('L.words.buffer')),Buffer.from(cut('cutWords.buffer')));
const cutIni=cut('roomSectionIni(room)');
assert.match(cutIni,/bg1-pixels:us\+eu = cell:0,0 black:0{64} transparent:FC00[0-9A-F]{60}/);
cut('undo();');assert.equal(cut('roomSectionIni(room)'),cut('cutOriginal'));
cut('redo();');assert.equal(cut('roomSectionIni(room)'),cutIni);
cut("$('#pixelBlack').onclick();beginOp('black over cutout');editPixel(0,0);commitOp();");
assert.equal(cut('stampColor(L,displayedCell(room,0,L,0,0),0,0)'),0xff000000);
assert.equal(cut('pixelIsBlack(focusedTransparency(),0,0)'),false);
cut("$('#pixelRestore').onclick();beginOp('restore opaque pixel');editPixel(0,0);commitOp();");
assert.equal(cut('stampColor(L,displayedCell(room,0,L,0,0),0,0)'),cut('pixelOriginal(L,0,0,0)'));
cut('undo();undo();copyTiles();const cutClipboard=JSON.stringify(tileClipboard.cells);stampTiles(-1,0);');
assert.equal(cut('stampColor(L,displayedCell(room,0,L,-1,0),0,0)'),null);
assert.equal(cut("flipSelectedTiles('h')"),true);
for(let x=10;x<16;x++)assert.equal(cut(`stampColor(L,displayedCell(room,0,L,-1,0),${x},0)`),null);
assert.equal(cut('JSON.stringify(tileClipboard.cells)'),cut('cutClipboard'));
const cutStampedIni=cut('roomSectionIni(room)'),cutReload=editor(deleteData);
cutReload.run(`loadIniText(${JSON.stringify(cutStampedIni)},'cutouts.ini');setLayer(0);`);
assert.equal(cutReload.run('roomSectionIni(room)'),cutStampedIni);
assert.equal(cutReload.run('stampColor(L,displayedCell(room,0,L,-1,0),15,0)'),null);
cutReload.run("$('#terrain').value='2';$('#terrain').onchange();");
assert.equal(cutReload.run('stampColor(L,displayedCell(room,0,L,0,0),0,0)'),null);
cutReload.run("$('#terrain').value='1';$('#terrain').onchange();");
assert.equal(cutReload.run('pixelTransparencyAt(room,0,L,0)'), '0'.repeat(64));
cut(`loadIniText('','cutout-scope.ini');setLayer(0);selectOnlyTile(0,0);
  $('#pixelScope').value='id';$('#pixelClear').onclick();
  beginOp('cut metatile');editPixel(2,3);commitOp();`);
assert.equal(cut('pixelIsBlack(pixelTransparencyAt(room,0,L,1),2,3)'),true);
cut("$('#pixelScope').value='cell';$('#pixelRestore').onclick();beginOp('local restore');editPixel(2,3);commitOp();");
assert.equal(cut('pixelIsBlack(pixelTransparencyAt(room,0,L,0),2,3)'),false);
assert.equal(cut('pixelIsBlack(pixelTransparencyAt(room,0,L,1),2,3)'),true);
cut("pixelBulk('reset');");
assert.equal(cut('pixelIsBlack(pixelTransparencyAt(room,0,L,0),2,3)'),true);
cut("pixelBulk('transparent');");
assert.equal(cut('pixelIsBlack(pixelMaskAt(room,0,L,0),2,3)'),true);
assert.equal(cut('pixelIsBlack(pixelTransparencyAt(room,0,L,0),2,3)'),false);
cut('undo();selectRectangle(0,0,1,0);fillSelectedTransparency();');
assert.equal(cut('pixelIsBlack(pixelTransparencyAt(room,0,L,0),2,3)'),false);
assert.equal(cut('pixelIsBlack(pixelMaskAt(room,0,L,1),2,3)'),true);
cut(`loadIniText('','cutout-cap.ini');setLayer(0);selectOnlyTile(0,0);
  $('#pixelScope').value='cell';$('#pixelClear').onclick();
  for(let id=0;id<256;id++)pixelBucket(room,0).byId[id]=ZERO_PIXEL_MASK;
  const cutCapIni=roomSectionIni(room),cutCapHistory=undoStack.length;
  beginOp('over mask limit');editPixel(1,1);commitOp();`);
assert.equal(cut('roomSectionIni(room)'),cut('cutCapIni'));
assert.equal(cut('undoStack.length'),cut('cutCapHistory'));
console.log('Transparent pixel strokes, opaque cutouts, native isolation, black/restore brushes, cell/metatile scope, fill, copy/mirror, regional export/reload and atomic limits passed');

/* Reset clears every tile-local edit, including blank deletion overrides,
 * while preserving unselected scenery and sharing only identical terrain. */
const resetEditor=editor(deleteData),rst=resetEditor.run,resetElements=resetEditor.elements;
rst(`selectOnlyTile(0,0);copyTiles();stampTiles(-2,-1);stampTiles(1,0);
  flipSelectedTiles('h');selectOnlyTile(2,0);deleteSelectedTiles();
  stampBucket(room,0).cells['-2,0']={...blankTile(),black:'F'.repeat(64)};
  stampTiles(3,0);bucket(room,0).byCell[0]=0;
  pixelBucket(room,0).byCell[0]=pixelMaskSet(ZERO_PIXEL_MASK,2,3,true);
  pixelBucket(room,0).transparent.byCell[0]=pixelMaskSet(ZERO_PIXEL_MASK,4,5,true);
  pixelBucket(room,0).byCoord={'-2,-1':'F'.repeat(64)};
  pixelBucket(room,0).transparent.byCoord['-2,-1']=ZERO_PIXEL_MASK;
  const resetUnselected=JSON.stringify(displayedCell(room,0,L,3,0));
  selectRectangle(-2,-1,2,0);
  const resetBefore=roomSectionIni(room),resetBeforeMasks=JSON.stringify(pixelBucket(room,0));
  const resetHistory=undoStack.length,resetClipboard=JSON.stringify(tileClipboard);
  const resetNative=nativeFrameCanvas().getContext('2d').image.data.slice();
  const resetWords=L.words.slice();openTileMenu(1,0,50,50);`);
assert.equal(resetElements.get('#tileActionReset').disabled,false);
assert.equal(resetElements.get('#tileActionReset').textContent,'Reset selected tiles to default');
rst("$('#tileActionReset').onclick();");
assert.equal(rst('tileMenu.hidden'),true);
assert.equal(rst('undoStack.length'),rst('resetHistory')+1);
assert.equal(rst('tileSelectionPositions().length'),10);
assert.equal(rst('selectedCells.size'),3);
assert.equal(rst("Object.keys(stampBucket(room,0).cells).join(',')"),'3,0');
for(let x=0;x<3;x++) {
  assert.equal(rst(`displayedCell(room,0,L,${x},0).black`),'0'.repeat(64));
  assert.equal(rst(`displayedCell(room,0,L,${x},0).transparent`),'0'.repeat(64));
  assert.equal(rst(`displayedCell(room,0,L,${x},0).bands.every((b,q)=>b===authenticBand(displayedCell(room,0,L,${x},0).words[q]))`),true);
  assert.equal(rst(`(()=>{for(let y=0;y<16;y++)for(let px=0;px<16;px++)
    if(stampColor(L,displayedCell(room,0,L,${x},0),px,y)!==pixelOriginal(L,${x},px,y))return false;return true;})()`),true);
}
assert.equal(rst('Object.keys(pixelBucket(room,0).byCoord).length'),0);
assert.equal(rst('Object.keys(pixelBucket(room,0).transparent.byCoord).length'),0);
assert.equal(rst('Object.keys(bucket(room,0).byCell).length'),0);
assert.equal(rst('sceneryBounds(room,0).x0'),0);assert.equal(rst('mapBounds(room,0).x0'),-2);
assert.equal(rst('JSON.stringify(displayedCell(room,0,L,3,0))'),rst('resetUnselected'));
assert.equal(rst('JSON.stringify(tileClipboard)'),rst('resetClipboard'));
assert.deepEqual(Buffer.from(rst("nativeFrameCanvas().getContext('2d').image.data")),Buffer.from(rst('resetNative')));
assert.deepEqual(Buffer.from(rst('L.words.buffer')),Buffer.from(rst('resetWords.buffer')));
const resetIni=rst('roomSectionIni(room)');
assert.equal(rst('resetSelectedTiles()'),false);
assert.equal(rst('undoStack.length'),rst('resetHistory')+1);
rst('undo();');assert.equal(rst('roomSectionIni(room)'),rst('resetBefore'));
assert.equal(rst('JSON.stringify(pixelBucket(room,0))'),rst('resetBeforeMasks'));
assert.equal(rst('selectedStampKeys.has("1,0")'),true);
rst('redo();');assert.equal(rst('roomSectionIni(room)'),resetIni);
const resetReload=editor(deleteData);
resetReload.run(`loadIniText(${JSON.stringify(resetIni)},'reset.ini');setLayer(0);`);
assert.equal(resetReload.run('roomSectionIni(room)'),resetIni);
assert.equal(resetReload.run("stampBucket(room,0).cells['1,0']"),undefined);
rst('selectOnlyTile(3,0);openTileMenu(3,0,50,50);');
assert.equal(resetElements.get('#tileActionReset').textContent,'Reset tile to default');
rst('deselect();openTileMenu(-100,-100,50,50);');
assert.equal(resetElements.get('#tileActionReset').disabled,true);

/* Local reset overrides inherited rules for just that tile. Mixed original
 * quadrant bands need a frozen original tile; uniform bands need only a cell. */
const uniformReset=editor(fixture()),sreset=uniformReset.run;
sreset(`loadIniText('','reset-shared.ini');setLayer(0);
  bucket(room,0).byId[0]=0;pixelBucket(room,0).byId[0]=pixelMaskSet(ZERO_PIXEL_MASK,2,3,true);
  pixelBucket(room,0).transparent.byId[0]=pixelMaskSet(ZERO_PIXEL_MASK,4,5,true);
  const sharedUnselected=JSON.stringify(displayedCell(room,0,L,1,0));
  const sharedBefore=roomSectionIni(room);selectOnlyTile(0,0);
  const sharedResetHistory=undoStack.length;resetSelectedTiles();`);
assert.equal(sreset('undoStack.length'),sreset('sharedResetHistory')+1);
assert.equal(sreset('JSON.stringify(displayedCell(room,0,L,1,0))'),sreset('sharedUnselected'));
assert.equal(sreset('displayedCell(room,0,L,0,0).bands.join(",")'),sreset('Array.from({length:4},(_,q)=>authenticBand(L.words[(q>>1)*L.tilesW+(q&1)])).join(",")'));
assert.equal(sreset('pixelMaskAt(room,0,L,0)'),'0'.repeat(64));
assert.equal(sreset('pixelTransparencyAt(room,0,L,0)'),'0'.repeat(64));
assert.equal(sreset('selectedCells.has(0)'),true);
const sharedResetIni=sreset('roomSectionIni(room)');
assert.equal(sreset('resetSelectedTiles()'),false);
const sharedResetReload=editor(fixture());
sharedResetReload.run(`loadIniText(${JSON.stringify(sharedResetIni)},'reset-local.ini');setLayer(0);`);
assert.equal(sharedResetReload.run('roomSectionIni(room)'),sharedResetIni);
sreset('undo();');assert.equal(sreset('roomSectionIni(room)'),sreset('sharedBefore'));
sreset(`redo();selectOnlyTile(1,0);copyTiles();stampTiles(-1,0);
  const resetSharedEdge=JSON.stringify(displayedCell(room,0,L,-1,0));
  selectRectangle(0,0,L.cellsW-1,L.cellsH-1);resetSelectedTiles();`);
assert.equal(sreset('Object.keys(bucket(room,0).byId).length'),0);
assert.equal(sreset('Object.keys(pixelBucket(room,0).byId).length'),0);
assert.equal(sreset('Object.keys(pixelBucket(room,0).transparent.byId).length'),0);
assert.equal(sreset('Object.keys(pixelBucket(room,0).byCell).length'),0);
assert.equal(sreset('Object.keys(bucket(room,0).byCell).length'),0);
assert.equal(sreset('Object.keys(stampBucket(room,0).cells).length'),1);
assert.equal(sreset('regionalPixelCount(room,0)'),1);
assert.equal(sreset('JSON.stringify(displayedCell(room,0,L,-1,0))'),sreset('resetSharedEdge'));
sreset(`loadIniText('','reset-limit.ini');setLayer(0);
  for(let id=0;id<256;id++)pixelBucket(room,0).byId[id]=id===0?'F'.repeat(64):ZERO_PIXEL_MASK;
  selectOnlyTile(0,0);const resetLimitIni=roomSectionIni(room),resetLimitHistory=undoStack.length;`);
assert.equal(sreset('resetSelectedTiles()'),false);
assert.equal(sreset('roomSectionIni(room)'),sreset('resetLimitIni'));
assert.equal(sreset('undoStack.length'),sreset('resetLimitHistory'));
sreset('selectRectangle(0,0,L.cellsW-1,L.cellsH-1);');
assert.equal(sreset('resetSelectedTiles()'),true);
assert.equal(sreset('regionalPixelCount(room,0)'),255);

const mixedReset=editor(fixture()),mreset=mixedReset.run;
mreset(`$('#terrain').value='2';$('#terrain').onchange();
  bucket(room,0).byId[0]=0;pixelBucket(room,0).byId[0]='F'.repeat(64);
  selectOnlyTile(0,0);const mixedBefore=roomSectionIni(room);resetSelectedTiles();`);
assert.equal(mreset('selectedCells.has(0)'),false);
assert.equal(mreset('selectedStampKeys.has("0,0")'),true);
assert.equal(mreset('displayedCell(room,0,L,0,0).bands.join(",")'),'2,1,1,1');
assert.equal(mreset('displayedCell(room,0,L,0,0).black'),'0'.repeat(64));
assert.equal(mreset('displayedCell(room,0,L,1,0).bands.join(",")'),'0,0,0,0');
const mixedResetIni=mreset('roomSectionIni(room)');
assert.equal(mreset('resetSelectedTiles()'),false);
mreset("$('#terrain').value='0';$('#terrain').onchange();undo();");
assert.equal(mreset('room.terrainProfile'),2);assert.equal(mreset('roomSectionIni(room)'),mreset('mixedBefore'));
mreset('redo();');assert.equal(mreset('roomSectionIni(room)'),mixedResetIni);
const mixedReload=editor(fixture());mixedReload.run(`loadIniText(${JSON.stringify(mixedResetIni)},'mixed-reset.ini');$('#terrain').value='2';$('#terrain').onchange();`);
assert.equal(mixedReload.run('displayedCell(room,0,L,0,0).bands.join(",")'),'2,1,1,1');
assert.equal(mixedReload.run('displayedCell(room,0,L,0,0).black'),'0'.repeat(64));
mixedReload.run("$('#terrain').value='0';$('#terrain').onchange();");
assert.equal(mixedReload.run('Object.keys(stampBucket(room,0).cells).length'),0);
console.log('Bulk/single default reset restores original art/bands/pixels, removes additions/masks, preserves other tiles, clipboard and native art, survives regional reload, and undoes in one step');

/* Whole-BG reset must clear loaded and unsaved edits across terrain families,
 * including camera refinements, without touching the other BG or effects. */
{
const data=fixture();data.rooms.push({...data.rooms[0],section:'completion'});
const ini=[
  '# Preserve unrelated configuration', '[layers:01:01]',
  'bg1 = z:0.4 bow:0.2', 'bg1hi = alpha:190', 'bg2 = z:0.7 transparent:black',
  'bg2hi = order:8', 'bg1-virtual = z:0.1', 'bg2-virtual = alpha:160',
  'bg1-policy = edge:world', 'bg2-policy = edge:repeat',
  'scenery-grade = strength:0.3 saturation:1.2 shadows:445566 highlights:ffeebb',
  'framing:us+jp+eu = x:2 y:3', 'backdrop = source:rom-02-01-bg2', 'obj2 = z:0.9',
  '[layers:01:01:camera:0]', '# Camera comment stays',
  'bg1 = z:0.6', 'bg2 = z:0.8', 'bg2-virtual = z:0.2', 'obj2 = z:0.8',
  '[layers:01:02]', 'bg2 = z:0.5', '[layers:01:01:completion]', 'bg2 = z:0.3', ''
].join('\r\n');
const fullReset=editor(data,{ini}),br=fullReset.run;
br(`for(const bg of [0,1])for(const family of editFamilies(room,bg)) {
    const r=family.room,layer=decodeLayer(r,bg),s=stampBucket(r,bg),p=pixelBucket(r,bg);
    s.cells['-2,-1']=paletteTile(layer,0);s.cells['0,0']=blankTile();
    s.bounds={x0:-2,y0:-1,x1:34,y1:18};
    bucket(r,bg).byId[0]=0;bucket(r,bg).byCell[1]=2;
    p.byId[0]='F'.repeat(64);p.byCell[1]='F'.repeat(64);
    p.byCoord={'-1,0':'F'.repeat(64)};p.transparent.byCell[2]='F'.repeat(64);
    p.transparent.byId[1]='F'.repeat(64);p.transparent.byCoord['-1,1']='F'.repeat(64);
  }
  markEditorChanged();captureEditorSavepoint();setLayer(1);
  const bg1Before=JSON.stringify(editFamilies(room,0).map(f=>{
    const key=keyOf(f.room,0);return [store[key],pixelStore[key],stampStore[key]];
  }));
  const resetAllBefore=mergeDioramaIni(),resetSourceBefore=sourceIniText,resetEffects=EffectEditor.text();
  const otherRoomBefore=roomSectionIni(DATA.rooms[1]),completionBefore=roomSectionIni(DATA.rooms[2]);`);
assert.equal(br('ProjectEditor.dirty()'),false);
assert.equal(br("$('#resetBackground').onclick()"),true);
assert.equal(br('undoStack.length'),1);
assert.equal(br('roomIniLines(room).some(line=>/^bg2(?:hi|[- :=])/.test(line))'),false);
assert.equal(br('sourceIniText.includes("bg2 = z:0.8")'),false,'camera-local geometry is cleared');
assert.equal(br('sourceIniText.includes("bg1 = z:0.6")'),true);
assert.equal(br('JSON.stringify(mapBounds(room,1,L))'),'{"x0":0,"y0":0,"x1":32,"y1":16}');
assert.equal(br('JSON.stringify(editFamilies(room,0).map(f=>{const key=keyOf(f.room,0);return [store[key],pixelStore[key],stampStore[key]];}))'),br('bg1Before'));
assert.equal(br('roomSectionIni(DATA.rooms[1])'),br('otherRoomBefore'));
assert.equal(br('roomSectionIni(DATA.rooms[2])'),br('completionBefore'));
assert.equal(br('EffectEditor.text()'),br('resetEffects'));
assert.equal(br('ProjectEditor.dirty()'),true);
br('const bg2ResetIni=mergeDioramaIni();');
assert.equal(br("$('#resetBackground').onclick()"),false,'repeating reset is a no-op');
assert.equal(br('undoStack.length'),1);
br("setLayer(0);$('#resetBackground').onclick();");
assert.equal(br('undoStack.length'),2,'resetting a second BG is independent');
assert.equal(br('roomIniLines(room).length'),0);
assert.equal(br('editFamilies(room,0).every(f=>Object.keys(stampBucket(f.room,0).cells).length===0)'),true);
assert.equal(br('roomConfig(room).grade'),undefined);
assert.equal(br('Object.keys(pixelBucket(room,0).transparent.byCoord).length'),0);
br('const nativeIni=mergeDioramaIni();');
const resetReload=editor(data,{ini:br('nativeIni')});
assert.equal(resetReload.run('roomIniLines(room).length'),0,'export/reload cannot resurrect edits');
assert.equal(resetReload.run('EffectEditor.text()'),br('resetEffects'));
br("$('#room').value='1';$('#room').onchange();undo();");
assert.equal(br('room.map'),1);
assert.equal(br('bgIndex'),0);
assert.equal(br('mergeDioramaIni()'),br('bg2ResetIni'));
br('undo();');
assert.equal(br('bgIndex'),1);
assert.equal(br('mergeDioramaIni()'),br('resetAllBefore'));
assert.equal(br('sourceIniText'),br('resetSourceBefore'),'undo restores CRLF and exact scoped records');
assert.equal(br('ProjectEditor.dirty()'),false);
br('redo();redo();');
assert.equal(br('mergeDioramaIni()'),br('nativeIni'));

// A reset limited to a camera refinement must still mark the project dirty.
const scoped=editor(fixture(),{ini:'[layers:01:01:camera:0]\nbg2 = z:0.7\n'});
scoped.run("setLayer(1);$('#resetBackground').onclick();");
assert.equal(scoped.run('ProjectEditor.dirty()'),true);
scoped.run('undo();');assert.equal(scoped.run('ProjectEditor.dirty()'),false);
console.log('Whole-background reset: regions, masks, geometry/policy, scoped INI, save/reload, independent BGs and undo/redo passed');
}

/* Explicit Mirror buttons/menu reverse tile order AND artwork, while Flip
 * stays in-place. A signed 3x3 selection also catches row/column confusion. */
const orderEditor=editor(paletteData),orr=orderEditor.run,oe=orderEditor.elements;
orr(`for(let row=0;row<3;row++)for(let col=0;col<3;col++) {
  const id=row*3+col+1,words=Array.from({length:4},(_,q)=>
    ((id+q)%4+1)|((id%8)<<10)|((q&1)?0x4000:0));
  stampBucket(room,0).cells[(col-2)+','+(row-1)]={id,words,
    bands:[0,1,2,1],black:pixelMaskSet(ZERO_PIXEL_MASK,id,id+1,true)};
}
selectRectangle(-2,-1,0,1);
const orderSource=tileSelectionPositions().map(([x,y])=>cloneSceneryTile(displayedCell(room,0,L,x,y)));
const orderIni=mergeDioramaIni(),orderUndo=undoStack.length;`);
assert.equal(oe.get('#mirrorSelectedH').disabled,false);
assert.equal(oe.get('#mirrorSelectedV').disabled,false);
for(const axis of ['h','v']) {
  if(axis==='h')oe.get('#mirrorSelectedH').onclick();
  else orr("openTileMenu(-2,-1,10,10);$('#tileActionMirrorV').onclick();");
  const expected=axis==='h'?[3,2,1,6,5,4,9,8,7]:[7,8,9,4,5,6,1,2,3];
  assert.equal(orr('JSON.stringify(tileSelectionPositions().map(([x,y])=>displayedCell(room,0,L,x,y).id))'),
    JSON.stringify(expected));
  assert.equal(orr(`(()=>{
    for(let row=0;row<3;row++)for(let col=0;col<3;col++) {
      const from=orderSource[(${axis==='v'?'2-row':'row'})*3+(${axis==='h'?'2-col':'col'})];
      const to=displayedCell(room,0,L,col-2,row-1);
      for(let y=0;y<16;y++)for(let x=0;x<16;x++)
        if(stampColor(L,to,x,y)!==stampColor(L,from,
          ${axis==='h'?'15-x':'x'},${axis==='v'?'15-y':'y'}))return false;
    }
    return true;
  })()`),true);
  assert.equal(orr('undoStack.length'),orr('orderUndo')+1);
  const mirrorOrderIni=orr('mergeDioramaIni()');
  orr('undo()');assert.equal(orr('mergeDioramaIni()'),orr('orderIni'));
  orr('redo()');assert.equal(orr('mergeDioramaIni()'),mirrorOrderIni);
  orr('undo()');
}
orr("$('#flipSelectedH').onclick();");
assert.equal(orr('JSON.stringify(tileSelectionPositions().map(([x,y])=>displayedCell(room,0,L,x,y).id))'),
  JSON.stringify([1,2,3,4,5,6,7,8,9]));
orr("undo();selectRectangle(-2,-1,0,-1);copyTiles();$('#flipClipboardH').onclick();");
assert.equal(orr('JSON.stringify(tileClipboard.cells.map(c=>c.id))'),'[3,2,1]');
orr('deselect();selectCell(-2,-1);selectCell(0,-1);refreshSelectionControls();');
assert.equal(oe.get('#mirrorSelectedH').disabled,true);
assert.equal(oe.get('#mirrorSelectedV').disabled,true);
assert.equal(oe.get('#flipSelectedH').disabled,false);
orr('openTileMenu(-2,-1,10,10);');
assert.equal(oe.get('#tileActionMirrorH').disabled,true);
assert.equal(oe.get('#tileActionMirrorV').disabled,true);
assert.equal(oe.get('#tileActionFlipH').disabled,false);
console.log('Explicit horizontal/vertical range mirroring reverses ABC to flipped CBA, keeps Flip in-place, and preserves signed coordinates, clipboard order and undo');

/* Coverage consumes the C renderer's result. Workspace changes remain
 * independent of painted scenery; no renderer means no guessed recommendation. */
const coverageData=fixture();
for(const r of coverageData.rooms) {
  r.bg=r.bg.map(bg=>({...bg,pagesWide:1}));
  r.terrainVariants=r.terrainVariants.map(v=>({...v,bg1:{...v.bg1,pagesWide:1}}));
}
const coverageView={aspect:'16:10',pixelAspect:'square',distance:3.25,
  tiltX:0,tiltY:0,cameraMode:'dynamic',source:'settings.ini'};
const covEditor=editor(coverageData,{view:coverageView}),cv=covEditor.run,ce=covEditor.elements;
assert.equal(cv('currentCoveragePlan()'),null);
assert.equal(ce.get('#coverageAddSpace').disabled,true);
cv(`let measured={x:0,y:0,minX:0,maxX:0,maxY:31,rect:{x:-128,y:-32,w:512,h:320},fill:0};
  SharedRoomPreview.measure=()=>measured;refreshNativeCameraControls();`);
assert.equal(cv('JSON.stringify(currentCoveragePlan().missing)'),'{"left":8,"right":8,"top":2,"bottom":2}');
cv('const coverageBefore=mergeDioramaIni(),coverageBeforeUndo=undoStack.length;');
assert.equal(cv('addCoverageSpace()'),true);
assert.equal(cv('undoStack.length'),cv('coverageBeforeUndo')+1);
assert.equal(cv('currentCoveragePlan().fits'),false);
assert.equal(cv('coverageFits(currentCoveragePlan().spaceMissing)'),true);
assert.equal(cv('Object.keys(stampBucket(room,0).cells).length'),0);
cv('undo()');assert.equal(cv('JSON.stringify(mapBounds(room,0))'),'{"x0":0,"y0":0,"x1":16,"y1":16}');
cv('redo();tileClipboard={key:keyOf(room,0),w:1,h:1,cells:[blankTile()]};stampTiles(-8,-2);stampTiles(23,17);');
assert.equal(cv('currentCoveragePlan().fits'),true);
cv('ctx.strokes=[];drawCoverageGuide();');
assert.equal(cv('ctx.strokes.length'),0,'coverage overlays start hidden for artwork editing');
cv("$('#coverageQuick').onclick();ctx.strokes=[];drawCoverageGuide();");
assert.equal(cv('ctx.strokes[0].color'),'#76d19c');
cv("$('#coverageAspect').value=String(16/9);$('#coverageAspect').onchange();");
assert.equal(cv("$('#sharedAspect').value"),String(16/9));
cv('measured={...measured,x:120,minX:120,maxX:152};setNativeCamera("x",1000);');
assert.equal(cv('nativeCamera.x'),120,'shared policy owns preview travel');
assert.equal(ce.get('#nativeCameraX').max,'152');
cv('measured={...measured,fill:2};refreshCoverageControls();');
assert.match(ce.get('#coverageSummary').textContent,/engine fills/);
assert.equal(cv('addCoverageSpace()'),false,'skybox coverage does not require painting');
cv('measured={...measured,fill:1};refreshCoverageControls();');
assert.match(ce.get('#coverageMissing').textContent,/background policy/);
console.log('Runtime coverage transport, optional border extensions, workspace/paint distinction, camera bounds and skybox/policy guidance passed');

if(process.argv[3]) {
  const cameras=JSON.parse(fs.readFileSync(process.argv[3],'utf8'));
  for(const camera of cameras)for(const x of [0,1])for(const y of [0,1]) {
    const matrix=camera.matrix;
    const p=Array.from(cv(`unprojectToPlane(${JSON.stringify(matrix)},${x},${y},${camera.depth},1,1)`));
    const clipX=matrix[0]*p[0]+matrix[4]*p[1]+matrix[8]*camera.depth+matrix[12];
    const clipY=matrix[1]*p[0]+matrix[5]*p[1]+matrix[9]*camera.depth+matrix[13];
    const clipW=matrix[3]*p[0]+matrix[7]*p[1]+matrix[11]*camera.depth+matrix[15];
    assert.ok(Math.abs((clipX/clipW+1)/2-x)<1e-6);
    assert.ok(Math.abs((1-clipY/clipW)/2-y)<1e-6);
  }
}

if (process.argv[2]) {
  const html = fs.readFileSync(process.argv[2], 'utf8');
  const match = html.match(/window\.__ACTION_BG__=(.*);<\/script>/);
  assert.ok(match, 'Built HTML must embed its room data');
  const data = JSON.parse(match[1]);
  const view=JSON.parse(html.match(/window\.__ACTION_VIEW__=(.*?);(?:window\.__ACTION_PREVIEW_WASM__|<\/script>)/)[1]);
  const ini=JSON.parse(html.match(/window\.__DIORAMA_LAYERS__=(.*?);window\.__DIORAMA_LAYERS_NAME__/)[1]);
  assert.equal(data.rooms.length, 50);
  assert.equal(data.terrainProfiles.length, 3);
  const actual = editor(data);
  const sharing=actual.run(`DATA.rooms.map(r=>({group:r.group,map:r.map,
    bg1:editFamilies(r,0).map(f=>f.mask),bg2:editFamilies(r,1).map(f=>f.mask)}))`);
  assert.ok(sharing.every(r=>r.bg2.length===1&&r.bg2[0]===7));
  console.log(`Regional BG1 sharing: ${sharing.filter(r=>r.bg1.length===1).length} fully shared, `
    +`${sharing.filter(r=>r.bg1.length===2).length} with two layouts, `
    +`${sharing.filter(r=>r.bg1.length===3).length} with three layouts; all BG2 shared`);
  console.log('Kassandora 3:4 terrain masks:', sharing.find(r=>r.group===3&&r.map===4).bg1);
  let verified = 0;
  for (let index = 0; index < data.rooms.length; index++) {
    assert.equal(data.rooms[index].terrainVariants.length, 3);
    for (const profile of data.terrainProfiles) {
      assert.equal(actual.run(`verifyRoomNativeGolden(terrainRoom(DATA.rooms[${index}],
        ${profile.profile}))`), true, `Native parity: room ${index}, ${profile.label}`);
      verified++;
    }
  }
  assert.equal(actual.run('nativeGoldenStatus.size'), 150);
  const bloodpool=data.rooms.findIndex(r=>r.group===2&&r.map===8);
  assert.ok(bloodpool>=0);
  const savedCoverage=editor(data,{view,ini});
  savedCoverage.run(`$('#room').value='${bloodpool}';$('#room').onchange();`);
  assert.equal(savedCoverage.run('framingPixelAspect'),view.pixelAspect);
  assert.equal(savedCoverage.run('framingDistance'),view.distance);
  assert.equal(savedCoverage.run('currentCoveragePlan()'),null,'no fallback estimate in non-WASM unit host');
  actual.run(`$('#room').value='${bloodpool}';$('#room').onchange();openTilePalette();
    const bloodpoolEntries=paletteEntries(L,'metatile');
    const unusedArtwork=bloodpoolEntries.find(({id,used})=>!used&&
      Array.from({length:256},(_,i)=>stampOriginal(L,paletteTile(L,id),i%16,i>>4)).some(c=>c!==null));`);
  assert.equal(actual.run('bloodpoolEntries.length'),256);
  assert.ok(actual.run('unusedArtwork'), 'Bloodpool 2:8 must expose unused artwork');
  actual.run('choosePaletteTile(unusedArtwork.id);const bpSource=cloneSceneryTile(tileClipboard.cells[0]);flipClipboard("h");');
  assert.equal(actual.run(`Array.from({length:256},(_,i)=>i).every(i=>
    stampColor(L,bpSource,i%16,i>>4)===stampColor(L,tileClipboard.cells[0],15-i%16,i>>4))`),true);
  actual.run('stampTiles(-1,0);const bpTileIni=mergeDioramaIni();');
  const bloodpoolReload=editor(data);
  bloodpoolReload.run(`loadIniText(${JSON.stringify(actual.run('bpTileIni'))},'bloodpool-tiles.ini');
    $('#room').value='${bloodpool}';$('#room').onchange();`);
  assert.deepEqual(JSON.parse(bloodpoolReload.run("JSON.stringify(stampBucket(room,0).cells['-1,0'])")),
    JSON.parse(actual.run("JSON.stringify(stampBucket(room,0).cells['-1,0'])")));
  console.log('Bloodpool 2:8: unused artwork, pixel-correct stamp mirroring and exported reload passed');
  const kassandora=data.rooms.findIndex(r=>r.group===3&&r.map===4);
  assert.ok(kassandora>=0);
  actual.run(`$('#room').value='${kassandora}'; $('#room').onchange(); actor.show=false;
    let partialCell=null;
    for(let cy=0;cy<L.cellsH&&!partialCell;cy++)for(let cx=0;cx<Math.min(L.cellsW,64)&&!partialCell;cx++) {
      const cell=cy*L.cellsW+cx;
      let transparent=0,opaque=0,first=null;
      for(let y=1;y<16;y++)for(let x=0;x<16;x++) {
        if(pixelOriginal(L,cell,x,y)===null){transparent++;first??={cx,cy,x,y};}
        else opaque++;
      }
      if(transparent>1&&opaque>0)partialCell=first;
    }
  `);
  assert.ok(actual.run('partialCell'), 'Kassandora 3:4 must have a partially transparent tile');
  actual.run(`setNativeCamera('x',Math.max(0,Math.min(partialCell.cx*16-32,L.w-256)));
    setNativeCamera('y',Math.max(0,Math.min(partialCell.cy*16-32,L.h-224)));
    const originalNative=nativeFrameCanvas().getContext('2d').image.data.slice();
    const originalBands=nativeBandSurfaces().images;
    selectCell(partialCell.cx,partialCell.cy); $('#pixelScope').value='cell';
    beginOp('partial black'); editPixel(partialCell.x,partialCell.y); commitOp();`);
  assert.deepEqual(Buffer.from(actual.run("nativeFrameCanvas().getContext('2d').image.data")),
    Buffer.from(actual.run('originalNative')));
  assert.equal(actual.run(`(()=>{
    const edited=nativeBandSurfaces().images;let changed=0;
    for(let bg=0;bg<2;bg++)for(let band=0;band<3;band++)
      for(let offset=0;offset<edited[bg][band].data.length;offset+=4) {
        const before=originalBands[bg][band].data,after=edited[bg][band].data;
        if(before[offset+3]!==after[offset+3]) {
          changed++;if(after[offset]||after[offset+1]||after[offset+2]||after[offset+3]!==255)
            throw new Error('Pixel must become opaque black');
        }
      }
    return changed;
  })()`),1);
  console.log('Kassandora 3:4: one transparent pixel becomes black, remaining art and native frame preserved');
  actual.run(`selectRectangle(partialCell.cx,partialCell.cy,
    Math.min(L.cellsW-1,partialCell.cx+1),Math.min(L.cellsH-1,partialCell.cy+1));
    const beforeRangeFill=[...selectedCells].map(cell=>({cell,
      mask:pixelMaskAt(room,0,L,cell)}));`);
  assert.equal(actual.run('fillSelectedTransparency()'),true);
  assert.equal(actual.run(`beforeRangeFill.every(({cell,mask})=>{
    const filled=pixelMaskAt(room,0,L,cell);
    for(let y=0;y<16;y++)for(let x=0;x<16;x++) {
      const expected=pixelOriginal(L,cell,x,y)===null||pixelIsBlack(mask,x,y);
      if(pixelIsBlack(filled,x,y)!==expected)return false;
    }
    return true;
  })`),true);
  assert.deepEqual(Buffer.from(actual.run("nativeFrameCanvas().getContext('2d').image.data")),
    Buffer.from(actual.run('originalNative')));
  console.log('Kassandora 3:4: range transparency fill preserves opaque artwork and native frame');
  console.log(`${verified} exported room/terrain C/JavaScript golden frames passed`);
  const embeddedWasm=html.match(/window\.__ACTION_PREVIEW_WASM__=("[A-Za-z0-9+/=]*");/);
  const wasm=embeddedWasm&&JSON.parse(embeddedWasm[1]);
  if(wasm){
    await actual.run(`SharedActionPreview.initialize(B64(${JSON.stringify(wasm)}))`);
    assert.equal(actual.run('SharedActionPreview.ready'),true);
    actual.run(`tint=false;const sharedCanvas=SharedActionPreview.canvas();drawNative2d();`);
    assert.match(actual.elements.get('#sharedPreviewStatus').textContent,/WASM baseline ready/);
    assert.deepEqual(Buffer.from(actual.run('sharedCanvas.getContext("2d").image.data')),
      Buffer.from(actual.run('nativeFrameCanvas().getContext("2d").image.data')));
    assert.equal(actual.run('sharedCanvas===SharedActionPreview.canvas()'),true,'retained frame cache');
    actual.run('nativeFrame=83;');
    assert.equal(actual.run('sharedCanvas===SharedActionPreview.canvas()'),true,'reuse resident canvas');
    assert.deepEqual(Buffer.from(actual.run('sharedCanvas.getContext("2d").image.data')),
      Buffer.from(actual.run('nativeFrameCanvas().getContext("2d").image.data')));
    actual.run(`tint=true;drawNative2d();`);
    assert.match(actual.elements.get('#sharedPreviewStatus').textContent,/JavaScript diagnostic/);
    assert.equal(actual.run('SharedActionPreview.canvas()'),null);
    actual.run(`tint=false;const pendingBeforeSnapshot=editorHasUnexportedChanges();
      $('#downloadBaseline').onclick();`);
    assert.equal(actual.run('editorHasUnexportedChanges()'),actual.run('pendingBeforeSnapshot'));
    const packet=Buffer.from(actual.run('document.exportedParts[0]'));
    assert.equal(packet.toString('ascii',0,4),'ARSC');
    assert.equal(packet.readUInt32LE(12),actual.run('room.terrainProfile'));
    assert.equal(packet.readUInt32LE(52),83);
    await assert.rejects(actual.run('SharedActionPreview.initialize(new Uint8Array(8))'));
    actual.run('drawNative2d()');
    assert.match(actual.elements.get('#sharedPreviewStatus').textContent,/unavailable/);
    console.log('Shared WASM editor wiring: pixels, retained canvas, band tint, snapshot export and failure fallback passed');
  }
}

const glowEditor=editor(fixture()),glr=glowEditor.run;
const glowData=fs.readFileSync(path.join(root,'assets/effects/torch-glow-field.ini'),'utf8')
 .split('\n').filter(line=>line&&!/^[;#[]/.test(line)&&!line.startsWith('version=')&&!line.startsWith('enabled=')).join('\n')+'\n';
glr(`loadIniText('','glow.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 SharedRoomPreview.glowFieldDefinition=()=>${JSON.stringify(glowData)};
 EffectEditor.openModal(null,128,160);EffectEditor.placeEmitter('glow-field',128,160);`);
assert.match(glr('EffectEditor.text()'),/\[field:01:01:0:glow-field:54000000\]/);
assert.match(glr('EffectEditor.text()'),/^source-1=128 160 0$/m);
glr(`EffectEditor.editEmitter(EffectEditor.selected(),{'spill-radius':'60 42',receivers:'6'});$('#effectInspectorClose').onclick()`);
assert.doesNotMatch(glr('EffectEditor.text()'),/\[field:/);
glr(`EffectEditor.openModal(null,128,160);EffectEditor.placeEmitter('glow-field',128,160);
 EffectEditor.editEmitter(EffectEditor.selected(),{'spill-radius':'60 42',receivers:'6'});$('#effectInspectorApply').onclick()`);
assert.equal(glr('undoStack.length'),1);const glowSaved=glr('EffectEditor.text()');
glr('undo()');assert.doesNotMatch(glr('EffectEditor.text()'),/\[field:/);glr('redo()');assert.equal(glr('EffectEditor.text()'),glowSaved);
console.log('Complete flame/glow placement, parameters, modal apply/cancel and undo passed');

const stageEditor=editor(fixture()),spr=stageEditor.run;
spr(`loadIniText('','stage.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};$('#emitterPreset').value='stage:desert-sky';EffectEditor.openModal(null,256,192)`);
assert.equal(spr('[...EffectEditor.mapEmitters(0),...EffectEditor.mapEmitters(1)].filter(e=>!e.native).length'),3);
assert.match(spr('EffectEditor.text()'),/light-gradient/);assert.match(spr('EffectEditor.text()'),/^carry=156$/m);
spr(`$('#effectInspectorClose').onclick()`);assert.doesNotMatch(spr('EffectEditor.text()'),/emitter:/);
spr(`$('#emitterPreset').value='stage:desert-sky';EffectEditor.openModal(null,256,192);$('#effectInspectorApply').onclick()`);
assert.equal(spr('undoStack.length'),1);const stageSaved=spr('EffectEditor.text()');
spr('undo()');assert.doesNotMatch(spr('EffectEditor.text()'),/emitter:/);spr('redo()');assert.equal(spr('EffectEditor.text()'),stageSaved);
assert.match(spr('EffectEditor.text()'),/^x=256$/m);
console.log('Stage compositions add ordinary editable markers and apply/cancel/undo as one operation');

const arcEditor=editor(fixture()),acr=arcEditor.run;
const arcData=fs.readFileSync(path.join(root,'assets/effects/trap-field.ini'),'utf8')
 .split('\n').filter(line=>line&&!/^[;#[]/.test(line)&&!line.startsWith('version=')&&!line.startsWith('enabled=')).join('\n')+'\n';
acr(`loadIniText('','arcs.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 SharedRoomPreview.arcFieldDefinition=()=>${JSON.stringify(arcData)};$('#emitterPreset').value='trap-field';EffectEditor.openModal(null,128,160)`);
assert.match(acr('EffectEditor.text()'),/\[field:01:01:0:trap-field:00000000\]/);
acr(`EffectEditor.editEmitter(EffectEditor.selected(),{receivers:'6',particles:'8 11 6 7'});$('#effectInspectorApply').onclick()`);
assert.equal(acr('undoStack.length'),1);const arcSaved=acr('EffectEditor.text()');
acr('undo()');assert.doesNotMatch(acr('EffectEditor.text()'),/\[field:/);acr('redo()');assert.equal(acr('EffectEditor.text()'),arcSaved);
console.log('Complete arc response controls, receiver selection, apply and undo passed');

const bindingEditor=editor(fixture()),bir=bindingEditor.run;
bir(`loadIniText('','bindings.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 EffectEditor.placeEmitter('flame',128,160);EffectEditor.selectEmitter(EffectEditor.selected());
 $('#actorBindingTarget').value='family';$('#actorBindingSource').value='B786';$('#actorBindingParent').value='B786';
 $('#actorBindingState').value='0,1';$('#actorBindingAnimation').value='5000';$('#actorBindingApply').onclick()`);
assert.match(bir('EffectEditor.text()'),/^actor-source=B786$/m);assert.match(bir('EffectEditor.text()'),/^x=0$/m);
const bindSaved=bir('EffectEditor.text()');bir('undo()');assert.doesNotMatch(bir('EffectEditor.text()'),/actor-target=/);bir('redo()');assert.equal(bir('EffectEditor.text()'),bindSaved);
console.log('General actor attachment controls preserve selectors and use one undo entry');

const copiedEditor=editor(fixture()),cpr=copiedEditor.run;
cpr(`loadIniText('','copied-effects.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 EffectEditor.placeEmitter('torch',80,120);globalThis.firstTorch=EffectEditor.selected();
 EffectEditor.placeEmitter('cloud-bank',160,140);globalThis.secondCloud=EffectEditor.selected();
 EffectEditor.selectEmitter(firstTorch);EffectEditor.selectEmitter(secondCloud,true);EffectEditor.copyEffects();
 globalThis.beforePaste=EffectEditor.text();globalThis.undoBeforePaste=undoStack.length;
 EffectEditor.pasteEffects(240,200)`);
assert.equal(cpr('EffectEditor.mapEmitters().filter(e=>!e.native).length'),4);
assert.equal(cpr('undoStack.length'),cpr('undoBeforePaste')+1);
assert.equal(cpr('EffectEditor.mapEmitters().some(e=>e.kind==="cloud-bank"&&e.x===320&&e.y===220)'),true);
const copySaved=cpr('EffectEditor.text()');cpr('undo()');assert.equal(cpr('EffectEditor.text()'),cpr('beforePaste'));cpr('redo()');assert.equal(cpr('EffectEditor.text()'),copySaved);
cpr('EffectEditor.pasteEffects(400,200)');assert.equal(cpr('EffectEditor.mapEmitters().filter(e=>!e.native).length'),6);
cpr(`setLayer(1)`);assert.equal(cpr('EffectEditor.pasteEffects(100,100)'),false);
console.log('Multi-effect copy/paste preserves spacing and settings, repeats with fresh identities, isolates BG coordinates and undoes atomically');

const fiberEditor=editor(fixture()),fir=fiberEditor.run;
fir(`loadIniText('','fibers.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 EffectEditor.placeEmitter('foliage-shadow',128,96);EffectEditor.selectEmitter(EffectEditor.selected());
 $('#emitterBare').value='1';$('#emitterBare').onchange({target:$('#emitterBare')});`);
assert.match(fir('EffectEditor.text()'),/^bare=1$/m);
assert.doesNotMatch(fir('EffectEditor.text()'),/^textured=1$|^shadows=1$/m);
assert.equal(fiberEditor.elements.get('#emitterTextured').disabled,true);
assert.equal(fiberEditor.elements.get('#emitterSoftness').disabled,true);
const fiberSaved=fir('EffectEditor.text()');
fir('undo()');assert.doesNotMatch(fir('EffectEditor.text()'),/^bare=1$/m);
fir('redo()');assert.equal(fir('EffectEditor.text()'),fiberSaved);
fir('EffectEditor.copyEffects();EffectEditor.pasteEffects(256,160)');
assert.equal((fir('EffectEditor.text()').match(/^bare=1$/gm)||[]).length,2);
console.log('Bare woody fibers: stencil compatibility, relevant controls, undo/redo and copy/paste passed');

const flowerEditor=editor(fixture()),flr=flowerEditor.run;
flr(`loadIniText('','flowers.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 EffectEditor.placeEmitter('preset:flowers',128,116);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.match(flr('EffectEditor.text()'),/^flowers=1$/m);
assert.match(flr('EffectEditor.text()'),/^placement=playfield$/m);
assert.equal(flowerEditor.elements.get('#emitterAnchor').disabled,true);
assert.equal(flowerEditor.elements.get('#emitterAngle').disabled,true);
assert.equal(flowerEditor.elements.get('#emitterTextured').disabled,true);
assert.equal(flowerEditor.elements.get('#actorBindingControls').hidden,true);
assert.equal(flowerEditor.elements.get('#effectTintControls').hidden,false);
assert.equal(flr('EffectEditor.mapEmitters()[0].rotatable'),false);
const flowerSaved=flr('EffectEditor.text()');flr('undo()');assert.doesNotMatch(flr('EffectEditor.text()'),/^flowers=1$/m);
flr('redo()');assert.equal(flr('EffectEditor.text()'),flowerSaved);
flr('EffectEditor.copyEffects();EffectEditor.pasteEffects(256,116)');
assert.equal((flr('EffectEditor.text()').match(/^flowers=1$/gm)||[]).length,2);
flr('setLayer(1)');assert.equal(flr("EffectEditor.placeEmitter('preset:flowers',100,100)"),false);
console.log('Rooted flowers: preset, terrain coordinates, relevant controls, undo/redo and copy/paste passed');
flr('setLayer(0);EffectEditor.selectEmitter(EffectEditor.mapEmitters()[0].id)');
assert.equal(Number(flowerEditor.elements.get('#emitterStrands').max),24);
assert.equal(flowerEditor.elements.get('#emitterGroundWidth').disabled,false);
assert.equal(flowerEditor.elements.get('#emitterWake').disabled,false);
assert.equal(flowerEditor.elements.get('#emitterLightResponse').disabled,false);
flr(`$('#emitterFlowerStyle').value='bells';$('#emitterFlowerStyle').onchange({target:$('#emitterFlowerStyle')});`);
assert.match(flr('EffectEditor.text()'),/^flower-style=bells$/m);
assert.equal(flowerEditor.elements.get('#emitterPetals').disabled,false);
flr(`$('#emitterPetals').value='1';$('#emitterPetals').onchange({target:$('#emitterPetals')});`);
assert.match(flr('EffectEditor.text()'),/^petals=1$/m);
flr('undo()');assert.doesNotMatch(flr('EffectEditor.text()'),/^petals=1$/m);flr('redo()');
const woodlandEditor=editor(fixture()),wor=woodlandEditor.run;
wor(`loadIniText('','woodland.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 EffectEditor.placeEmitter('preset:butterflies',128,100);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.match(wor('EffectEditor.text()'),/^pattern=butterflies$/m);
assert.equal(Number(woodlandEditor.elements.get('#emitterparticles').max),4);
assert.equal(woodlandEditor.elements.get('#emitterActivity').disabled,false);
assert.equal(woodlandEditor.elements.get('#emitterWake').disabled,false);
assert.match(wor('EffectEditor.text()'),/^wake=.85$/m);
const butterflySaved=wor('EffectEditor.text()');wor('undo();redo()');assert.equal(wor('EffectEditor.text()'),butterflySaved);
wor(`$('#emitterPattern').value='motes';$('#emitterPattern').onchange({target:$('#emitterPattern')});`);
assert.doesNotMatch(wor('EffectEditor.text()'),/^wake=/m);
wor(`$('#emitterparticles').value='16';$('#emitterparticles').onchange({target:$('#emitterparticles')});
 $('#emitterPattern').value='butterflies';$('#emitterPattern').onchange({target:$('#emitterPattern')});`);
assert.match(wor('EffectEditor.text()'),/^particles=4$/m);
wor('undo()');assert.match(wor('EffectEditor.text()'),/^particles=16$/m);wor('redo()');
wor('setLayer(1)');assert.equal(wor("EffectEditor.placeEmitter('preset:butterflies',100,100)"),false);
wor(`setLayer(1);EffectEditor.placeEmitter('preset:leaf-crown',160,140);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.match(wor('EffectEditor.text()'),/^crown=1$/m);
assert.match(wor('EffectEditor.text()'),/^anchor=bg2-point$/m);
wor(`$('#emitterFlowers').value='1';$('#emitterFlowers').onchange({target:$('#emitterFlowers')});`);
assert.doesNotMatch(wor('EffectEditor.text()'),/^crown=1$/m);
assert.match(wor('EffectEditor.text()'),/^anchor=bg1$/m);
console.log('Woodland controls: bloom/depth/wake/light, butterfly rest/flight, crown preset and compatible conversions passed');


const weatherEditor=editor(fixture()),wtr=weatherEditor.run;
wtr(`loadIniText('','weather.ini');setLayer(1);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 EffectEditor.placeEmitter('storm-lightning',160,64);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(wtr('EffectEditor.mapEmitters(1)[0].x'),160);
assert.match(wtr('EffectEditor.text()'),/^anchor=bg2-point$/m);
assert.match(wtr('EffectEditor.text()'),/^light-player=0$/m);
assert.equal(Number(weatherEditor.elements.get('#emitterlifetime').min),120);
assert.equal(Number(weatherEditor.elements.get('#emitterStrands').max),4);
assert.equal(weatherEditor.elements.get('#emitterFoliageSeed').disabled,false);
assert.equal(weatherEditor.elements.get('#receiverControls').hidden,false);
assert.equal(weatherEditor.elements.get('#stormControls').hidden,false);
wtr(`for(const [key,value] of [['parallax-x','.25'],['ground-palette','1'],['ground-colors','1,2,9,10']]) {
 const control=$('#storm-'+key);control.value=value;control.onchange({target:control});
}`);
assert.match(wtr('EffectEditor.text()'),/^parallax-x=\.25$/m);
assert.match(wtr('EffectEditor.text()'),/^ground-colors=1,2,9,10$/m);
wtr(`EffectEditor.editEmitter(EffectEditor.selected(),{width:320,height:144,seed:913,activity:.08});
 EffectEditor.copyEffects();EffectEditor.pasteEffects(512,80);`);
assert.equal(wtr('EffectEditor.mapEmitters(1).length'),2);
assert.equal(wtr('EffectEditor.mapEmitters(1).find(e=>e.id===EffectEditor.selected()).x'),512);
assert.ok(Math.abs(wtr('EffectGeometry.origin(EffectEditor.mapEmitters(1).find(e=>e.id===EffectEditor.selected())).y')-
  (80+(.12-.5)*144))<1e-6,'the cloud-attachment guide follows resized and pasted storm regions');
assert.match(wtr('EffectEditor.text()'),/^seed=913$/m);
assert.equal(weatherEditor.elements.get('#storm-parallax-x').value,'.25');
assert.equal(weatherEditor.elements.get('#storm-ground-colors').value,'1,2,9,10');
wtr(`$('#storm-parallax-x').value='.5';$('#storm-parallax-x').onchange({target:$('#storm-parallax-x')});
 $('#storm-parallax-x').listeners.pointerdown({shiftKey:true,preventDefault(){},stopPropagation(){}});`);
assert.equal(weatherEditor.elements.get('#storm-parallax-x').value,'.25');
wtr(`$('#emitterAnchor').value='bg1';$('#emitterAnchor').onchange({target:$('#emitterAnchor')});`);
assert.equal(weatherEditor.elements.get('#storm-parallax-x').value,'');
assert.equal(weatherEditor.elements.get('#storm-ground-colors').value,'none');
wtr('undo()');
assert.equal(weatherEditor.elements.get('#storm-ground-colors').value,'1,2,9,10');
wtr(`EffectEditor.editEmitter(EffectEditor.selected(),{width:480});`);
wtr(`$('#emitterwidth').listeners.pointerdown({shiftKey:true,preventDefault(){},stopPropagation(){}});`);
assert.equal(Number(weatherEditor.elements.get('#emitterwidth').value),320,'a copied effect resets to its pasted definition');
wtr(`setLayer(0);EffectEditor.placeEmitter('cloud-bank',120,160);
 EffectEditor.editEmitter(EffectEditor.selected(),{textured:1,rolling:.8,wake:.5,'canopy-response':.4});
 EffectEditor.editEmitter(EffectEditor.selected(),{anchor:'bg2-point'});EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(weatherEditor.elements.get('#emitterRolling').disabled,false);
assert.equal(weatherEditor.elements.get('#emitterWake').disabled,true);
assert.equal(weatherEditor.elements.get('#emitterLightResponse').disabled,true);
assert.doesNotMatch(wtr('EffectEditor.text()'),/^(wake|canopy-response)=/m);
wtr(`EffectEditor.editEmitter(EffectEditor.selected(),{volume:.9,rainbow:.6,sparkle:.8,'color-end':'68748c'});
 EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(weatherEditor.elements.get('#emitterVolume').disabled,false);
assert.equal(Number(weatherEditor.elements.get('#emitterVolume').value),.9);
wtr(`setLayer(1);EffectEditor.copyEffects();EffectEditor.pasteEffects(700,180);`);
assert.equal(weatherEditor.elements.get('#emitterRainbow').disabled,false);
assert.equal(Number(weatherEditor.elements.get('#emitterRainbow').value),.6);
assert.match(wtr('EffectEditor.text()'),/^rainbow=0.6$/m);
assert.equal(weatherEditor.elements.get('#emitterSparkle').disabled,false);
assert.match(wtr('EffectEditor.text()'),/^sparkle=0.8$/m);
wtr(`EffectEditor.editEmitter(EffectEditor.selected(),{sparkle:.2});
 $('#emitterSparkle').listeners.pointerdown({shiftKey:true,preventDefault(){},stopPropagation(){}});`);
assert.equal(Number(weatherEditor.elements.get('#emitterSparkle').value),.8);
wtr(`EffectEditor.editEmitter(EffectEditor.selected(),{rainbow:.2});
 $('#emitterRainbow').listeners.pointerdown({shiftKey:true,preventDefault(){},stopPropagation(){}});`);
assert.equal(Number(weatherEditor.elements.get('#emitterRainbow').value),.6);
assert.equal(Number(weatherEditor.elements.get('#emitterVolume').value),.9);
assert.match(wtr('EffectEditor.text()'),/^volume=0.9$/m);
wtr(`EffectEditor.editEmitter(EffectEditor.selected(),{volume:.4});
 $('#emitterVolume').listeners.pointerdown({shiftKey:true,preventDefault(){},stopPropagation(){}});`);
assert.equal(Number(weatherEditor.elements.get('#emitterVolume').value),.9);
wtr(`EffectEditor.editEmitter(EffectEditor.selected(),{rolling:0});`);
assert.equal(Number(weatherEditor.elements.get('#emitterVolume').value),0);
assert.equal(Number(weatherEditor.elements.get('#emitterRainbow').value),0);
assert.equal(Number(weatherEditor.elements.get('#emitterSparkle').value),0);
wtr(`EffectEditor.editEmitter(EffectEditor.selected(),{volume:1});`);
assert.match(wtr('EffectEditor.text()'),/^rolling=0?\.8$/m);
console.log('Cloud volume: BG2 controls, copy/paste, export, reset and rolling-mode dependencies passed');
const waterSparkleEditor=editor(fixture()),wpr=waterSparkleEditor.run;
wpr(`loadIniText('','water-glints.ini');setLayer(1);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 EffectEditor.placeEmitter('particle-area',300,200);
 EffectEditor.editEmitter(EffectEditor.selected(),{anchor:'bg2-point',pattern:'water-glints','canopy-response':1,'travel-y':96,particles:16,lifetime:120});
 EffectEditor.selectEmitter(EffectEditor.selected());EffectEditor.copyEffects();EffectEditor.pasteEffects(600,200);`);
assert.equal(waterSparkleEditor.elements.get('#emitterLightResponse').disabled,false);
assert.match(wpr('EffectEditor.text()'),/^pattern=water-glints$/m);
assert.match(wpr('EffectEditor.text()'),/^canopy-response=1$/m);
assert.match(wpr('EffectEditor.text()'),/^travel-y=96$/m);
assert.match(wpr('EffectEditor.text()'),/^anchor=bg2-point$/m);
console.log('Sunlit waterfall particles: BG2 anchoring, flowing pattern and response survive copy/paste/export');
const crystalEditor=editor(fixture()),icr=crystalEditor.run;
icr(`loadIniText('','ice-crystals.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 EffectEditor.placeEmitter('particle-area',300,200);
 EffectEditor.editEmitter(EffectEditor.selected(),{pattern:'ice-crystals',softness:.75,'canopy-response':.75,twinkle:.35,'travel-y':24,particles:12,lifetime:1037});
 EffectEditor.selectEmitter(EffectEditor.selected());EffectEditor.copyEffects();EffectEditor.pasteEffects(600,200);
 EffectEditor.loadDocument(EffectEditor.text());EffectEditor.selectEmitter(EffectEditor.mapEmitters(0)[0].id);`);
assert.equal(crystalEditor.elements.get('#emitterSoftness').disabled,false);
assert.equal(crystalEditor.elements.get('#emitterLightResponse').disabled,false);
for(const line of ['pattern=ice-crystals','softness=0.75','canopy-response=0.75','twinkle=0.35','travel-y=24','particles=12','lifetime=1037'])
  assert(icr('EffectEditor.text()').includes(line),`ice controls survive copy/reload: ${line}`);
icr(`EffectEditor.editEmitter(EffectEditor.selected(),{pattern:'snow'});`);
assert.equal(crystalEditor.elements.get('#emitterSoftness').disabled,true);
console.log('Suspended ice: alpha pattern, softness, light response and slow motion survive copy/paste/reload/export');
console.log('Storm region placement, resizing, copy/paste, defaults and BG2 cloud controls passed');
wtr(`setLayer(1);EffectEditor.placeEmitter('light-fan',240,68);
 EffectEditor.editEmitter(EffectEditor.selected(),{twinkle:.6,'fade-in':.25,lifetime:1260,shadows:0});
 EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(weatherEditor.elements.get('#emitterTwinkle').disabled,false);
assert.equal(weatherEditor.elements.get('#emitterRayFadeIn').disabled,false);
assert.match(weatherEditor.elements.get('#emitterTwinkle').title,/cloud openings/);
wtr(`EffectEditor.copyEffects();EffectEditor.pasteEffects(512,80);`);
assert.match(wtr('EffectEditor.text()'),/^twinkle=0.6$/m);
assert.match(wtr('EffectEditor.text()'),/^lifetime=1260$/m);
assert.match(wtr('EffectEditor.text()'),/^fade-in=0.25$/m);
console.log('Cloud-break ray modulation stays editable through copy/paste and export');

const cloudEditor=editor(fixture()),clr=cloudEditor.run;
clr(`loadIniText('','cloud-light.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};`);
assert.equal(clr("EffectEditor.placeEmitter('cloud-light',160,100)"),false,'cloud material requires BG2 coordinates');
clr(`setLayer(1);EffectEditor.placeEmitter('cloud-light',160,100);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(cloudEditor.elements.get('#cloudLightControls').hidden,false);
assert.equal(cloudEditor.elements.get('#receiverControls').hidden,true,'distant cloud material cannot illuminate foreground actors');
assert.equal(cloudEditor.elements.get('#emitterAnchor').disabled,true);
assert.equal(Number(cloudEditor.elements.get('#emitterStrands').max),5);
assert.equal(Number(cloudEditor.elements.get('#cloudLight-background-brightness').value),1);
clr(`EffectEditor.editEmitter(EffectEditor.selected(),{width:900,height:420,angle:-48,'edge-strength':12,'echo-strength':.8,'sun-depth':52,'background-brightness':.72});
 EffectEditor.copyEffects();EffectEditor.pasteEffects(620,140);`);
assert.equal(clr('EffectEditor.mapEmitters(1).length'),2);
assert.equal(clr('EffectEditor.mapEmitters(1).find(e=>e.id===EffectEditor.selected()).angle'),-48);
assert.match(clr('EffectEditor.text()'),/^edge-strength=12$/m);
assert.match(clr('EffectEditor.text()'),/^sun-depth=52$/m);
assert.match(clr('EffectEditor.text()'),/^background-brightness=0.72$/m);
clr(`EffectEditor.editEmitter(EffectEditor.selected(),{'background-brightness':.3});
 $('#cloudLight-background-brightness').listeners.pointerdown({shiftKey:true,preventDefault(){},stopPropagation(){}});`);
assert.equal(Number(cloudEditor.elements.get('#cloudLight-background-brightness').value),.72);
clr(`EffectEditor.editEmitter(EffectEditor.selected(),{'sun-depth':-35});
 $('#cloudLight-sun-depth').listeners.pointerdown({shiftKey:true,preventDefault(){},stopPropagation(){}});`);
assert.equal(Number(cloudEditor.elements.get('#cloudLight-sun-depth').value),52);
clr(`EffectEditor.editEmitter(EffectEditor.selected(),{'edge-strength':2});
 $('#cloudLight-edge-strength').listeners.pointerdown({shiftKey:true,preventDefault(){},stopPropagation(){}});`);
assert.equal(Number(cloudEditor.elements.get('#cloudLight-edge-strength').value),12,'copied cloud fields reset to their pasted definition');
clr(`EffectEditor.editEmitter(EffectEditor.selected(),{anchor:null,width:null,height:null,angle:null,strands:null,lifetime:null});
 EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(Number(cloudEditor.elements.get('#emitterwidth').value),272);
assert.equal(Number(cloudEditor.elements.get('#emitterlifetime').value),1440);
assert.equal(clr('EffectEditor.mapEmitters(1).find(e=>e.id===EffectEditor.selected()).angle'),-32);
assert.equal(clr('EffectEditor.mapEmitters(1).find(e=>e.id===EffectEditor.selected()).strands'),3);
assert.equal(clr('EffectEditor.mapEmitters(1).find(e=>e.id===EffectEditor.selected()).seed'),104,
  'map guides carry the same pattern seed as the material');
console.log('Cloud material placement, BG2 isolation, sparse defaults, sizing, angles, copy/paste and reset/export passed');

const auroraEditor=editor(fixture()),aur=auroraEditor.run;
aur(`loadIniText('','aurora.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};`);
assert.equal(aur("EffectEditor.placeEmitter('aurora',128,54)"),false,'aurora placement requires the sky map');
aur(`setLayer(1);EffectEditor.placeEmitter('aurora',128,54);EffectEditor.selectEmitter(EffectEditor.selected());`);
for(const id of ['#emitterAnchor','#emitterPlacement','#emitterparticles'])
  assert.equal(auroraEditor.elements.get(id).disabled,true);
assert.equal(auroraEditor.elements.get('#receiverControls').hidden,true);
assert.equal(auroraEditor.elements.get('#effectTintControls').hidden,false);
assert.equal(Number(auroraEditor.elements.get('#emitterStrands').max),3);
assert.equal(Number(auroraEditor.elements.get('#emitterlifetime').value),1800);
assert.equal(auroraEditor.elements.get('#emitterGust').disabled,false);
assert.doesNotMatch(aur('EffectEditor.text()'),/^particles=/m,'visual curtains do not export a particle count');
aur(`EffectEditor.editEmitter(EffectEditor.selected(),{strands:1,angle:-18,amplitude:16,drift:8,gust:.85,softness:.7,twinkle:.25,lifetime:4000,'color-end':'8899aa'});
 EffectEditor.copyEffects();EffectEditor.pasteEffects(180,54);`);
assert.equal(aur('EffectEditor.mapEmitters(1).length'),2);
for(const line of ['strands=1','angle=-18','amplitude=16','drift=8','gust=0.85','softness=0.7','twinkle=0.25','lifetime=4000','color-end=8899aa'])
  assert(aur('EffectEditor.text()').includes(line),`aurora copy preserves ${line}`);
aur(`EffectEditor.loadDocument(EffectEditor.text());EffectEditor.selectEmitter(EffectEditor.mapEmitters(1)[0].id);`);
assert.equal(Number(auroraEditor.elements.get('#emitterlifetime').value),4000);
aur(`setLayer(0);EffectEditor.placeEmitter('light-gradient',128,160);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(auroraEditor.elements.get('#emitterlifetime').disabled,false);
assert.equal(auroraEditor.elements.get('#emitterTwinkle').disabled,false);
console.log('Aurora BG2 placement, bounded curtain controls, tint, copy/reload and reflected-light modulation passed');
aur(`setLayer(1);EffectEditor.placeEmitter('starfield',128,44);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(auroraEditor.elements.get('#skyControls').hidden,false);
assert.equal(Number(auroraEditor.elements.get('#emitterparticles').max),64);
assert.equal(auroraEditor.elements.get('#emitterScatter').disabled,false);
assert.equal(auroraEditor.elements.get('#emitterTravelY').disabled,true);
aur(`$('#sky-sky-palettes').onchange({target:{value:'1,2'}});
 $('#sky-sky-colors').onchange({target:{value:'7,8,9'}});
 EffectEditor.editEmitter(EffectEditor.selected(),{particles:48,scatter:.22,twinkle:.25,'size-max':1.5});
 EffectEditor.copyEffects();EffectEditor.pasteEffects(180,44);
 EffectEditor.loadDocument(EffectEditor.text());`);
for(const line of ['sky-palettes=1,2','sky-colors=7,8,9','particles=48','scatter=0.22','twinkle=0.25','size-max=1.5'])
  assert(aur('EffectEditor.text()').includes(line),`starfield controls survive copy/reload: ${line}`);
console.log('Starfield count, fixed positions, native sky masking, haze and copied/reloaded controls passed');

// Use the context menu and keyboard/mouse handlers at a scrolled, zoomed map
// with a sidebar offset. A rejected paste must be visible beside the map.
const pasteEditor=editor(fixture()),psr=pasteEditor.run;
psr(`loadIniText('','paste-events.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 EffectEditor.placeEmitter('soft-light',520,1424);EffectEditor.selectEmitter(EffectEditor.selected());
 EffectEditor.editEmitter(EffectEditor.selected(),{width:512,height:224,intensity:3,color:'bb9977'});
 view.x=110;view.y=-650;view.scale=.5;
 cvs.getBoundingClientRect=()=>({left:250,top:120,width:960,height:640});
 globalThis.mapEvent=(x,y,button=0)=>({clientX:250+view.x+x*view.scale,clientY:120+view.y+y*view.scale,
   button,target:cvs,preventDefault(){},stopPropagation(){}});
 cvs.listeners.contextmenu(mapEvent(520,1424,2));$('#tileActionCopyEffect').onclick();
 globalThis.originalPasteText=EffectEditor.text();globalThis.pasteUndo=undoStack.length;`);
assert.match(psr("$('#tileActionStatus').textContent"),/Copied 1 effect/);
psr(`cvs.listeners.contextmenu(mapEvent(752,1392,2));$('#effectGuides').checked=false;$('#tileActionPasteEffect').onclick();`);
assert.equal(psr('EffectEditor.mapEmitters().find(e=>e.id===EffectEditor.selected()).x'),752);
assert.equal(psr('EffectEditor.mapEmitters().find(e=>e.id===EffectEditor.selected()).y'),1392);
assert.equal(psr('undoStack.length'),psr('pasteUndo')+1);
assert.equal(psr("$('#effectGuides').checked"),true);
assert.equal(psr("$('#effectSource').value"),psr('EffectEditor.selected()'));
assert.match(psr("$('#tileActionStatus').textContent"),/Pasted 1 effect at BG1 752, 1392/);
psr('undo()');assert.equal(psr('EffectEditor.text()'),psr('originalPasteText'));psr('redo()');
psr(`for(const listener of window.listeners.keydown)listener({key:'v',metaKey:true,target:cvs,preventDefault(){}});`);
assert.equal(psr('brush'),'effectPaste');
assert.match(psr("$('#tileActionStatus').textContent"),/Click to place/);
psr(`cvs.listeners.mousedown(mapEvent(688,1280));for(const listener of window.listeners.mouseup)listener(mapEvent(688,1280));`);
assert.equal(psr('EffectEditor.mapEmitters().find(e=>e.id===EffectEditor.selected()).x'),688);
assert.equal(psr('EffectEditor.mapEmitters().find(e=>e.id===EffectEditor.selected()).y'),1280);
assert.equal(psr('EffectEditor.mapEmitters().filter(e=>!e.native).length'),3);
psr(`globalThis.savedPasteText=EffectEditor.text();globalThis.savedPasteUndo=undoStack.length;
 SharedRoomPreview.validateEffects=()=>{throw Error('Room 03:05 (US) needs 4100 reserved effect vertices; the limit is 4096.');};
 cvs.listeners.contextmenu(mapEvent(400,1100,2));$('#tileActionPasteEffect').onclick();`);
assert.equal(psr('EffectEditor.text()'),psr('savedPasteText'));
assert.equal(psr('undoStack.length'),psr('savedPasteUndo'));
assert.equal(psr('EffectEditor.hasClipboard()'),true);
assert.match(psr("$('#tileActionStatus').textContent"),/Room 03:05.*limit is 4096/);
console.log('Context-menu and Cmd-V paste land at the clicked world point, reveal markers, undo atomically and show budget failures on the map');

const lightEditor=editor(fixture()),lir=lightEditor.run;
lir(`loadIniText('','lights.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 EffectEditor.placeEmitter('torch',80,120);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(Number(lir("$('#effectIntensity').value")),4);
assert.equal(Number(lir("$('#effectReach').value")),2);
assert.equal(Number(lir("$('#effectIllumination').value")),1,'torch 4/2 is not multiplied again');
lir(`EffectEditor.editEmitter(EffectEditor.selected(),{intensity:2,reach:1,illumination:3});
 EffectEditor.resetValues(EffectEditor.selected(),['intensity','reach','illumination']);`);
assert.equal(Number(lir("$('#effectIntensity').value")),4);
assert.equal(Number(lir("$('#effectReach').value")),2);
assert.equal(Number(lir("$('#effectIllumination').value")),1);
lir(`EffectEditor.placeEmitter('soft-light',160,120);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(Number(lir("$('#effectIllumination').value")),3);
assert.equal(Number(lir("$('#emitterScatter').value")),0,'legacy soft lights have no visible diffusion');
assert.equal(lir("$('#emitterScatter').disabled"),false);
lir(`EffectEditor.editEmitter(EffectEditor.selected(),{scatter:.65,placement:'playfield'});`);
assert.match(lir('EffectEditor.text()'),/^scatter=0.65$/m,'diffusion survives export');
lir(`$('#effectIllumination').onchange({target:{value:'0'}});`);
assert.match(lir('EffectEditor.text()'),/^illumination=0$/m,'explicit zero survives export');
lir('EffectEditor.copyEffects();EffectEditor.pasteEffects(240,120)');
assert.equal(Number(lir("$('#effectIllumination').value")),0,'copy retains the override');
assert.equal(Number(lir("$('#emitterScatter').value")),.65,'copy retains diffusion');
lir('undo()');assert.equal(lir('EffectEditor.mapEmitters().filter(e=>e.kind==="soft-light").length'),1);
console.log('Shared light defaults, torch 4/2, independent illumination, reset, export and copying passed');
const reflectionEditor=editor(fixture()),rfr=reflectionEditor.run;
rfr(`loadIniText('','reflected-water-light.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 EffectEditor.placeEmitter('soft-light',240,180);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(reflectionEditor.elements.get('#emitterlifetime').disabled,true);
rfr(`EffectEditor.editEmitter(EffectEditor.selected(),{ripple:1,softness:.18,amplitude:6,drift:19,lifetime:286,scatter:0,placement:'playfield'});
 EffectEditor.copyEffects();EffectEditor.pasteEffects(400,180);
 EffectEditor.loadDocument(EffectEditor.text());EffectEditor.selectEmitter(EffectEditor.mapEmitters(0)[0].id);`);
for(const control of ['#emitterRipple','#emitterlifetime','#emitterAmplitude','#emitterDrift','#emitterSoftness'])
  assert.equal(reflectionEditor.elements.get(control).disabled,false);
for(const value of ['ripple=1','softness=0.18','amplitude=6','drift=19','lifetime=286','scatter=0','placement=playfield'])
  assert(rfr('EffectEditor.text()').includes(value),`reflection control survives copy/reload: ${value}`);
rfr(`EffectEditor.editEmitter(EffectEditor.selected(),{ripple:0});`);
assert.equal(reflectionEditor.elements.get('#emitterlifetime').disabled,true);
assert.equal(reflectionEditor.elements.get('#emitterAmplitude').disabled,true);
assert.equal(reflectionEditor.elements.get('#emitterSoftness').disabled,true);
console.log('Reflected water light: optional ripple motion, matching phase/cycle, copy/reload/export and static reset passed');

const surfaceEditor=editor(fixture()),sur=surfaceEditor.run;
const surfaceData=fs.readFileSync(path.join(root,'assets/effects/lava-lake-field.ini'),'utf8')
 .split('\n').filter(line=>line&&!/^[;#[]/.test(line)&&!line.startsWith('version=')&&!line.startsWith('enabled=')).join('\n')+'\n';
sur(`loadIniText('','surfaces.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 SharedRoomPreview.surfaceFieldDefinition=()=>${JSON.stringify(surfaceData)};$('#emitterPreset').value='lava-lake-field';EffectEditor.openModal(null,128,160)`);
assert.match(sur('EffectEditor.text()'),/^source-1=128 160 -16 -4 16 4 1$/m);
sur(`EffectEditor.editEmitter(EffectEditor.selected(),{'heat-amplitude':'0.75 1 6.5'});$('#effectInspectorApply').onclick()`);
assert.equal(sur('undoStack.length'),1);const surfaceSaved=sur('EffectEditor.text()');sur('undo()');assert.doesNotMatch(sur('EffectEditor.text()'),/\[field:/);sur('redo()');assert.equal(sur('EffectEditor.text()'),surfaceSaved);
assert.equal(bir('EffectEditor.mapEmitters().find(e=>e.attached).x'),bir('actor.x'));
assert.equal(bir('EffectEditor.mapEmitters().find(e=>e.attached).y'),bir('actor.y'));
console.log('Aitos surface placement, heat parameters, modal undo and actor-relative map markers passed');

const moltenEditor=editor(fixture()),mol=moltenEditor.run;
const moltenData=fs.readFileSync(path.join(root,'assets/effects/lava-pit-field.ini'),'utf8')
 .split('\n').filter(line=>line&&!/^[;#[]/.test(line)&&!line.startsWith('version=')&&!line.startsWith('enabled=')).join('\n')+'\n';
mol(`loadIniText('','molten.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 SharedRoomPreview.surfaceFieldDefinition=()=>${JSON.stringify(moltenData)};$('#emitterPreset').value='lava-pit-field';EffectEditor.openModal(null,192,208)`);
assert.match(mol('EffectEditor.text()'),/^source-1=192 208 -16 -16 16 16 1$/m);
assert.match(mol('EffectEditor.text()'),/^projection=1 8$/m);
assert.match(mol('EffectEditor.text()'),/^receivers=7$/m);
mol(`EffectEditor.editEmitter(EffectEditor.selected(),{'molten-surface':'0.7 8 360 6 4 0.6','molten-bursts':'2 240 0.4 28 4'});$('#effectInspectorApply').onclick()`);
const moltenSaved=mol('EffectEditor.text()');assert.match(moltenSaved,/^molten-bursts=2 240 0.4 28 4$/m);
mol('undo()');assert.doesNotMatch(mol('EffectEditor.text()'),/\[field:/);mol('redo()');assert.equal(mol('EffectEditor.text()'),moltenSaved);
console.log('Molten lava source placement, surface/burst controls, receiver flags, export and undo passed');

// Multiple runtime actors share one authored definition in the source picker.
bir(`globalThis.bindingId=EffectEditor.selected();
 const bytes=new Uint8Array([0,102,108,97,109,101,0]);
 const api={memory:{buffer:bytes.buffer},RoomPreview_EffectCount:()=>2,RoomPreview_KindName:()=>1,
 RoomPreview_SourceValue:(i,f)=>({0:parseInt(bindingId.split(':').at(-1),16),1:99,2:120+i*16,3:100,5:1,9:64,10:96}[f]||0),
 RoomPreview_ReachSupported:()=>0,RoomPreview_MemberCount:()=>0};
 EffectEditor.updateSources(api)`);
assert.equal(bir('EffectEditor.mapEmitters().filter(e=>e.attached).length'),1);
assert.equal(bir('EffectEditor.selected()'),bir('bindingId'));
console.log('Multiple attached runtime instances retain one editable marker and selected definition');

const nativeTorchEditor=editor(fixture()),ntr=nativeTorchEditor.run;
ntr(`loadIniText('','native-torch-copy.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 const bytes=new Uint8Array([0,119,97,108,108,45,116,111,114,99,104,0]);
 const api={memory:{buffer:bytes.buffer},RoomPreview_EffectCount:()=>1,RoomPreview_KindName:()=>1,
 RoomPreview_SourceValue:(i,f)=>({0:123,1:99,2:80,3:120,8:1,9:32,10:32}[f]||0),
 RoomPreview_ReachSupported:()=>1,RoomPreview_MemberCount:()=>0};
 EffectEditor.updateSources(api);globalThis.nativeTorch=EffectEditor.mapEmitters().find(e=>e.kind==='wall-torch').id;
 EffectEditor.selectEmitter(nativeTorch);EffectEditor.editEmitter(nativeTorch,{reach:'1.5',color:'ddbb99','light-scenery':'0','light-player':'1','light-enemies':'0'});
 EffectEditor.copyEffects();EffectEditor.pasteEffects(200,140)`);
assert.match(ntr('EffectEditor.text()'),/\[emitter:[^\]]+:torch:/);
assert.match(ntr('EffectEditor.text()').split('[emitter:')[1],/^light-player=1$/m);
assert.match(ntr('EffectEditor.text()').split('[emitter:')[1],/^reach=1.5$/m);
console.log('Individual native torch copies preserve authored reach, tint and receiver settings');

ntr('EffectEditor.selectEmitter(EffectEditor.mapEmitters().find(e=>!e.native&&e.kind==="torch").id)');
assert.equal(ntr("$('#effectReach').disabled"),false,'copied torch reach is editable before rendering');

/* Camera-window origins are not source positions. A grouped shoreline has
 * one guide per receiver; moon sources belong on BG2, not the BG1 map top. */
const spatialEditor=editor(fixture()),sr=spatialEditor.run;
sr(`loadIniText('','spatial.ini');SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 SharedRoomPreview.marshFieldDefinition=()=>${JSON.stringify(marshData)};
 const spatialBuffer=new ArrayBuffer(200),names=['blood-water','blood-mist','wet-timber','marsh-air','moonlight','moon-cloud','moon-reflection'];
 const positions=[1,24,48,72,96,120,144];names.forEach((n,i)=>new Uint8Array(spatialBuffer).set(new TextEncoder().encode(n+'\\0'),positions[i]));
 globalThis.spatialShift=0;
 globalThis.spatialApi={memory:{buffer:spatialBuffer},RoomPreview_KindName:k=>positions[k],RoomPreview_ReachSupported:()=>0,
 RoomPreview_CatalogueCount:()=>7,RoomPreview_CatalogueValue:(i,f)=>[0xb1000000+i,i,128,0,768,512,0,0,1,1,i>=4?1:0][f],
 RoomPreview_CatalogueGuideCount:i=>i<4?2:1,RoomPreview_CatalogueGuideValue:(i,g,f)=>
  (i===0?[528+g*1000+spatialShift,499.5,704,23]:i===1?[528+g*1000+spatialShift,463,704,46]:
   i===2?[216+g*1000,401,16,2]:i===3?[200+g*1000,457,28,22]:i===4?[112,62,16,16]:i===5?[88,60,170,36]:[112,207,132,122])[f]};
 EffectEditor.updateCatalogue(spatialApi);`);
assert.equal(sr('EffectEditor.mapEmitters(0).length'),8);
assert(sr('EffectEditor.mapEmitters(0).every(e=>e.y>400&&!e.kind.startsWith("moon"))'));
assert.equal(sr('EffectEditor.mapEmitters(1).length'),3,'moon, cloud and reflected-water guides live on BG2');
assert.equal(sr('EffectEditor.mapEmitters(1).find(e=>e.kind==="moonlight").x'),112);
sr(`EffectEditor.openModal('source:01:01:0:blood-water:b1000000');$('#effectDefinitionCreate').onclick();
 EffectEditor.editEmitter(EffectEditor.selected(),{'span-1':'192 880'});spatialShift=8;EffectEditor.updateCatalogue(spatialApi);`);
assert.equal(sr('EffectEditor.mapEmitters(0).find(e=>e.kind==="blood-water").x'),536,'guides refresh when the field changes');
sr(`$('#effectInspectorApply').onclick();EffectEditor.removeEffect('field:01:01:0:marsh-field:b1000000')`);
assert(sr('EffectEditor.mapEmitters(0).every(e=>!e.enabled)'),'linked field disable affects every terrain guide');
sr('undo()');assert(sr('EffectEditor.mapEmitters(0).every(e=>e.enabled)'));
console.log('Spatial shoreline, insect, timber and BG2 guides, field refresh and linked controls passed');
const floorGuideEditor=editor(fixture()),fgr=floorGuideEditor.run;
fgr(`loadIniText('','floor-guides.ini');setLayer(0);SharedRoomPreview.validateEffects=()=>{};
 const buffer=new TextEncoder().encode('\\0floor-mist\\0').buffer;
 globalThis.floorGuideY=1199;
 globalThis.floorApi={memory:{buffer},RoomPreview_KindName:()=>1,RoomPreview_ReachSupported:()=>0,
 RoomPreview_CatalogueCount:()=>2,RoomPreview_CatalogueMemberValue:()=>0,
 RoomPreview_CatalogueValue:(i,f)=>[0xc3020370+i,i,880+i*64,1216,64,34,0,0,1,1,0][f],
 RoomPreview_CatalogueGuideCount:()=>1,RoomPreview_CatalogueGuideValue:(i,g,f)=>[912+i*64,floorGuideY,64,34][f]};
 EffectEditor.updateCatalogue(floorApi);`);
assert.deepEqual(JSON.parse(fgr('JSON.stringify(EffectEditor.mapEmitters().map(e=>[e.x,e.y,e.width,e.height]))')),
 [[912,1199,64,34],[976,1199,64,34]],'native floor markers use supported span centres and height');
fgr(`EffectEditor.selectEmitter(EffectEditor.mapEmitters()[0].id);`);
assert.match(fgr("$('#effectSourceInfo').textContent"),/Collision-supported mist span/);
assert.match(fgr("$('#effectSourceInfo').textContent"),/912, 1199/);
fgr(`$('#effectEnabled').onchange({target:{checked:false}});floorGuideY=1183;EffectEditor.updateCatalogue(floorApi);`);
assert.equal(fgr('EffectEditor.mapEmitters()[0].enabled'),false);
assert.equal(fgr('EffectEditor.mapEmitters()[0].y'),1183,'refreshed floor guides replace stale catalogue positions');
assert.equal(fgr('EffectEditor.mapEmitters(1).length'),0,'floor mist is BG1 anchored');
console.log('Floor-mist supported footprints, refresh and per-span controls passed');
const regionGuideEditor=editor(fixture()),rgr=regionGuideEditor.run;
rgr(`loadIniText('','region-guides.ini');setLayer(0);room.bg[0].pagesWide=8;room.bg[0].pagesHigh=5;
 SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 const bytes=new Uint8Array(160),names=['cave-light','castle-sky','forest-leaves','forest-canopy'];
 names.forEach((name,i)=>bytes.set(new TextEncoder().encode(name+'\\0'),i*32+1));
 const api={memory:{buffer:bytes.buffer},RoomPreview_KindName:k=>k*32+1,RoomPreview_ReachSupported:()=>0,
 RoomPreview_CatalogueCount:()=>4,RoomPreview_CatalogueValue:(i,f)=>[100+i,i,0,0,768,544,0,0,i===2?2:1,1,i===1?2:0][f],
 RoomPreview_CatalogueGuideCount:i=>i===0?2:i===3?0:1,
 RoomPreview_CatalogueGuideValue:(i,g,f)=>(i===0?[400+g*500,600,300,200]:i===1?[112,62,68,56]:[512,256,1024,512])[f]};
 EffectEditor.updateCatalogue(api);`);
assert.equal(rgr('EffectEditor.mapEmitters(0).length'),3,'region guides replace camera-window marker origins');
assert.equal(rgr('EffectEditor.mapEmitters(1).length'),1,'castle sky is only on BG2');
assert.deepEqual(JSON.parse(rgr('JSON.stringify(EffectEditor.mapEmitters(1).map(e=>[e.kind,e.x,e.y]))')),
 [['castle-sky',112,62]]);
assert.deepEqual(JSON.parse(rgr('JSON.stringify(EffectEditor.mapEmitters(0).filter(e=>e.kind==="forest-leaves").map(e=>[e.x,e.width]))')),
 [[1024,2048]],'leaf guides retain native layer-to-map scale');
rgr(`EffectEditor.openModal('source:01:01:0:cave-light:00000064',905,600)`);
assert.match(rgr("$('#effectSourceInfo').textContent"),/900, 600/,'inspector describes the clicked region');
rgr(`$('#effectInspectorPreview').onclick()`);
assert.equal(rgr('nativeCamera.x'),772,'preview uses the clicked region, not the first member of its group');
assert.equal(rgr('nativeCamera.y'),488);
console.log('Atmosphere, leaf and BG2 region guides, no placeholder family markers and clicked-region preview passed');
const placedMarshEditor=editor(fixture()),pmr=placedMarshEditor.run;
pmr(`loadIniText('','placed-marsh.ini');SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 SharedRoomPreview.marshFieldDefinition=()=>${JSON.stringify(marshData)};EffectEditor.placeEmitter('marsh-field',96,160);`);
assert.equal(pmr('EffectEditor.mapEmitters(0).length'),1);
assert.equal(pmr('EffectEditor.mapEmitters(0)[0].x'),96);
assert.equal(pmr('EffectEditor.mapEmitters(0)[0].y'),160);

/* Ray footprints and gestures must share direction and respect layer scaling.
 * Shift resets are edits, not range dragging or accumulating another undo. */
const shapes=editor(fixture()),shr=shapes.run;
shr(`loadIniText('','shape.ini');setLayer(0);SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
  EffectEditor.placeEmitter('light-fan',200,100);$('#emitterMapEdit').onclick();view={x:0,y:0,scale:1};`);
const sid=shr('EffectEditor.selected()');
shr(`EffectEditor.editEmitter(EffectEditor.selected(),{angle:45,fan:60,width:100,height:160});`);
assert.equal(shr('EffectEditor.mapEmitters()[0].rotatable'),true);
assert(shr('EffectGeometry.rayPoint(EffectEditor.mapEmitters()[0],1).x')>300);
assert(shr('EffectGeometry.contains(EffectEditor.mapEmitters()[0],{x:300,y:180})'));
assert(!shr('EffectGeometry.contains(EffectEditor.mapEmitters()[0],{x:160,y:40})'));
const rh=shr('EffectGeometry.rotation(EffectEditor.mapEmitters()[0],view.scale)');
const beforeRotate=shr('EffectEditor.text()'),beforeRotateUndo=shr('undoStack.length');
shr(`EmitterMapTools.begin({clientX:${rh.x},clientY:${rh.y}});EmitterMapTools.move({clientX:248,clientY:100});`);
assert.equal(shr('EffectEditor.text()'),beforeRotate,'rotation is a draft until release');
shr('EmitterMapTools.finish()');assert.match(shr('EffectEditor.text()'),/angle=90/);
assert.equal(shr('undoStack.length'),beforeRotateUndo+1);
shr('undo()');assert.equal(shr('EffectEditor.text()'),beforeRotate);shr('redo()');
shr(`EmitterMapTools.begin({clientX:248,clientY:100,shiftKey:true});EmitterMapTools.finish()`);
assert.doesNotMatch(shr('EffectEditor.text()'),/^angle=/m,'rotation resets to the placed default');
shr(`EffectEditor.openModal(EffectEditor.selected());$('#emitterwidth').listeners.pointerdown({shiftKey:true,preventDefault(){},stopPropagation(){}});`);
assert.match(shr('EffectEditor.text()'),/width=96/);
shr(`$('#effectInspectorClose').onclick()`);assert.match(shr('EffectEditor.text()'),/width=100/);
shr(`$('#emitterwidth').listeners.pointerdown({shiftKey:true,preventDefault(){},stopPropagation(){}});`);
assert.match(shr('EffectEditor.text()'),/width=96/);
const once=shr('undoStack.length');
shr(`$('#emitterwidth').listeners.pointerdown({shiftKey:true,preventDefault(){},stopPropagation(){}});`);
assert.equal(shr('undoStack.length'),once,'resetting a default does not add undo');
shr(`EffectEditor.editEmitter(EffectEditor.selected(),{x:240,y:120});EmitterMapTools.begin({clientX:240,clientY:120,shiftKey:true});EmitterMapTools.finish()`);
assert.equal(shr('EffectEditor.mapEmitters()[0].x'),200);
assert.equal(shr('EffectEditor.mapEmitters()[0].y'),100);
const forestShape=shr(`({x:100,y:0,width:80,height:300,guide:[1,.6,.8,1.1,0],angle:0,scaleX:2,scaleY:1,rotatable:true})`);
shr(`const forestShape=${JSON.stringify(forestShape)};`);
assert.equal(shr('EffectGeometry.rayPoint(forestShape,1).x'),-260);
assert(Math.abs(shr('EffectGeometry.angleAt(forestShape,EffectGeometry.rotation({...forestShape,angle:12},1))')-12)<1e-10);
shr(`EmitterMapTools.draw(cvs.getContext('2d'),view,{width:960,height:640})`);
// Native offsets reset to inherited defaults even when a nonzero override existed.
nr(`$('#nativeAngle').listeners.pointerdown({shiftKey:true,preventDefault(){},stopPropagation(){}})`);
assert.doesNotMatch(nr('EffectEditor.text()'),/^angle=/m);
// Complete vector components reset independently, without disturbing siblings.
fr(`EffectEditor.selectEmitter('field:01:01:0:ray-field:46000000');EffectEditor.editEmitter(EffectEditor.selected(),{'ray-1':'1000 70 .6 .4 1 0'});EffectEditor.resetValues(EffectEditor.selected(),['ray-1'],1);`);
assert.match(fr('EffectEditor.text()'),new RegExp('ray-1=1000 '+fieldData.match(/^ray-1=\S+ (\S+)/m)[1]+' .6 .4 1 0'));
console.log('Directional footprints, scaled native angles, rotation drafts/undo, Shift resets and modal cancellation passed');

shr(`$('#emitterwidth').value='999';$('#emitterwidth').listeners.click({shiftKey:true,preventDefault(){},stopPropagation(){}})`);
assert.equal(Number(shapes.elements.get('#emitterwidth').value),96,'reset discards uncommitted text even when the document is already at its default');

fr(`EffectEditor.editEmitter(EffectEditor.selected(),{'ray-count':2});EffectEditor.resetValues(EffectEditor.selected(),['ray-count']);`);
assert.match(fr('EffectEditor.text()'),/^ray-count=12$/m);
assert.match(fr('EffectEditor.text()'),new RegExp('^'+fieldData.match(/^ray-12=.*$/m)[0]+'$','m'));

/* Shipped compositions use ordinary map markers, not room-control placeholders.
 * Their untouched document survives import, and each brazier remains independently
 * movable/resettable instead of disappearing inside a complete field definition. */
const kassandoraEffects=fs.readFileSync(path.join(root,'action-effects.ini'),'utf8');
const shippedEmitters=[...kassandoraEffects.matchAll(/^\[(emitter:03:([\da-f]+):(\d+):([a-z-]+):[\da-f]+)\]\n([^[]*)/gm)]
 .map(m=>({id:m[1],room:parseInt(m[2],16),terrain:Number(m[3]),kind:m[4],
  values:Object.fromEntries([...m[5].matchAll(/^([\w-]+)=(.*)$/gm)].map(v=>[v[1],v[2]]))}));
for(let map=1;map<=6;++map)for(let terrain=0;terrain<3;++terrain) {
 const data=fixture();data.rooms=[{...data.rooms[0],group:3,map}];
 const {run}=editor(data);
 run(`SharedRoomPreview.validateEffects=()=>{};terrainProfile=${terrain};room=terrainRoom(DATA.rooms[0]);
  EffectEditor.loadDocument(${JSON.stringify(kassandoraEffects)});`);
 const markers=JSON.parse(run('JSON.stringify([...EffectEditor.mapEmitters(0),...EffectEditor.mapEmitters(1)])'));
 const expected=shippedEmitters.filter(e=>e.room===map&&e.terrain===terrain);
 assert.equal(markers.length,expected.length,`Kassandora ${map}/${terrain}: every emitter has a marker`);
 for(const e of expected) {
  const marker=markers.find(m=>m.id===e.id);assert(marker);
  const attached=!!e.values['actor-target'];
  const reference=attached?JSON.parse(run('JSON.stringify(actor)')):{x:0,y:0};
  assert.deepEqual([marker.x,marker.y],[Number(e.values.x)+reference.x,Number(e.values.y)+reference.y]);
  assert.equal(marker.attached,attached);
  assert.equal(marker.layer,e.values.anchor==='bg2-point'?1:0);
  assert(marker.movable);
 }
 assert.equal(run('EffectEditor.text()'),kassandoraEffects);
 const torch=markers.find(m=>m.kind==='torch');
 if(torch) {
  run(`EffectEditor.editEmitter(${JSON.stringify(torch.id)},{x:${torch.x+17},y:${torch.y-9}})`);
  assert.equal(run(`EffectEditor.mapEmitters(0).find(e=>e.id===${JSON.stringify(torch.id)}).x`),torch.x+17);
  run(`EffectEditor.resetHandle(EffectEditor.mapEmitters(0).find(e=>e.id===${JSON.stringify(torch.id)}),'position')`);
  assert.equal(run(`EffectEditor.mapEmitters(0).find(e=>e.id===${JSON.stringify(torch.id)}).x`),torch.x);
  run('undo()');assert.equal(run(`EffectEditor.mapEmitters(0).find(e=>e.id===${JSON.stringify(torch.id)}).x`),torch.x+17);
 }
}
console.log('Kassandora shipped effects: all six rooms/three terrains have exact layer/position markers; braziers move, reset and undo independently');

const moundUi=editor(fixture()),moundRun=moundUi.run;
moundRun(`SharedRoomPreview.validateEffects=()=>{};EffectEditor.loadDocument('[effects]\\nversion=1\\n');
 EffectEditor.placeEmitter('stage:antlion-dust',2656,720);`);
assert.match(moundRun('EffectEditor.text()'),/^x=0$/m);
assert.match(moundRun('EffectEditor.text()'),/^y=-16$/m);
assert.match(moundRun('EffectEditor.text()'),/^actor-state=5,5$/m);
assert.equal(moundRun('EffectEditor.mapEmitters(0)[0].attached'),true);

// Ground cloud paths remain ordinary editable, copyable recipes. Drawing
// replaces the selected cloud path rather than creating an unrelated wet edge.
const groundUi=editor(fixture()),gr=groundUi.run;
gr(`SharedRoomPreview.validateEffects=()=>{};SharedRoomPreview.validatePolicyDocument=()=>{};
 EffectEditor.loadDocument('[effects]\\nversion=1\\n');EffectEditor.placeEmitter('preset:ground-dust',160,128);
 EffectEditor.selectEmitter(EffectEditor.mapEmitters(0).find(e=>e.kind==='cloud-bank').id);`);
assert.equal(groundUi.elements.get('#contourControls').hidden,false);
assert.equal(groundUi.elements.get('#emitterCarry').disabled,false);
assert.equal(groundUi.elements.get('#emitterGroundDepth').disabled,false);
assert.equal(groundUi.elements.get('#emitterTwinkle').disabled,false);
assert.equal(groundUi.elements.get('#emitterparticles').disabled,false);
assert.equal(groundUi.elements.get('#emitterTravelX').disabled,true);
assert.equal(groundUi.elements.get('#emitterWake').disabled,false);
assert.equal(groundUi.elements.get('#emitterLightResponse').disabled,false);
const groundId=gr('EffectEditor.selected()'),groundInitial=gr('EffectEditor.text()');
assert.equal(gr('EffectGeometry.outline(EffectEditor.mapEmitters(0).find(e=>e.id===EffectEditor.selected())).length'),22);
gr(`EffectEditor.editEmitter(EffectEditor.selected(),{width:160});`);
assert.match(gr('EffectEditor.text()'),/points=-80,24 -64,24/);
gr(`EffectEditor.resetHandle(EffectEditor.mapEmitters(0).find(e=>e.id===EffectEditor.selected()),'size');`);
assert.equal(gr('EffectEditor.text()'),groundInitial);
gr(`$('#contourDraw').onclick();EffectEditor.paintContour([{x:240,y:120},{x:160,y:96},{x:80,y:144}]);`);
assert.equal(gr('EffectEditor.mapEmitters(0).length'),1);
assert.equal(gr('EffectEditor.selected()'),groundId);
assert.match(gr('EffectEditor.text()'),/points=-80,24 0,-24 80,0/);
assert.doesNotMatch(gr('EffectEditor.text()'),/wet-contour:/);
gr('undo()');assert.equal(gr('EffectEditor.text()'),groundInitial);
gr(`EffectEditor.copyEffects();EffectEditor.pasteEffects(400,128);`);
assert.equal(gr('EffectEditor.mapEmitters(0).filter(e=>e.kind==="cloud-bank").length'),2);
gr(`$('#emitterPoints').onchange({target:{value:''}});`);
assert.equal(gr('EffectEditor.mapEmitters(0).find(e=>e.id===EffectEditor.selected()).points'),'');
assert.equal(groundUi.elements.get('#emitterCarry').disabled,true);
assert.equal(groundUi.elements.get('#emitterGroundDepth').disabled,true);
assert.equal(groundUi.elements.get('#emitterparticles').disabled,true);
gr('undo()');assert.equal(groundUi.elements.get('#emitterCarry').disabled,false);
assert.equal(gr('EffectEditor.mapEmitters(0).find(e=>e.id===EffectEditor.selected()).carry'),140);
gr(`EffectEditor.placeEmitter('preset:snow-drift',160,128);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(Number(groundUi.elements.get('#emitterGroundDepth').value),4);
assert.equal(Number(groundUi.elements.get('#emitterGroundWidth').value),8);
assert.equal(groundUi.elements.get('#emitterGroundWidth').disabled,false);
for(const id of ['#emitterCarry','#emitterStrands','#emitterSoftness'])assert.equal(groundUi.elements.get(id).disabled,true);
gr(`$('#emitterGroundDepth').onchange({target:{value:'0'}});`);
assert.equal(Number(groundUi.elements.get('#emitterGroundWidth').value),0);
assert.equal(groundUi.elements.get('#emitterGroundWidth').disabled,true);
for(const id of ['#emitterCarry','#emitterStrands','#emitterSoftness'])assert.equal(groundUi.elements.get(id).disabled,false);
gr('undo()');
assert.match(gr('EffectEditor.text()'),/^wake=\.9$/m);
gr(`$('#contourDraw').onclick();EffectEditor.paintContour([{x:80,y:144},{x:240,y:144}]);`);
assert.match(gr('EffectEditor.text()'),/^wake=\.9$/m);
assert.match(gr('EffectEditor.text()'),/^canopy-response=\.65$/m);
assert.match(gr('EffectEditor.text()'),/^ground-depth=4$/m);
assert.match(gr('EffectEditor.text()'),/^ground-width=8$/m);
gr(`$('#emitterGroundWidth').onchange({target:{value:'10'}});`);
gr(`$('#emitterGroundDepth').onchange({target:{value:'3.5'}});EffectEditor.copyEffects();EffectEditor.pasteEffects(400,128);`);
assert.equal((gr('EffectEditor.text()').match(/^ground-depth=3.5$/gm)||[]).length,2);
assert.equal((gr('EffectEditor.text()').match(/^ground-width=10$/gm)||[]).length,2);
gr(`EffectEditor.editEmitter(EffectEditor.selected(),{placement:'playfield'});`);
assert.equal(Number(groundUi.elements.get('#emitterGroundDepth').value),0);
assert.equal(Number(groundUi.elements.get('#emitterGroundWidth').value),0);
gr(`$('#emitterGroundDepth').onchange({target:{value:'4'}});`);
assert.equal(groundUi.elements.get('#emitterPlacement').value,'foreground');
gr(`$('#emitterPoints').onchange({target:{value:''}});`);
assert.equal(Number(groundUi.elements.get('#emitterGroundDepth').value),0);
gr('undo()');
gr(`$('#emitterWake').onchange({target:{value:'.6'}});`);
assert.match(gr('EffectEditor.text()'),/^wake=\.6$/m);
assert.doesNotMatch(gr('EffectEditor.text()'),/^rolling=/m);
gr(`EffectEditor.placeEmitter('torch',96,128);EffectEditor.selectEmitter(EffectEditor.mapEmitters(0).find(e=>e.kind==='torch').id);`);
assert.equal(groundUi.elements.get('#emitterparticles').disabled,false);
assert.equal(Number(groundUi.elements.get('#emitterparticles').value),0);
assert.equal(groundUi.elements.get('#emitterTravelX').disabled,false);
gr(`EffectEditor.editEmitter(EffectEditor.selected(),{particles:12,lifetime:480,'color-end':'d9a35c'});EffectEditor.copyEffects();EffectEditor.pasteEffects(256,128);`);
assert.equal(gr('EffectEditor.mapEmitters(0).filter(e=>e.kind==="torch").length'),2);
assert.equal((gr('EffectEditor.text()').match(/^particles=12$/gm)||[]).length,2);
console.log('Ground dust: visible path guides, tracing, resize/reset, copy/paste and free-cloud conversion passed');

// Glow/dew presets are ordinary editor records, including copy and saved controls.
const lifeUi=editor(fixture()),lr=lifeUi.run;
lr(`SharedRoomPreview.validateEffects=()=>{};SharedRoomPreview.validatePolicyDocument=()=>{};
 EffectEditor.loadDocument('[effects]\\nversion=1\\n');EffectEditor.placeEmitter('preset:wisps',160,128);
 EffectEditor.selectEmitter(EffectEditor.mapEmitters(0)[0].id);`);
assert.equal(lifeUi.elements.get('#emitterGlowStyle').value,'wisps');
assert.equal(lifeUi.elements.get('#emitterTrail').disabled,false);
assert.equal(lifeUi.elements.get('#emitterChorus').disabled,true);
assert.doesNotMatch(lr('EffectEditor.text()'),/^pattern=/m);
lr(`EffectEditor.copyEffects();EffectEditor.pasteEffects(320,128);`);
assert.equal(lr('EffectEditor.mapEmitters(0).length'),2);
assert.equal((lr('EffectEditor.text()').match(/^glow-style=wisps$/gm)||[]).length,2);
lr(`EffectEditor.placeEmitter('preset:moss',192,200);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(lifeUi.elements.get('#emitterGlowStyle').value,'moss');
assert.equal(lifeUi.elements.get('#emitterTravelX').disabled,true);
assert.equal(lifeUi.elements.get('#emitterTrail').disabled,true);
lr(`EffectEditor.placeEmitter('preset:dew',224,144);EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(lifeUi.elements.get('#emitterActivity').disabled,false);
assert.equal(lifeUi.elements.get('#emitterRipple').disabled,false);
assert.equal(lifeUi.elements.get('#emitterLightResponse').disabled,false);
assert.equal(lifeUi.elements.get('#emitterRipple').value,'0','placing dew never assumes there is water below');
lr(`$('#emitterRipple').value='1';$('#emitterRipple').onchange({target:$('#emitterRipple')});`);
assert.match(lr('EffectEditor.text()'),/^ripple=1$/m);
console.log('Swamp life editor: glow styles, trails, moss movement lock, dew endpoints and copy/paste passed');

const caveUi=editor(fixture()),caveRun=caveUi.run;
caveRun(`SharedRoomPreview.validateEffects=()=>{};SharedRoomPreview.validatePolicyDocument=()=>{};
 EffectEditor.loadDocument('[effects]\\nversion=1\\n');EffectEditor.placeEmitter('preset:rock-vent',160,128);
 EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(caveUi.elements.get('#emitterPlume').value,'1');
assert.equal(caveUi.elements.get('#emitterActivity').disabled,false);
assert.equal(caveUi.elements.get('#emitterRolling').disabled,true);
assert.equal(caveUi.elements.get('#emitterGust').disabled,true);
assert.match(caveRun('EffectEditor.text()'),/^plume=1$/m);
caveRun(`EffectEditor.copyEffects();EffectEditor.pasteEffects(320,128);`);
assert.equal((caveRun('EffectEditor.text()').match(/^plume=1$/gm)||[]).length,2);
caveRun(`EffectEditor.loadDocument(EffectEditor.text());EffectEditor.placeEmitter('preset:falling-grit',224,128);
 EffectEditor.selectEmitter(EffectEditor.selected());`);
assert.equal(caveUi.elements.get('#emitterDebris').value,'1');
assert.equal(caveUi.elements.get('#emitterLanding').value,'1');
assert.equal(caveUi.elements.get('#emitterRipple').disabled,true);
assert.equal(caveUi.elements.get('#emitterLanding').disabled,false);
caveRun(`$('#emitterLanding').value='2';$('#emitterLanding').onchange({target:$('#emitterLanding')});`);
assert.match(caveRun('EffectEditor.text()'),/^landing=2$/m);
caveRun(`$('#emitterDebris').value='0';$('#emitterDebris').onchange({target:$('#emitterDebris')});`);
assert.doesNotMatch(caveRun('EffectEditor.text()'),/^landing=/m);
assert.equal(caveUi.elements.get('#emitterRipple').disabled,false);
console.log('Cave life editor: vent/grit presets, compatible controls, copy, reload and stone/lava impacts passed');

const pathUi=editor(fixture()),pathRun=pathUi.run;
pathRun(`SharedRoomPreview.validateEffects=()=>{};SharedRoomPreview.validatePolicyDocument=()=>{};
 EffectEditor.loadDocument('[effects]\\nversion=1\\n');EffectEditor.placeEmitter('particle-path',160,128);
 EffectEditor.selectEmitter(EffectEditor.mapEmitters(0).find(e=>e.kind==='particle-path').id);`);
assert.equal(pathUi.elements.get('#emitterActivity').disabled,false);
assert.equal(pathUi.elements.get('#emitterGust').disabled,false);
assert.equal(pathUi.elements.get('#emitterTravelX').disabled,true);
const pathInitial=pathRun('EffectEditor.text()');
pathRun(`$('#contourDraw').onclick();EffectEditor.paintContour([{x:240,y:100},{x:160,y:128},{x:80,y:150}]);`);
assert.equal(pathRun('EffectEditor.mapEmitters(0).length'),1);
assert.match(pathRun('EffectEditor.text()'),/points=80,-25 0,3 -80,25/);
pathRun(`EffectEditor.editEmitter(EffectEditor.selected(),{width:82});`);
assert.match(pathRun('EffectEditor.text()'),/points=40,-25 0,3 -40,25/);
pathRun('undo();undo()');assert.equal(pathRun('EffectEditor.text()'),pathInitial);
pathRun(`EffectEditor.copyEffects();EffectEditor.pasteEffects(400,128);`);
assert.equal(pathRun('EffectEditor.mapEmitters(0).filter(e=>e.kind==="particle-path").length'),2);
pathRun(`EffectEditor.placeEmitter('torch',96,128);EffectEditor.selectEmitter(EffectEditor.mapEmitters(0).find(e=>e.kind==='torch').id);`);
assert.equal(pathUi.elements.get('#emitterShadows').disabled,false);
pathRun(`EffectEditor.editEmitter(EffectEditor.selected(),{shadows:1});`);assert.match(pathRun('EffectEditor.text()'),/shadows=1/);
pathRun(`setLayer(1);EffectEditor.placeEmitter('heat-haze',256,192);EffectEditor.selectEmitter(EffectEditor.mapEmitters(1).find(e=>e.kind==='heat-haze').id);`);
assert.equal(pathUi.elements.get('#emitterAmplitude').disabled,false);
assert.equal(pathUi.elements.get('#effectColor').disabled,true);
assert.match(pathRun('EffectEditor.text()'),/anchor=bg2-point/);
pathRun(`setLayer(0);EffectEditor.placeEmitter('heat-haze',128,96);EffectEditor.selectEmitter(EffectEditor.mapEmitters(0).find(e=>e.kind==='heat-haze').id);`);
assert.equal(pathUi.elements.get('#emitterAnchor').disabled,false);
pathRun(`EffectEditor.editEmitter(EffectEditor.selected(),{width:176,height:128,amplitude:2.2});`);
assert.match(pathRun('EffectEditor.text()'),/anchor=bg1/);
assert.match(pathRun('EffectEditor.text()'),/amplitude=2.2/);
console.log('Particle routes, torch shadows and editable BG1/BG2 heat controls passed');

// Region handles edit the same complete fields consumed by native and WASM.
const resizeRegions=editor(fixture()),rsize=resizeRegions.run;
rsize(`loadIniText('','resize-regions.ini');setLayer(0);
 SharedRoomPreview.validatePolicyDocument=()=>{};SharedRoomPreview.validateEffects=()=>{};
 SharedRoomPreview.castleFieldDefinition=()=>${JSON.stringify(castleData.replace('floor=0 0 0','floor=160 640 208'))};
 SharedRoomPreview.atmosphereFieldDefinition=()=>${JSON.stringify(atmosphereData)};
 const regionBytes=new Uint8Array(80);
 ['castle-mist','cave-light'].forEach((s,i)=>regionBytes.set(new TextEncoder().encode(s+'\\0'),1+32*i));
 const regionApi={memory:{buffer:regionBytes.buffer},RoomPreview_KindName:k=>1+32*k,RoomPreview_ReachSupported:()=>0,
 RoomPreview_CatalogueCount:()=>2,RoomPreview_CatalogueValue:(i,f)=>[100+i,i,0,0,768,544,0,0,1,1,0][f],
 RoomPreview_CatalogueGuideCount:i=>i?2:1,RoomPreview_CatalogueGuideValue:(i,g,f)=>[100,100,100,100][f]};
 EffectEditor.updateCatalogue(regionApi);`);
const regionBefore=rsize('EffectEditor.text()'),regionMapBefore=rsize('mergeDioramaIni()');
const mistBounds=JSON.parse(rsize('JSON.stringify(EffectEditor.mapEmitters().find(e=>e.kind==="castle-mist"))'));
assert.equal(mistBounds.anchorY,1);assert.equal(mistBounds.height,18);
assert(mistBounds.resizeWidth&&mistBounds.resizeHeight&&mistBounds.movable);
rsize(`EffectEditor.editEmitter('${mistBounds.id}',{height:50,width:640},'resize castle mist')`);
const mistResized=JSON.parse(rsize('JSON.stringify(EffectEditor.mapEmitters().find(e=>e.kind==="castle-mist"))'));
assert.equal(mistResized.y,mistBounds.y,'enlarging mist cannot lift it off its floor');
assert.equal(mistResized.height,50);assert.equal(mistResized.width,640);
assert.match(rsize('EffectEditor.text()'),/\[field:01:01:0:castle-field:/);
assert.equal(rsize('mergeDioramaIni()'),regionMapBefore);
rsize('undo()');assert.equal(rsize('EffectEditor.text()'),regionBefore);
rsize('redo()');
rsize(`EffectEditor.openModal('${mistBounds.id}',${mistBounds.x},${mistBounds.y});`);
assert.equal(resizeRegions.elements.get('#effectRegionControls').hidden,false);
rsize(`$('#effectRegionHeight').value='66';$('#effectRegionHeight').onchange({target:$('#effectRegionHeight')});`);
assert.equal(rsize('EffectEditor.mapEmitters().find(e=>e.kind==="castle-mist").height'),66);
rsize(`$('#effectInspectorClose').onclick();`);
assert.equal(rsize('EffectEditor.mapEmitters().find(e=>e.kind==="castle-mist").height'),50,'Cancel restores the whole linked field');
rsize(`EffectEditor.resetHandle(EffectEditor.mapEmitters().find(e=>e.kind==='castle-mist'),'size')`);
assert.equal(rsize('EffectEditor.mapEmitters().find(e=>e.kind==="castle-mist").height'),18);
const lightRegions=JSON.parse(rsize('JSON.stringify(EffectEditor.mapEmitters().filter(e=>e.kind==="cave-light"))'));
assert.equal(lightRegions.length,2);
rsize(`EffectEditor.selectEmitter('${lightRegions[1].id}',false,1);
 EffectEditor.editEmitter('${lightRegions[1].id}',{width:${lightRegions[1].width*1.5},height:${lightRegions[1].height*1.5}});`);
const lightAfter=JSON.parse(rsize('JSON.stringify(EffectEditor.mapEmitters().filter(e=>e.kind==="cave-light"))'));
assert.equal(lightAfter[0].width,lightRegions[0].width,'second-region handles must not modify the first region');
assert(Math.abs(lightAfter[1].width-lightRegions[1].width*1.5)<.01);
assert.equal(lightAfter[1].height,lightRegions[1].height*1.5);
assert.equal(rsize('EffectEditor.selectedGuide()'),1);
rsize(`regionApi.RoomPreview_CatalogueGuideValue=(i,g,f)=>[100,100,i===1&&g===0?0:100,100][f];
 EffectEditor.updateCatalogue(regionApi);`);
assert.equal(rsize('EffectEditor.mapEmitters().filter(e=>e.kind==="cave-light")[0].guideIndex'),1,
 'filtered-out source guides cannot renumber the surviving editable region');

const contours=editor(fixture()),ctr=contours.run;
ctr(`loadIniText('','wet-contour-resize.ini');setLayer(0);SharedRoomPreview.validateEffects=()=>{};
 EffectEditor.placeEmitter('wet-contour',128,160);EffectEditor.editEmitter(EffectEditor.selected(),{width:192,height:128});`);
assert.match(ctr('EffectEditor.text()'),/points=-64,0 64,0/,'resizing the wet contour changes its actual path');
ctr(`EffectEditor.resetHandle(EffectEditor.mapEmitters()[0],'size')`);
assert.doesNotMatch(ctr('EffectEditor.text()'),/points=/,'reset restores the inherited contour');
console.log('Field-region resizing: floor anchoring, complete-field export, numeric controls, cancel/reset/undo, independent guides and wet-contour paths passed.');

nr(`EffectEditor.restore('[effects]\\nversion=1\\n[source:01:01:0:forest-forward:0]\\nlight-scenery=0\\nlight-player=1\\nlight-enemies=0\\n');
 EffectEditor.selectEmitter('member:01:01:0:forest-forward:00000001');`);
assert.equal(nr("$('#effectLightTargets').checked"),false);
assert.equal(nr("$('#effectLightPlayer').checked"),true);
assert.equal(nr("$('#effectLightEnemies').checked"),false);
nr(`$('#effectLightTargets').checked=true;$('#effectLightTargets').onchange();
 $('#effectLightEnemies').checked=true;$('#effectLightEnemies').onchange();`);
const savedMember=nr('EffectEditor.text()').split('[member:')[1];
assert.match(savedMember,/light-scenery=0\nlight-player=1\nlight-enemies=1/);
nr(`$('#effectLightTargets').checked=false;$('#effectLightTargets').onchange()`);
assert.equal(nr("$('#effectLightEnemies').checked"),false,'clearing member override restores the parent target mask');
console.log('Individual ray receiver controls inherit, override, export and restore the parent mask.');
