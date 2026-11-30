import { describe, it, expect } from 'vitest';
import { POWER_OPTIONS, POWER_HELP, powerReading, labelNote } from '@/pages/captureSettings/sitesentry-text';

const osd = {
  enabled: true, configured: false, show_logo: true, show_time: true,
  site_name: '', camera_name: '', preview: { brand: 'SiteSentry', middle: 'NE301-278C51', time: 'Time not set' },
};

describe('SiteSentry settings wording', () => {
  it('offers the three power sources in the order Lucas gave', () => {
    expect(POWER_OPTIONS.map((o) => o.value)).toEqual(['auto', 'mains', 'battery']);
    expect(POWER_OPTIONS.map((o) => o.label)).toEqual(['Automatic', 'Mains or USB power', 'Battery']);
    expect(POWER_HELP).toBe('Choose Mains if this camera has no battery or is always plugged in. Choosing Mains on a battery camera will drain the battery.');
  });

  it('names what the hardware reads', () => {
    expect(powerReading('mains')).toBe('Mains or USB power');
    expect(powerReading('battery')).toBe('Battery');
    expect(powerReading('unknown')).toBe('Not known');
  });

  it('explains where the label text comes from', () => {
    expect(labelNote(osd)).toMatch(/device name/);
    expect(labelNote({ ...osd, site_name: 'Test Yard' })).toBe('The site and camera names come from the SiteSentry portal.');
    expect(labelNote({ ...osd, enabled: false })).toBe('Photos are sent without the label.');
  });

  it('never uses em dashes or en dashes', () => {
    const all = [POWER_HELP, ...POWER_OPTIONS.map((o) => o.label), labelNote(osd), labelNote({ ...osd, enabled: false })].join(' ');
    expect(all).not.toMatch(/[\u2013\u2014]/);
  });
});
