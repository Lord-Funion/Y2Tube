// Rebuild the Reborn launcher and 480 x 360 menu artwork with Node and sharp.
const sharp = require('sharp');
const fs = require('node:fs');
const path = require('node:path');
process.chdir(path.resolve(__dirname, '..'));
const designs = {
  y2tube: ['#FF5161','#CB1847',`
    <path d="M49 58H111" stroke="#fff" opacity=".57" stroke-width="9" stroke-linecap="round" transform="translate(0,-20)"/>
    <path d="M38 52H122" stroke="#fff" opacity=".82" stroke-width="9" stroke-linecap="round"/>
    <rect x="23" y="62" width="114" height="69" rx="17" fill="#fff"/>
    <path fill="#DD2445" d="M69 81Q66 79 66 83V110Q66 114 70 112L96 99Q100 97 96 94Z"/>`],
  reelay: ['#574BE8','#171343',`
    <defs>
      <linearGradient id="ribbon" x1=".05" y1="0" x2=".9" y2="1">
        <stop stop-color="#EDFEFF"/><stop offset=".46" stop-color="#70F6EF"/><stop offset="1" stop-color="#40ACFF"/>
      </linearGradient>
      <linearGradient id="tail" x1="0" y1="0" x2="1" y2="1">
        <stop stop-color="#3384D4"/><stop offset=".44" stop-color="#8BE8FF"/><stop offset="1" stop-color="#F3F7FF"/>
      </linearGradient>
    </defs>
    <path d="M88 95L121 124" stroke="url(#tail)" stroke-width="21" stroke-linecap="round"/>
    <path fill="url(#ribbon)" fill-rule="evenodd"
      d="M35 124V42Q35 26 51 26H83C141 26 142 104 84 104H56V124A10.5 10.5 0 0 1 35 124Z
         M56 47V83H83C111 83 111 47 83 47Z"/>
    <path fill="#FFFFFF" d="M69 56Q69 53 72 55L87 63Q90 65 87 67L72 75Q69 77 69 74Z"/>`],
  jellyfin: ['#222344','#0B1229',`
    <defs><linearGradient id="mark" x1="0" y1=".2" x2="1" y2=".78">
      <stop stop-color="#C387FF"/><stop offset="1" stop-color="#39CCFB"/></linearGradient></defs>
    <g fill="url(#mark)" fill-rule="evenodd">
      <path d="M80 20C65 20 17 110 23 124C28 136 132 136 137 124C143 110 95 20 80 20Z
               M80 46C89 46 122 107 118 114C114 119 46 119 42 114C38 107 71 46 80 46Z"/>
      <path d="M80 70C75 70 58 100 61 103C64 106 96 106 99 103C102 100 85 70 80 70Z"/>
    </g>`],
  plex: ['#35383D','#141519',`
    <defs><linearGradient id="mark" x1="0" y1="0" x2="0.7" y2="1">
      <stop stop-color="#FFCF54"/><stop offset="1" stop-color="#E89D08"/></linearGradient></defs>
    <path fill="url(#mark)" d="M47 26H83L119 80L83 134H47L83 80Z"/>`]
};
async function render() {
  for (const dir of ['app', 'reelay']) fs.mkdirSync(dir + '/assets', {recursive:true});
  for (const [name,[a,b,shape]] of Object.entries(designs)) {
    const svg = r => Buffer.from(`<svg xmlns="http://www.w3.org/2000/svg" width="640" height="640" viewBox="0 0 160 160">
      <defs><linearGradient id="bg" x1=".2" y1="0" x2=".8" y2="1"><stop stop-color="${a}"/><stop offset="1" stop-color="${b}"/></linearGradient></defs>
      <rect width="160" height="160" rx="${r}" fill="url(#bg)"/>${shape}</svg>`);
    const dir = name === 'y2tube' ? 'app' : 'reelay';
    const png = name === 'reelay' || name === 'y2tube' ? 'icon.png' : 'assets/'+name+'.png';
    await sharp(svg(0)).resize(192).removeAlpha().png().toFile(dir+'/'+png);
    const data = [];
    for (const side of [28,60]) {
      const bgra = await sharp(svg(35)).resize(side).ensureAlpha().raw().toBuffer();
      for(let i=0; i<bgra.length; i+=4) [bgra[i],bgra[i+2]] = [bgra[i+2],bgra[i]];
      data.push(bgra);
    }
    fs.writeFileSync(dir+'/assets/'+name+'.bgra', Buffer.concat(data));
  }
}
render().catch(err => {console.error(err);process.exit(1)});
