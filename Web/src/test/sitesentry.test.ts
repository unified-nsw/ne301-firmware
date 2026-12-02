import { describe, it, expect } from 'vitest';
import {
  POWER_OPTIONS, POWER_HELP, SOLAR_HELP, SIZE_OPTIONS, LIVE_VIEW_HELP, CLIPS_HELP, powerReading, labelNote, checkinStatus, clipsStatus, sdStatus, SD_FORMAT_CONFIRM,
} from '@/pages/captureSettings/sitesentry-text';

const clips = {
  enabled: true,
  duration_s: 10,
  pre_s: 2,
  max_mb: 4,
  ready: true,
  recording: false,
  waiting: 0,
  recorded: 0,
  uploaded: 0,
  last: '',
  mains: true,
  detect: true,
};

const osd = {
  enabled: true,
  configured: false,
  show_logo: true,
  show_time: true,
  size: 'small' as const,
  live_view: true,
  site_name: '',
  camera_name: '',
  preview: { brand: 'SiteSentry', middle: 'NE301-278C51', time: 'Time not set' },
};

describe('SiteSentry settings wording', () => {
  it('offers the power sources in the order Lucas gave, then Solar (9005)', () => {
    expect(POWER_OPTIONS.map((o) => o.value)).toEqual(['auto', 'mains', 'battery', 'solar']);
    expect(POWER_OPTIONS.map((o) => o.label)).toEqual(['Automatic', 'Mains or USB power', 'Battery', 'Solar panel and battery']);
    expect(SOLAR_HELP).toBe('Choose Solar for a camera with a solar panel and a battery. Detect mode and alarm clips keep running at night, the battery level is sent to the SiteSentry portal, and check-ins happen less often to save power. Clips pause when the battery drops below 30% and start again at 40%.');
    expect(POWER_HELP).toBe('Choose Mains if this camera has no battery or is always plugged in. Choosing Mains on a battery camera will drain the battery.');
  });

  it('names what the hardware reads', () => {
    expect(powerReading('mains')).toBe('Mains or USB power');
    expect(powerReading('battery')).toBe('Battery');
    expect(powerReading('solar')).toBe('Solar panel and battery');
    expect(powerReading('unknown')).toBe('Not known');
  });

  it('explains where the label text comes from', () => {
    expect(labelNote(osd)).toMatch(/device name/);
    expect(labelNote({ ...osd, site_name: 'Test Yard' })).toBe('The site and camera names come from the SiteSentry portal.');
    expect(labelNote({ ...osd, enabled: false })).toBe('Photos are sent without the label.');
  });

  it('explains the check-in state', () => {
    const c = { webhook: true, running: true, interval_s: 10, pending: false, last_s_ago: 4, last_ok: true };
    expect(checkinStatus(c)).toBe('Check-ins run every 10 seconds. Last check-in 4 seconds ago: the portal answered.');
    expect(checkinStatus({ ...c, interval_s: 1800, last_s_ago: null, last_ok: null }))
      .toBe('Check-ins run every 30 minutes. No check-in since the camera started.');
    expect(checkinStatus({ ...c, running: false, pending: true })).toMatch(/^Regular check-ins are off .* Checking in\.\.\.$/);
    expect(checkinStatus({ ...c, last_ok: false, last_s_ago: 300 })).toMatch(/5 minutes ago: the portal did not answer/);
    expect(checkinStatus({ ...c, webhook: false })).toBe('The webhook is not set up, so the camera cannot check in.');
  });

  it('offers the three label sizes, small first (the default)', () => {
    expect(SIZE_OPTIONS.map((o) => o.value)).toEqual(['small', 'medium', 'large']);
    expect(SIZE_OPTIONS.map((o) => o.label)).toEqual(['Small', 'Medium', 'Large']);
    expect(LIVE_VIEW_HELP).toMatch(/live view/);
  });

  it('explains the alarm clips state', () => {
    expect(CLIPS_HELP).toMatch(/after the photos\. Needs mains or solar power\.$/);
    expect(clipsStatus(clips)).toBe('10 second clips, starting 2 seconds before the detection. Ready.');
    expect(clipsStatus({ ...clips, enabled: false })).toBe('Clips are off.');
    expect(clipsStatus({ ...clips, enabled: false, waiting: 1 })).toBe('Clips are off. 1 clip is still waiting to upload.');
    expect(clipsStatus({ ...clips, mains: false })).toBe('Clips are paused: the camera is not on mains or solar power.');
    expect(clipsStatus({ ...clips, low_battery: true, battery_pct: 27 }))
      .toBe('Clips are paused: the battery is low (27%). They start again when it reaches 40%. Detect mode carries on.');
    expect(clipsStatus({ ...clips, low_battery: true })).toBe('Clips are paused: the battery is low. They start again when it reaches 40%. Detect mode carries on.');
    expect(clipsStatus({ ...clips, low_battery: false, battery_pct: 55 })).toBe('10 second clips, starting 2 seconds before the detection. Ready.');
    expect(clipsStatus({ ...clips, enabled: false, low_battery: true })).toBe('Clips are off.');
    expect(clipsStatus({ ...clips, detect: false })).toMatch(/Detect mode is off/);
    expect(clipsStatus({ ...clips, ready: false })).toMatch(/Waiting for the site to be armed\.$/);
    expect(clipsStatus({ ...clips, recording: true, waiting: 2, last: 'Clip uploaded: 2210 KB in 6 s', pre_s: 1 }))
      .toBe('10 second clips, starting 1 second before the detection. Recording a clip now. 2 clips are waiting to upload. Clip uploaded: 2210 KB in 6 s.');
  });

  it('never uses em dashes or en dashes', () => {
    const all = [POWER_HELP, SOLAR_HELP, powerReading('solar'), clipsStatus({ ...clips, low_battery: true, battery_pct: 20 }), LIVE_VIEW_HELP, CLIPS_HELP, clipsStatus(clips), clipsStatus({ ...clips, enabled: false, waiting: 3 }), ...SIZE_OPTIONS.map((o) => o.label), ...POWER_OPTIONS.map((o) => o.label), labelNote(osd), labelNote({ ...osd, enabled: false }),
      checkinStatus({ webhook: true, running: true, interval_s: 10, pending: false, last_s_ago: 300, last_ok: false })].join(' ');
    expect(all).not.toMatch(/[\u2013\u2014]/);
  });
});

