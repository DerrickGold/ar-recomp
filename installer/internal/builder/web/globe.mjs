// The native world-navigation renderer uses two stereographic charts.
// Bake their inverse once into a longitude strip, then rotate by changing
// the column offset. This works in WebViews without WebGL or a game process.
const size=1024, width=2*size, diameter=512;
const chartSize=size/2;
const tau=2*Math.PI;
export const revolution=36000;

export function longitude(t, hasBack) {
  // Keep the first continent facing the player when it is the only one.
  if(!hasBack) return .24*Math.sin(t*tau/24000);
  const phase=tau*(t%revolution)/revolution;
  return phase-.22*Math.sin(2*phase);
}

async function chart(digest,side) {
  if(!/^[0-9a-f]{64}$/.test(digest)) throw Error("Invalid scenery revision");
  const image=new Image();
  image.src="scene-world.png?side="+side+"&v="+digest;
  await image.decode();
  if(image.naturalWidth!==size || image.naturalHeight!==size) throw Error("Invalid map dimensions");
  const scratch=document.createElement("canvas");
  // Average the native texels once to reduce shimmer as the coasts turn.
  scratch.width=scratch.height=chartSize;
  const ctx=scratch.getContext("2d");
  ctx.fillStyle="rgb(32,83,182)";
  ctx.fillRect(0,0,chartSize,chartSize);
  ctx.drawImage(image,0,0,chartSize,chartSize);
  return ctx.getImageData(0,0,chartSize,chartSize).data;
}

// SimWorldNavigationGlobe_SourceAtRadius uses 48 tiles at 8 pixels per tile.
// The sequel chart faces the opposite direction and is enlarged by 15%
// in WorldNavigationImports_ChartPoint. Outside both charts is shared ocean.
function surface(front,back) {
  const pixels=new Uint8ClampedArray(width*size*4);
  const sin=new Float64Array(width), cos=new Float64Array(width);
  for(let i=0;i<width;i++){
    const a=(i-size)*tau/width;
    sin[i]=Math.sin(a); cos[i]=Math.cos(a);
  }
  for(let y=0;y<size;y++){
    const lat=(y-size/2)*Math.PI/size, h=Math.sin(lat), r=Math.cos(lat);
    for(let x=0;x<width;x++){
      const opposite=cos[x]<0, src=opposite?back:front;
      const k=(chartSize*48/64)/((1+Math.abs(cos[x])*r)*(opposite?1.15:1));
      const u=Math.floor(chartSize/2+(opposite?-1:1)*k*sin[x]*r), v=Math.floor(chartSize/2+k*h);
      const dst=(y*width+x)*4, from=(v*chartSize+u)*4;
      if(src&&u>=0&&u<chartSize&&v>=0&&v<chartSize){
        pixels[dst]=src[from];pixels[dst+1]=src[from+1];pixels[dst+2]=src[from+2];
      }else{
        pixels[dst]=32;pixels[dst+1]=83;pixels[dst+2]=182;
      }
    }
  }
  return pixels;
}

// Screen-space coordinates and lighting are constant for a spinning globe.
// Store fractional longitude for smooth subpixel movement at low speed.
function projection() {
  const count=diameter*diameter;
  const source=new Int32Array(count), light=new Float32Array(count);
  const haze=new Float32Array(count), edge=new Uint8ClampedArray(count);
  for(let i=0;i<count;i++){
    const x=(i%diameter+.5)*2/diameter-1, y=(Math.floor(i/diameter)+.5)*2/diameter-1;
    const d=x*x+y*y;
    if(d>=1) continue;
    const z=Math.sqrt(1-d);
    const row=Math.floor((.5+Math.asin(y)/Math.PI)*size);
    source[i]=(row*width+size+Math.atan2(x,z)*width/tau)*256;
    const sun=.54*x-.60*y+.59*z;
    const rim=(1-z)**3;
    light[i]=(.49+.69*Math.max(0,sun))*(1-.52*rim);
    haze[i]=(.045+rim*.82)*(.66+.52*sun)+.13*Math.max(0,sun)**8;
    edge[i]=Math.min(1,(1-d)*diameter/4)*255;
  }
  return {source,light,haze,edge};
}

export async function loadGlobe(world,backWorld) {
  const [front,back]=await Promise.all([chart(world,"front"),
    backWorld?chart(backWorld,"back").catch(()=>null):null]);
  const map=surface(front,back);
  const {source,light,haze,edge}=projection();
  const frame=new ImageData(diameter,diameter), data=frame.data;
  return {
    world,backWorld:back?backWorld:undefined,diameter,
    draw(context,t){
      const shift=Math.round(longitude(t,!!back)*width/tau*256);
      for(let i=0;i<source.length;i++){
        if(!edge[i]) continue;
        const column=(source[i]+shift)>>8;
        const frac=((source[i]+shift)&255)/256;
        const row=(source[i]>>8)&~(width-1);
        const a=(row+(column&(width-1)))*4, b=(row+((column+1)&(width-1)))*4;
        const l=light[i], m=haze[i], p=4*i;
        data[p]=(map[a]+(map[b]-map[a])*frac)*l+153*m;
        data[p+1]=(map[a+1]+(map[b+1]-map[a+1])*frac)*l+212*m;
        data[p+2]=(map[a+2]+(map[b+2]-map[a+2])*frac)*l+255*m;
        data[p+3]=edge[i];
      }
      context.putImageData(frame,0,0);
    }
  };
}
