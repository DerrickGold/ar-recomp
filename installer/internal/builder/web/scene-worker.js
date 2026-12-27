/* global ActionWebGL2Backend, SharedActionPreview, rendererData */
// Render one unmodified room frame away from the UI thread. Only extracted
// Fillmore layers are passed to this worker. No saved game or ROM is loaded.
"use strict";
importScripts("room-renderer.js");

const decode = text => Uint8Array.from(atob(text), c => c.charCodeAt(0));
const views = {
  clearing: [3657, 511, 952, .83],
  forest: [0, 315, 320, 1],
};

async function renderRoom(backend, view, layers) {
  const wasi = {fd_close:()=>0, fd_seek:()=>0, fd_write:()=>0,
    proc_exit:code=>{throw Error("Room renderer exited " + code);}};
  const {instance} = await WebAssembly.instantiate(decode(rendererData.wasm),
    {ar:backend.imports, wasi_snapshot_preview1:wasi});
  const api = instance.exports;
  backend.memory = api.memory;
  api._initialize?.();
  const gl = backend.gl;
  if (!api.DioramaPreview_Init(gl.getParameter(gl.MAX_TEXTURE_SIZE))) throw Error("Renderer unavailable");
  // Same v1 packet and C decoder as the action editor. Room 01:01 has
  // neither a raster effect nor an animated tile upload.
  const blobs = layers.map(decode);
  const packet = SharedActionPreview.encode({rasterWaveform:7}, blobs, {
    group:1, map:1, chars:0, palette:1, videoProfile:3, video:Array.from(blobs[2]),
    bg:[{pagesWide:16,pagesHigh:3,metatiles:5,map:6},
        {pagesWide:9,pagesHigh:2,metatiles:3,map:4}],
  });
  if (!SharedActionPreview.loadConfigured(api, packet, rendererData.scenery, 2))
    throw Error("Invalid Fillmore room");
  const effects = new TextEncoder().encode(rendererData.effects);
  new Uint8Array(api.memory.buffer, api.DioramaPreview_Input(), effects.length).set(effects);
  if (!api.RoomPreview_ConfigureEffects(effects.length) || !api.RoomPreview_Set3DMode(2) ||
      !api.RoomPreview_SetView(0,0,0,2,0)) throw Error("Invalid room settings");
  api.RoomPreview_EnableEffects(1);
  api.RoomPreview_ShowBackdrop(0);
  const [x,y,frame,zoom] = views[view];
  if (!api.RoomPreview_Render(x,y,frame,120,64,1280,840,zoom,0,0,1,0) ||
      gl.getError() || gl.isContextLost()) throw Error("Room render failed");
  return backend.canvas.convertToBlob({type:"image/png"});
}

self.onmessage = async ({data}) => {
  let backend;
  try {
    backend = new ActionWebGL2Backend(new OffscreenCanvas(1280,840), rendererData.shaders);
    self.postMessage(await renderRoom(backend, data.view, data.layers));
  } catch (error) {
    self.postMessage({error:error.message});
  } finally {
    backend?.dispose();
    self.close();
  }
};
