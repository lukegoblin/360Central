/**
 * 360Central Shared Studio AudioWorkletProcessor ('c360-pcm-player')
 * Used by both Desktop WebAudio (Bluetooth Bridge) and OBS Browser Source (/obs/audio_worklet.js).
 *
 * Features:
 *   - 4-point Cubic Hermite (Catmull-Rom) fractional resampler for transparent 48kHz -> 44.1kHz
 *     Bluetooth headphone & hardware clock-drift conversion.
 *   - 12 Hz 1-pole DC-blocking filter per channel (prevents sub-audible thumps/clicks).
 *   - Adaptive jitter buffer: starts at 2400 frames (50ms), gently widens up to 4320 frames (90ms)
 *     on underruns, and relaxes back to 2400 after 15s of clean playback.
 *   - Smooth micro-rate PLL (+/-0.35%) + 64-sample crossfade burst trim.
 */
class C360PcmPlayer extends AudioWorkletProcessor {
  constructor(opts) {
    super();
    this.ch = (opts && opts.processorOptions && opts.processorOptions.channels) || 2;
    this.cap = 32768;
    this.rings = [];
    for (let c = 0; c < this.ch; c++) this.rings.push(new Float32Array(this.cap));

    this.lastSample = new Float32Array(this.ch);
    this.dcPrevIn = new Float32Array(this.ch);
    this.dcPrevOut = new Float32Array(this.ch);
    this.dcCoeff = Math.exp((-2.0 * Math.PI * 12.0) / (sampleRate || 48000));

    this.rd = 0;
    this.wr = 0;
    this.count = 0;
    this.srcSr = 48000;
    this.phase = 0;
    this.primed = false;
    this.hasPrimedOnce = false;
    this.fadeGain = 0;

    // Adaptive jitter buffer target (starts 50ms = 2400 samples @ 48kHz)
    this.targetFill = 2400;
    this.cleanFrames = 0;

    this.port.onmessage = (ev) => {
      const d = ev.data;
      if (!d || !d.planes || !d.frames) return;
      const frames = d.frames;
      if (d.sr && d.sr >= 8000) this.srcSr = d.sr;
      const cap = this.cap;
      if (frames > cap - 16) return;

      // Bound max latency cleanly to <= 300ms with a click-free 64-sample crossfade trim
      if (this.count + frames > 14400) {
        const keep = Math.max(2400, this.targetFill);
        const drop = Math.max(0, this.count - keep);
        const newRd = (this.rd + drop) % cap;
        const xf = Math.min(64, keep);
        for (let c = 0; c < this.ch; c++) {
          const ring = this.rings[c];
          for (let i = 0; i < xf; i++) {
            const a = i / xf;
            const oIdx = (this.rd + i) % cap;
            const nIdx = (newRd + i) % cap;
            ring[nIdx] = ring[oIdx] * (1.0 - a) + ring[nIdx] * a;
          }
        }
        this.rd = newRd;
        this.count -= drop;
        this.phase = 0;
      }

      for (let c = 0; c < this.ch; c++) {
        const src = d.planes[c];
        const ring = this.rings[c];
        let w = this.wr;
        if (src) {
          for (let i = 0; i < frames; i++) {
            ring[w] = src[i];
            if (++w >= cap) w = 0;
          }
        } else {
          for (let i = 0; i < frames; i++) {
            ring[w] = 0;
            if (++w >= cap) w = 0;
          }
        }
      }
      this.wr = (this.wr + frames) % cap;
      this.count += frames;

      const startNeed = this.hasPrimedOnce
        ? Math.min(this.targetFill, 960)
        : this.targetFill;
      if (!this.primed && this.count >= startNeed) {
        this.primed = true;
        this.hasPrimedOnce = true;
        this.fadeGain = 0;
      }
    };
  }

  process(_inputs, outputs) {
    const out = outputs[0];
    if (!out || !out.length) return true;
    const n = out[0].length;
    const driftErr = (this.count - this.targetFill) / 48000;
    const driftAdj = Math.max(-0.0035, Math.min(0.0035, driftErr * 0.14));
    const step = (this.srcSr / sampleRate) * (1.0 + driftAdj);
    const minNeed = Math.ceil(step) + 3;
    const cap = this.cap;
    const ch = this.ch;
    const dcR = this.dcCoeff;

    for (let i = 0; i < n; i++) {
      if (!this.primed || this.count < minNeed) {
        if (this.primed && this.hasPrimedOnce) {
          this.targetFill = Math.min(4320, this.targetFill + 240);
          this.cleanFrames = 0;
        }
        this.primed = false;
        this.fadeGain = 0;
        for (let sc = 0; sc < ch; sc++) {
          this.lastSample[sc] *= 0.94;
        }
        for (let c = 0; c < out.length; c++) {
          out[c][i] = this.lastSample[c < ch ? c : (c % ch)];
        }
        continue;
      }

      if (this.fadeGain < 1.0) {
        this.fadeGain = Math.min(1.0, this.fadeGain + (1.0 / 64.0));
      }
      const g = this.fadeGain;
      const i1 = this.rd;
      const i0 = (i1 - 1 + cap) % cap;
      const i2 = (i1 + 1) % cap;
      const i3 = (i1 + 2) % cap;
      const t = this.phase;
      const t2 = t * t;
      const t3 = t2 * t;

      for (let sc = 0; sc < ch; sc++) {
        const ring = this.rings[sc];
        const y0 = ring[i0];
        const y1 = ring[i1];
        const y2 = ring[i2];
        const y3 = ring[i3];

        // 4-point Catmull-Rom cubic Hermite interpolation
        const c0 = y1;
        const c1 = 0.5 * (y2 - y0);
        const c2 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
        const c3 = 0.5 * (y3 - y0) + 1.5 * (y1 - y2);
        const raw = (((c3 * t + c2) * t + c1) * t + c0) * g;

        // 12 Hz 1-pole DC blocker (run strictly once per source channel)
        const dcOut = raw - this.dcPrevIn[sc] + dcR * this.dcPrevOut[sc];
        this.dcPrevIn[sc] = raw;
        this.dcPrevOut[sc] = dcOut;
        this.lastSample[sc] = dcOut;
      }
      for (let c = 0; c < out.length; c++) {
        out[c][i] = this.lastSample[c < ch ? c : (c % ch)];
      }

      this.phase += step;
      const adv = Math.floor(this.phase);
      if (adv > 0) {
        this.phase -= adv;
        this.rd = (this.rd + adv) % cap;
        this.count -= adv;
      }
      if (++this.cleanFrames >= (sampleRate || 48000) * 15) {
        this.cleanFrames = 0;
        if (this.targetFill > 2400) {
          this.targetFill = Math.max(2400, this.targetFill - 240);
        }
      }
    }
    return true;
  }
}

registerProcessor('c360-pcm-player', C360PcmPlayer);
