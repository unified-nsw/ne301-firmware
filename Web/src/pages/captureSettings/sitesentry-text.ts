// SiteSentry fork: wording for the SiteSentry tab (kept apart so it is tested)
import type { LabelSize, PowerOverride, SdState, SiteSentrySettings } from '@/services/api/sitesentry';

export const POWER_OPTIONS: { value: PowerOverride; label: string }[] = [
  { value: 'auto', label: 'Automatic' },
  { value: 'mains', label: 'Mains or USB power' },
  { value: 'battery', label: 'Battery' },
  { value: 'solar', label: 'Solar panel and battery' },
];

export const SIZE_OPTIONS: { value: LabelSize; label: string }[] = [
  { value: 'small', label: 'Small' },
  { value: 'medium', label: 'Medium' },
  { value: 'large', label: 'Large' },
];

export const LIVE_VIEW_HELP = 'Shows the same label on the live view, so you can check it while you stand at the camera. RTSP and RTMP streams carry it too.';

export const POWER_HELP = 'Choose Mains if this camera has no battery or is always plugged in. Choosing Mains on a battery camera will drain the battery.';

export const SOLAR_HELP = 'Choose Solar for a camera with a solar panel and a battery. Detect mode and alarm clips keep running at night, the battery level is sent to the SiteSentry portal, and check-ins happen less often to save power. Clips pause when the battery drops below 30% and start again at 40%.';

export function powerReading(p: SiteSentrySettings['power']['effective']): string {
  if (p === 'mains') return 'Mains or USB power';
  if (p === 'battery') return 'Battery';
  if (p === 'solar') return 'Solar panel and battery';
  return 'Not known';
}

/** The note under the label preview. */
export function labelNote(s: SiteSentrySettings['osd']): string {
  if (!s.enabled) return 'Photos are sent without the label.';
  if (!s.site_name && !s.camera_name) {
    return 'The site and camera names have not been sent by the SiteSentry portal yet, so the label shows the device name.';
  }
  return 'The site and camera names come from the SiteSentry portal.';
}

function ago(s: number): string {
  if (s < 2) return 'just now';
  if (s < 120) return `${s} seconds ago`;
  if (s < 7200) return `${Math.round(s / 60)} minutes ago`;
  return `${Math.round(s / 3600)} hours ago`;
}

function every(s: number): string {
  if (s < 120) return `every ${s} seconds`;
  if (s < 7200) return `every ${Math.round(s / 60)} minutes`;
  return `every ${Math.round(s / 3600)} hours`;
}

/** The check-in status line under "Check in now". */
export function checkinStatus(c: SiteSentrySettings['checkin']): string {
  if (!c.webhook) return 'The webhook is not set up, so the camera cannot check in.';
  const regular = c.running
    ? `Check-ins run ${every(c.interval_s)}.`
    : 'Regular check-ins are off (the SiteSentry portal turns them on).';
  let last = 'No check-in since the camera started.';
  if (c.pending) last = 'Checking in...';
  else if (c.last_s_ago !== null) {
    last = c.last_ok
      ? `Last check-in ${ago(c.last_s_ago)}: the portal answered.`
      : `Last check-in ${ago(c.last_s_ago)}: the portal did not answer. Check the network and the webhook address.`;
  }
  return `${regular} ${last}`;
}

export const CLIPS_HELP = 'Records a short video clip of each detection and sends it to the SiteSentry portal after the photos. Needs mains or solar power.';

/** The clip status line under the Alarm clips switch. */
export function clipsStatus(c: NonNullable<SiteSentrySettings['clips']>): string {
  const length = `${c.duration_s} second clips, starting ${c.pre_s} ${c.pre_s === 1 ? 'second' : 'seconds'} before the detection.`;
  if (!c.enabled) {
    if (c.waiting > 0) return `Clips are off. ${c.waiting} ${c.waiting === 1 ? 'clip is' : 'clips are'} still waiting to upload.`;
    return 'Clips are off.';
  }
  if (!c.mains) return 'Clips are paused: the camera is not on mains or solar power.';
  if (c.low_battery) {
    const level = typeof c.battery_pct === 'number' ? ` (${c.battery_pct}%)` : '';
    return `Clips are paused: the battery is low${level}. They start again when it reaches 40%. Detect mode carries on.`;
  }
  if (!c.detect) return `${length} Detect mode is off, so no clips are recorded (the SiteSentry portal turns it on).`;
  let state = c.ready ? 'Ready.' : 'Waiting for the site to be armed.';
  if (c.recording) state = 'Recording a clip now.';
  const waiting = c.waiting > 0 ? ` ${c.waiting} ${c.waiting === 1 ? 'clip is' : 'clips are'} waiting to upload.` : '';
  const last = c.last ? ` ${c.last}.` : '';
  return `${length} ${state}${waiting}${last}`;
}

export const SD_FORMAT_CONFIRM = 'Format the SD card? Everything on it is deleted: photos and recordings. The camera keeps working while it formats.';

/** The SD card line on the SiteSentry tab (us-v4.3.1-16). */
export function sdStatus(sd: SdState | undefined): string {
  if (!sd) return 'The camera has not reported the SD card yet.';
  const size = typeof sd.size_mb === 'number' && typeof sd.free_mb === 'number'
    ? ` ${(sd.size_mb / 1024).toFixed(1)} GB, ${(sd.free_mb / 1024).toFixed(1)} GB free${sd.fs ? ` (${sd.fs})` : ''}.`
    : '';
  let line: string;
  switch (sd.status) {
    case 'ok': line = `The SD card is working.${size}`; break;
    case 'missing': line = 'There is no SD card in the camera.'; break;
    case 'formatting': line = 'Formatting the SD card...'; break;
    case 'busy': line = 'The SD card is busy just now.'; break;
    case 'full_cycling': line = `The SD card is full: the oldest recordings are being replaced.${size}`; break;
    default: line = `The SD card is not being used: ${(sd.reason ?? 'it could not be read').replace(/\.$/, '')}.`;
  }
  if (sd.status !== 'formatting' && sd.format) {
    if (sd.format.state === 'done') line += ' The last format worked.';
    else if (sd.format.state === 'failed') line += ` The last format failed: ${(sd.format.reason ?? 'no reason given').replace(/\.$/, '')}.`;
  }
  return line;
}
