// ElevenLabs narration. usage: node film/tts.mjs film/vo.json [--only id,id] [--force]
// Writes film/audio/<id>.wav (loudnorm -19 LUFS, 48k mono) and film/audio/durations.json. Key from env ELEVEN_LABS_API_KEY, never printed.
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { execFileSync } from 'node:child_process';
const FF = '/opt/homebrew/opt/ffmpeg-full/bin/ffmpeg', FP = '/opt/homebrew/opt/ffmpeg-full/bin/ffprobe';
const here = path.dirname(new URL(import.meta.url).pathname);
const [vo, ...rest] = process.argv.slice(2);
const only = rest.includes('--only') ? rest[rest.indexOf('--only') + 1].split(',') : null;
const force = rest.includes('--force');
const cfg = JSON.parse(fs.readFileSync(vo, 'utf8'));
const voice = cfg.voice_id || 'cjVigY5qzO86Huf0OWal';
const model = cfg.model_id || 'eleven_multilingual_v2';
const dg = (cfg.engine || 'deepgram') === 'deepgram';
const dgVoice = cfg.dg_voice || 'aura-2-orion-en';
const key = dg ? fs.readFileSync(path.join(process.env.HOME, '.config/deepgram/key.txt'), 'utf8').trim() : process.env.ELEVEN_LABS_API_KEY;
if (!key) throw new Error('no TTS key');
const out = path.join(here, 'audio'); fs.mkdirSync(out, { recursive: true });
const durFile = path.join(out, 'durations.json');
const durs = fs.existsSync(durFile) ? JSON.parse(fs.readFileSync(durFile, 'utf8')) : {};
for (const s of cfg.segments) {
  if (only && !only.includes(s.id)) continue;
  const h = crypto.createHash('sha1').update((dg ? dgVoice : voice + model) + s.text).digest('hex').slice(0, 10);
  const wav = path.join(out, s.id + '.wav'), mp3 = path.join(out, s.id + '.' + h + '.mp3');
  if (!force && fs.existsSync(wav) && fs.existsSync(mp3)) { console.log('cached', s.id); continue; }
  const res = dg
    ? await fetch('https://api.deepgram.com/v1/speak?model=' + dgVoice + '&encoding=mp3', { method: 'POST', headers: { Authorization: 'Token ' + key, 'content-type': 'application/json' }, body: JSON.stringify({ text: s.text }) })
    : await fetch('https://api.elevenlabs.io/v1/text-to-speech/' + voice + '?output_format=mp3_44100_128', {
        method: 'POST',
        headers: { 'xi-api-key': key, 'content-type': 'application/json' },
        body: JSON.stringify({ text: s.text, model_id: model, voice_settings: { stability: 0.55, similarity_boost: 0.8, style: 0.15, use_speaker_boost: true } }),
      });
  if (!res.ok) throw new Error('tts ' + s.id + ' HTTP ' + res.status + ' ' + (await res.text()).slice(0, 200));
  fs.writeFileSync(mp3, Buffer.from(await res.arrayBuffer()));
  execFileSync(FF, ['-y', '-v', 'error', '-i', mp3, '-af', 'loudnorm=I=-19:TP=-1.5:LRA=7', '-ar', '48000', '-ac', '1', wav]);
  durs[s.id] = parseFloat(execFileSync(FP, ['-v', 'error', '-show_entries', 'format=duration', '-of', 'csv=p=0', wav]).toString());
  console.log('voiced', s.id, durs[s.id].toFixed(2) + 's');
}
fs.writeFileSync(durFile, JSON.stringify(durs, null, 1));
