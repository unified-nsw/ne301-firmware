// SiteSentry fork: the photo label (OSD) and the power source override (CHANGES.md)
import request from "../request";

export type PowerOverride = 'auto' | 'mains' | 'battery' | 'solar';
export type LabelSize = 'small' | 'medium' | 'large';

export interface SiteSentrySettings {
  osd: {
    enabled: boolean;
    /** true once the portal has sent set_osd (or the label was switched here) */
    configured: boolean;
    show_logo: boolean;
    show_time: boolean;
    /** text height: small (about 2.75% of the picture's height), medium, large (build 9002's) */
    size: LabelSize;
    /** the same label on the live view (and RTSP and RTMP, which share it) */
    live_view: boolean;
    site_name: string;
    camera_name: string;
    /** the text the next photo would carry */
    preview: { brand: string; middle: string; time: string };
  };
  checkin: {
    /** the webhook is set up (without it the camera cannot check in) */
    webhook: boolean;
    /** regular check-ins are running (the portal turned them on, Full speed, not in safe mode) */
    running: boolean;
    interval_s: number;
    /** a check-in has been asked for and not sent yet */
    pending: boolean;
    last_s_ago: number | null;
    last_ok: boolean | null;
  };
  /** alarm clips (9004): a short video clip with each detect burst, uploaded after the photos */
  clips?: {
    enabled: boolean;
    duration_s: number;
    pre_s: number;
    max_mb: number;
    /** the rolling buffer is running (detect mode looking, clips on) */
    ready: boolean;
    recording: boolean;
    /** clips on the camera not yet confirmed by the portal */
    waiting: number;
    recorded: number;
    uploaded: number;
    last: string;
    /** the camera acts on mains or solar power (clips need one of them) */
    mains: boolean;
    detect: boolean;
    /** 9005, solar: clips paused while the battery is low (below 30%, again at 40%) */
    low_battery?: boolean;
    /** 9005, solar: the battery level the pause follows */
    battery_pct?: number;
  };
  /** us-v4.3.1-16: the recorder and the SD card (sitesentry.sd, docs/PORTAL-CHANGES.md section 27) */
  record?: {
    record_mode?: string;
    sd?: SdState;
  };
  power: {
    override: PowerOverride;
    detected: 'mains' | 'battery' | 'unknown';
    effective: 'mains' | 'battery' | 'solar' | 'unknown';
  };
}

export interface SdState {
  status: 'ok' | 'missing' | 'error' | 'read_only' | 'full_cycling' | 'formatting' | 'busy' | string;
  reason?: string;
  size_mb?: number;
  free_mb?: number;
  fs?: string;
  count?: number;
  format?: { state: 'running' | 'done' | 'failed'; by: 'portal' | 'web'; since_s?: number; reason?: string };
}

const sitesentry = {
  getSettings: () => request.get<SiteSentrySettings>('/api/v1/sitesentry/settings'),
  setOsdEnabled: (enabled: boolean) => request.post<SiteSentrySettings>('/api/v1/sitesentry/settings', { osd_enabled: enabled }),
  setOsdSize: (size: LabelSize) => request.post<SiteSentrySettings>('/api/v1/sitesentry/settings', { osd_size: size }),
  setOsdLiveView: (on: boolean) => request.post<SiteSentrySettings>('/api/v1/sitesentry/settings', { osd_live_view: on }),
  setPowerOverride: (power: PowerOverride) => request.post<SiteSentrySettings>('/api/v1/sitesentry/settings', { power_override: power }),
  setClipsEnabled: (enabled: boolean) => request.post<SiteSentrySettings>('/api/v1/sitesentry/settings', { clips_enabled: enabled }),
  formatSd: () => request.post<{ started: boolean }>('/api/v1/sitesentry/sd/format', {}),
  checkInNow: () => request.post<SiteSentrySettings>('/api/v1/sitesentry/checkin', {}),
};

export default sitesentry;
