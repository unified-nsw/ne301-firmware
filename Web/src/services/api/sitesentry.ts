// SiteSentry fork: the photo label (OSD) and the power source override (CHANGES.md)
import request from "../request";

export type PowerOverride = 'auto' | 'mains' | 'battery';

export interface SiteSentrySettings {
  osd: {
    enabled: boolean;
    /** true once the portal has sent set_osd (or the label was switched here) */
    configured: boolean;
    show_logo: boolean;
    show_time: boolean;
    site_name: string;
    camera_name: string;
    /** the text the next photo would carry */
    preview: { brand: string; middle: string; time: string };
  };
  power: {
    override: PowerOverride;
    detected: 'mains' | 'battery' | 'unknown';
    effective: 'mains' | 'battery' | 'unknown';
  };
}

const sitesentry = {
  getSettings: () => request.get<SiteSentrySettings>('/api/v1/sitesentry/settings'),
  setOsdEnabled: (enabled: boolean) =>
    request.post<SiteSentrySettings>('/api/v1/sitesentry/settings', { osd_enabled: enabled }),
  setPowerOverride: (power: PowerOverride) =>
    request.post<SiteSentrySettings>('/api/v1/sitesentry/settings', { power_override: power }),
};

export default sitesentry;