describe('SD card line (us-v4.3.1-16)', () => {
  it('says when nothing is reported yet', () => {
    expect(sdStatus(undefined)).toBe('The camera has not reported the SD card yet.');
  });
  it('shows size and free space when working', () => {
    expect(sdStatus({ status: 'ok', size_mb: 121600, free_mb: 121597, fs: 'exFAT' }))
      .toBe('The SD card is working. 118.8 GB, 118.7 GB free (exFAT).');
  });
  it('gives the reason a card is not used, without a double full stop', () => {
    expect(sdStatus({ status: 'error', reason: 'the SD card could not be formatted; replace it' }))
      .toBe('The SD card is not being used: the SD card could not be formatted; replace it.');
    expect(sdStatus({ status: 'error', reason: 'The SD card could not be read or written. Try another card.' }))
      .toBe('The SD card is not being used: The SD card could not be read or written. Try another card.');
  });
  it('shows a format running and the last result', () => {
    expect(sdStatus({ status: 'formatting', format: { state: 'running', by: 'web', since_s: 3 } })).toBe('Formatting the SD card...');
    expect(sdStatus({ status: 'ok', format: { state: 'done', by: 'web' } })).toBe('The SD card is working. The last format worked.');
    expect(sdStatus({ status: 'error', reason: 'the SD card could not be formatted; replace it', format: { state: 'failed', by: 'portal', reason: 'format failed 0x90' } }))
      .toContain('The last format failed: format failed 0x90.');
  });
  it('missing and busy', () => {
    expect(sdStatus({ status: 'missing', reason: 'There is no SD card in the camera.' })).toBe('There is no SD card in the camera.');
    expect(sdStatus({ status: 'busy' })).toBe('The SD card is busy just now.');
  });
  it('the confirmation says everything is deleted, with no long dashes', () => {
    expect(SD_FORMAT_CONFIRM).toContain('Everything on it is deleted');
    expect(SD_FORMAT_CONFIRM).not.toMatch(/[\u2013\u2014]/);
  });
});
