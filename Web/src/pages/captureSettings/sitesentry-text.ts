// SiteSentry fork: wording for the SiteSentry tab (kept apart so it is tested)
import type { PowerOverride, SiteSentrySettings } from '@/services/api/sitesentry';

export const POWER_OPTIONS: { value: PowerOverride; label: string }[] = [
  { value: 'auto', label: 'Automatic' },
  { value: 'mains', label: 'Mains or USB power' },
  { value: 'battery', label: 'Battery' },
];

export const POWER_HELP =
  'Choose Mains if this camera has no battery or is always plugged in. Choosing Mains on a battery camera will drain the battery.';

export function powerReading(p: SiteSentrySettings['power']['detected']): string {
  if (p === 'mains') return 'Mains or USB power';
  if (p === 'battery') return 'Battery';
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
