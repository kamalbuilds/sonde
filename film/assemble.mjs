// usage: node film/assemble.mjs film/film.json out.mp4
// film.json: {"vo":"film/vo.json","beats":[{"clip":"film/clips/a.mp4","ss":0,"t":8,"vo":"seg1","pad":0.5,"gap":0}]}
// Beat length = max(clip length, narration + pad). Short clips freeze their last frame, narration starts at beat start + lead.
// Output: 1920x1080 30 fps h264 + aac 48k, burned-in captions from vo.json "cap" (falls back to "text").
import fs from 'node:fs';
import path from 'node:path';
import { execFileSync } from 'node:child_process';
const FF = '/opt/homebrew/opt/ffmpeg-full/bin/ffmpeg', FP = '/opt/homebrew/opt/ffmpeg-full/bin/ffprobe';
const here = path.dirname(new URL(import.meta.url).pathname);
const [spec, out] = process.argv.slice(2);
const film = JSON.parse(fs.readFileSync(spec, 'utf8'));
const vo = JSON.parse(fs.readFileSync(film.vo, 'utf8'));
const segs = Object.fromEntries(vo.segments.map(s => [s.id, s]));
const work = path.join(here, 'work'); fs.mkdirSync(work, { recursive: true });
const dur = f => parseFloat(execFileSync(FP, ['-v', 'error', '-show_entries', 'format=duration', '-of', 'csv=p=0', f]).toString());
const lead = film.lead ?? 0.25;
let t = 0; const ass = []; const parts = [];
const ts = s => { const h = Math.floor(s / 3600), m = Math.floor(s % 3600 / 60), x = s % 60; return h + ':' + String(m).padStart(2, '0') + ':' + x.toFixed(2).padStart(5, '0'); };
const chunks = cap => {
  const sents = cap.match(/[^.!?]+[.!?]+["')]*|[^.!?]+$/g).map(s => s.trim()).filter(Boolean);
  const o = [];
  for (const s of sents) {
    if (s.length <= 92) { o.push(s); continue; }
    let rest = s;
    while (rest.length > 92) {
      const mid = Math.floor(rest.length / 2);
      let best = -1, bd = 1e9;
      for (let i = 0; i < rest.length; i++) if (/[,;:]/.test(rest[i]) && Math.abs(i - mid) < bd) { bd = Math.abs(i - mid); best = i; }
      if (best < 0) { best = rest.lastIndexOf(' ', mid); }
      o.push(rest.slice(0, best + 1).trim()); rest = rest.slice(best + 1).trim();
    }
    o.push(rest);
  }
  return o;
};
film.beats.forEach((b, i) => {
  const v = b.vo ? segs[b.vo] : null;
  const wav = v ? path.join(here, 'audio', v.id + '.wav') : null;
  const ad = wav ? dur(wav) : 0;
  const sp = b.startpad ?? 0;
  const srcLen = (b.t ?? (dur(b.clip) - (b.ss ?? 0))) + sp;
  const D = Math.max(srcLen, v ? ad + lead + (b.pad ?? 0.45) : 0, b.min ?? 0);
  const o = path.join(work, 'beat' + String(i).padStart(2, '0') + '.mp4');
  const vf = [];
  if (b.speed) vf.push('setpts=PTS/' + b.speed);
  if (sp) vf.push('tpad=start_mode=clone:start_duration=' + sp);
  vf.push('fps=30', 'scale=1920:1080:force_original_aspect_ratio=decrease', 'pad=1920:1080:(ow-iw)/2:(oh-ih)/2:color=0x07090c', 'tpad=stop_mode=clone:stop_duration=' + D.toFixed(3), 'format=yuv420p');
  const args = ['-y', '-v', 'error'];
  if (b.ss) args.push('-ss', String(b.ss));
  args.push('-i', b.clip);
  if (wav) args.push('-i', wav); else args.push('-f', 'lavfi', '-i', 'anullsrc=r=48000:cl=mono');
  args.push('-filter_complex', '[0:v]' + vf.join(',') + '[v];[1:a]adelay=' + Math.round(lead * 1000) + ',aresample=48000,apad[a]',
    '-map', '[v]', '-map', '[a]', '-t', D.toFixed(3), '-c:v', 'libx264', '-crf', '17', '-preset', 'fast', '-c:a', 'aac', '-b:a', '192k', '-ar', '48000', '-ac', '2', o);
  execFileSync(FF, args);
  if (v) {
    const cs = chunks(v.cap || v.text); const total = cs.reduce((a, c) => a + c.length, 0); let at = t + lead;
    for (const c of cs) { const l = ad * c.length / total; ass.push('Dialogue: 0,' + ts(at) + ',' + ts(at + l) + ',Cap,,0,0,0,,' + c.replace(/\n/g, ' ')); at += l; }
  }
  parts.push(o); console.log('beat', i, b.vo || '-', D.toFixed(2) + 's', 'starts', t.toFixed(2)); t += D;
});
const head = '[Script Info]\nScriptType: v4.00+\nPlayResX: 1920\nPlayResY: 1080\nWrapStyle: 0\n\n[V4+ Styles]\nFormat: Name,Fontname,Fontsize,PrimaryColour,SecondaryColour,OutlineColour,BackColour,Bold,Italic,Underline,StrikeOut,ScaleX,ScaleY,Spacing,Angle,BorderStyle,Outline,Shadow,Alignment,MarginL,MarginR,MarginV,Encoding\nStyle: Cap,Helvetica Neue,44,&H00FFFFFF,&H00FFFFFF,&HB0000000,&H00000000,1,0,0,0,100,100,0,0,3,14,0,2,260,260,64,1\n\n[Events]\nFormat: Layer,Start,End,Style,Name,MarginL,MarginR,MarginV,Effect,Text\n';
fs.writeFileSync(path.join(work, 'caps.ass'), head + ass.join('\n') + '\n');
fs.writeFileSync(path.join(work, 'list.txt'), parts.map(p => "file '" + p + "'").join('\n'));
execFileSync(FF, ['-y', '-v', 'error', '-f', 'concat', '-safe', '0', '-i', path.join(work, 'list.txt'), '-c', 'copy', path.join(work, 'joined.mp4')]);
execFileSync(FF, ['-y', '-v', 'error', '-i', path.join(work, 'joined.mp4'), '-vf', 'ass=' + path.join(work, 'caps.ass'), '-c:v', 'libx264', '-crf', '18', '-preset', 'medium', '-pix_fmt', 'yuv420p', '-c:a', 'copy', '-movflags', '+faststart', out]);
console.log('wrote', out, dur(out).toFixed(2) + 's');
