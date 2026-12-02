// SiteSentry fork: the photo label (OSD) burned into every photo, and the power source
// override, for an installer on site (docs/SITESENTRY.md)
import { useEffect, useState } from 'react';
import { Label } from '@/components/ui/label';
import { Separator } from '@/components/ui/separator';
import { Switch } from '@/components/ui/switch';
import { Button } from '@/components/ui/button';
import {
  Select, SelectContent, SelectItem, SelectTrigger, SelectValue,
} from '@/components/ui/select';
import { toast } from 'sonner';
import sitesentry, { type LabelSize, type PowerOverride, type SiteSentrySettings } from '@/services/api/sitesentry';
import {
  POWER_OPTIONS, POWER_HELP, SOLAR_HELP, SIZE_OPTIONS, LIVE_VIEW_HELP, CLIPS_HELP, powerReading, labelNote, checkinStatus, clipsStatus, sdStatus, SD_FORMAT_CONFIRM,
} from './sitesentry-text';

const CLIPS_REFUSED = 'Could not change clips. Clips need mains or solar power: if this camera has no battery, set Power source to Mains first.';

export default function SiteSentrySettingsTab() {
  const [data, setData] = useState<SiteSentrySettings | null>(null);
  const [loading, setLoading] = useState(true);
  const [failed, setFailed] = useState(false);
  const [saving, setSaving] = useState(false);

  const load = async () => {
    setLoading(true);
    setFailed(false);
    try {
      const res = await sitesentry.getSettings();
      setData(res.data);
    } catch {
      setFailed(true);
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => { load(); }, []);

  const [checking, setChecking] = useState(false);
  const refresh = async () => {
    try {
      const res = await sitesentry.getSettings();
      setData(res.data);
    } catch {
      /* keep what is shown */
    }
  };
  const checkIn = async () => {
    setChecking(true);
    try {
      const res = await sitesentry.checkInNow();
      setData(res.data);
      // the camera sends it within a second or so; read the result back twice
      setTimeout(refresh, 3000);
      setTimeout(() => { refresh(); setChecking(false); }, 10000);
    } catch {
      toast.error('Could not check in. Check that the webhook is set up and try again.');
      setChecking(false);
    }
  };

  // us-v4.3.1-16: format the SD card (the camera formats it on its own task; read the state back)
  const [formatting, setFormatting] = useState(false);
  const formatSd = async () => {
    // eslint-disable-next-line no-alert
    if (!window.confirm(SD_FORMAT_CONFIRM)) return;
    setFormatting(true);
    try {
      await sitesentry.formatSd();
      toast.success('Formatting the SD card');
      setTimeout(refresh, 3000);
      setTimeout(refresh, 15000);
      setTimeout(() => { refresh(); setFormatting(false); }, 45000);
    } catch {
      /* the camera's reason is shown by the request layer (busy, no card, a recording upload) */
      setFormatting(false);
    }
  };

  const save = async (call: () => Promise<{ data: SiteSentrySettings }>, refused?: string) => {
    setSaving(true);
    try {
      const res = await call();
      setData(res.data);
      toast.success('Saved');
    } catch {
      toast.error(refused ?? 'Could not save. Check the connection to the camera and try again.');
    } finally {
      setSaving(false);
    }
  };

  if (loading && !data) {
    return <p className="text-sm text-text-secondary py-4">Loading the SiteSentry settings...</p>;
  }
  if (failed || !data) {
    return (
      <div className="py-4 flex flex-col gap-3">
        <p className="text-sm">Could not load the SiteSentry settings.</p>
        <Button variant="outline" className="w-fit" onClick={load}>Try again</Button>
      </div>
    );
  }

  const { osd, power, checkin, clips } = data;
  return (
    <div className="flex flex-col gap-4 py-2">
      <div className="flex justify-between items-center gap-4">
        <Label htmlFor="ss-osd">Photo label</Label>
        <Switch
          id="ss-osd"
          checked={osd.enabled}
          disabled={saving}
          onCheckedChange={(v) => save(() => sitesentry.setOsdEnabled(v))}
        />
      </div>
      <p className="text-sm text-text-secondary -mt-2">
        A label along the bottom of every photo with the site, the camera and the time it was taken.
      </p>
      {osd.enabled && (
        <div
          className="flex items-center justify-between gap-3 rounded text-white text-xs sm:text-sm font-bold overflow-hidden whitespace-nowrap"
          style={{ background: '#8a8170' }}
          aria-label="Preview of the photo label"
        >
          {osd.preview.brand && (
            <span className="flex items-center gap-1 shrink-0 px-2 py-1" style={{ background: '#0F1F3D' }}>
              <img src="/brand/unified-u.png" alt="" className="h-4 w-auto" />
              {osd.preview.brand}
            </span>
          )}
          <span className="min-w-0 truncate px-2 py-1" style={{ background: '#0F1F3D' }}>{osd.preview.middle}</span>
          {osd.preview.time && <span className="shrink-0 px-2 py-1" style={{ background: '#0F1F3D' }}>{osd.preview.time}</span>}
        </div>
      )}
      <p className="text-sm text-text-secondary">{labelNote(osd)} Changes apply to the next photo.</p>
      <div className="flex justify-between items-center gap-4">
        <Label>Label size</Label>
        <Select
          value={osd.size}
          disabled={saving || !osd.enabled}
          onValueChange={(v) => save(() => sitesentry.setOsdSize(v as LabelSize))}
        >
          <SelectTrigger className="border-0 shadow-none focus-visible:ring-0 w-fit">
            <SelectValue />
          </SelectTrigger>
          <SelectContent>
            {SIZE_OPTIONS.map((o) => (
              <SelectItem key={o.value} value={o.value}>{o.label}</SelectItem>
            ))}
          </SelectContent>
        </Select>
      </div>
      <div className="flex justify-between items-center gap-4">
        <Label htmlFor="ss-live">Show label on live view</Label>
        <Switch
          id="ss-live"
          checked={osd.live_view}
          disabled={saving || !osd.enabled}
          onCheckedChange={(v) => save(() => sitesentry.setOsdLiveView(v))}
        />
      </div>
      <p className="text-sm text-text-secondary -mt-2">{LIVE_VIEW_HELP}</p>
      <div>
        <Button variant="outline" size="sm" onClick={load} disabled={loading}>Refresh preview</Button>
      </div>

      <Separator />

      <div className="flex justify-between items-center gap-4">
        <Label>Power source</Label>
        <Select
          value={power.override}
          disabled={saving}
          onValueChange={(v) => save(() => sitesentry.setPowerOverride(v as PowerOverride))}
        >
          <SelectTrigger className="border-0 shadow-none focus-visible:ring-0 w-fit">
            <SelectValue />
          </SelectTrigger>
          <SelectContent>
            {POWER_OPTIONS.map((o) => (
              <SelectItem key={o.value} value={o.value}>{o.label}</SelectItem>
            ))}
          </SelectContent>
        </Select>
      </div>
      <p className="text-sm text-text-secondary -mt-2">{POWER_HELP}</p>
      <p className="text-sm text-text-secondary">{SOLAR_HELP}</p>
      <p className="text-sm text-text-secondary">
        The camera reads: {powerReading(power.detected)}. It is acting on: {powerReading(power.effective)}.
      </p>

      {clips && (
        <>
          <Separator />
          <div className="flex justify-between items-center gap-4">
            <Label htmlFor="ss-clips">Alarm clips</Label>
            <Switch
              id="ss-clips"
              checked={clips.enabled}
              disabled={saving || (!clips.enabled && !clips.mains)}
              onCheckedChange={(v) => save(() => sitesentry.setClipsEnabled(v), CLIPS_REFUSED)}
            />
          </div>
          <p className="text-sm text-text-secondary -mt-2">{CLIPS_HELP}</p>
          <p className="text-sm text-text-secondary">{clipsStatus(clips)}</p>
        </>
      )}

      <Separator />

      <div className="flex justify-between items-center gap-4">
        <Label>SD card</Label>
        <Button
          variant="outline"
          size="sm"
          onClick={formatSd}
          disabled={formatting || data.record?.sd?.status === 'formatting' || data.record?.sd?.status === 'missing'}
        >
          {formatting || data.record?.sd?.status === 'formatting' ? 'Formatting...' : 'Format SD card'}
        </Button>
      </div>
      <p className="text-sm text-text-secondary -mt-2">{sdStatus(data.record?.sd)}</p>

      <Separator />

      <div className="flex justify-between items-center gap-4">
        <Label>Check-ins</Label>
        <Button variant="outline" size="sm" onClick={checkIn} disabled={checking || !checkin.webhook}>
          {checking ? 'Checking in...' : 'Check in now'}
        </Button>
      </div>
      <p className="text-sm text-text-secondary -mt-2">
        A check-in tells the SiteSentry portal the camera is working and collects any settings or
        commands waiting for it. {checkinStatus(checkin)}
      </p>
    </div>
  );
}
