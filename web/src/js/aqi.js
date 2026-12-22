// Classification of the readings into bands with a name and a color.
//
// PM2.5: US EPA AQI (breakpoints as revised in 2024). Applied to a single reading this is an
// indication only: the official index uses the 24 h average (or the NowCast for hourly reporting).
// CO2: indoor guide values (German UBA / EN 16798-1 style), as a ventilation indicator.
// IAQ: the Bosch BSEC index scale (0-500).

const PM_BANDS = [
  { lo: 0.0, hi: 9.0, ilo: 0, ihi: 50, name: 'Good', color: '#00e400' },
  { lo: 9.1, hi: 35.4, ilo: 51, ihi: 100, name: 'Moderate', color: '#ffff00' },
  { lo: 35.5, hi: 55.4, ilo: 101, ihi: 150, name: 'Unhealthy for sensitive groups', color: '#ff7e00' },
  { lo: 55.5, hi: 125.4, ilo: 151, ihi: 200, name: 'Unhealthy', color: '#ff0000' },
  { lo: 125.5, hi: 225.4, ilo: 201, ihi: 300, name: 'Very unhealthy', color: '#8f3f97' },
  { lo: 225.5, hi: 325.4, ilo: 301, ihi: 500, name: 'Hazardous', color: '#7e0023' },
];

// Returns { aqi, name, color, beyond } or null for no data.
export function pm25Aqi(conc) {
  if (conc == null || Number.isNaN(conc) || conc < 0) return null;
  const c = Math.floor(conc * 10) / 10; // EPA: truncate to 0.1 µg/m³
  for (const b of PM_BANDS) {
    if (c <= b.hi) {
      const lo = Math.max(b.lo, Math.min(c, b.hi));
      const aqi = Math.round(((b.ihi - b.ilo) / (b.hi - b.lo)) * (lo - b.lo) + b.ilo);
      return { aqi, name: b.name, color: b.color, beyond: false };
    }
  }
  const top = PM_BANDS[PM_BANDS.length - 1];
  return { aqi: 500, name: top.name, color: top.color, beyond: true };
}

// [upper limit (inclusive), name, advice, color]
const CO2_BANDS = [
  [800, 'Fresh', 'Well ventilated', '#2fbf71'],
  [1000, 'Good', 'Fine for sleeping', '#a8d84e'],
  [1400, 'Stuffy', 'Ventilate soon', '#ffd23f'],
  [2000, 'Poor', 'Ventilate now', '#ff8c2e'],
  [Infinity, 'Very poor', 'Ventilate now: too little fresh air', '#d7263d'],
];

export function co2Band(ppm) {
  if (ppm == null) return null;
  const [, name, advice, color] = CO2_BANDS.find(([hi]) => ppm <= hi);
  return { name, advice, color };
}

const IAQ_BANDS = [
  [50, 'Excellent', '#2fbf71'],
  [100, 'Good', '#a8d84e'],
  [150, 'Lightly polluted', '#ffd23f'],
  [200, 'Moderately polluted', '#ff8c2e'],
  [250, 'Heavily polluted', '#d7263d'],
  [350, 'Severely polluted', '#8f3f97'],
  [Infinity, 'Extremely polluted', '#5b2a12'],
];

export function iaqBand(iaq) {
  if (iaq == null) return null;
  const [, name, color] = IAQ_BANDS.find(([hi]) => iaq <= hi);
  return { name, color };
}

// BSEC accuracy (iaq_acc) in words.
export const IAQ_ACC = ['stabilising', 'uncertain', 'calibrating', 'calibrated'];

// Text color with the better contrast on a band color.
export function inkOn(hex) {
  const n = parseInt(hex.slice(1), 16);
  const lin = [n >> 16, (n >> 8) & 255, n & 255].map((v) => {
    v /= 255;
    return v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4;
  });
  const L = 0.2126 * lin[0] + 0.7152 * lin[1] + 0.0722 * lin[2];
  return (L + 0.05) / 0.05 >= 1.05 / (L + 0.05) ? '#111' : '#fff';
}
