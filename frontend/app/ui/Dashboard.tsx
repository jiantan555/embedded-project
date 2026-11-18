"use client";

import { FormEvent, useCallback, useEffect, useState } from "react";

type Value = string | number | boolean | null | undefined;
type Telemetry = Record<string, Value>;
type Session = { authenticated: boolean; csrf?: string; box_id?: string; allow_emergency_open?: boolean };
type Status = { online: boolean; last_seen?: number | null; status?: Telemetry | null; last_known?: Telemetry | null; allow_emergency_open: boolean; box_id: string };
type Stats = { opens_today: number; opens_week: number; failed_7d: number; no_face_7d: number; last_unlock_ts?: number | null };
type EventItem = { ts: number; type: string; detail?: unknown };

async function api(path: string, options: RequestInit = {}) {
  const response = await fetch(`/relay-api/v1${path}`, { ...options, credentials: "include", headers: { "Content-Type": "application/json", ...(options.headers || {}) } });
  const data = await response.json().catch(() => ({}));
  if (!response.ok) throw new Error(data.message || data.reason || data.detail || `Request failed (${response.status})`);
  return data;
}

const fmtTime = (ts?: number | null) => ts ? new Date(ts * 1000).toLocaleString("th-TH", { dateStyle: "medium", timeStyle: "short" }) : "ยังไม่มีข้อมูล";
const eventLabel = (type: string) => ({
  unlock_success: "เปิดตู้สำเร็จ",
  issue_pin: "สร้าง PIN สำหรับส่งของ",
  revoke_pin: "ยกเลิก PIN",
  clear_lockout: "ล้างสถานะล็อกเอาต์",
  face_override_on: "เปิดข้ามการตรวจใบหน้า",
  face_override_off: "ปิดข้ามการตรวจใบหน้า",
  emergency_open: "ปลดล็อกฉุกเฉิน",
  pin_invalid: "ใส่ PIN ไม่ถูกต้อง",
  pin_locked_out: "ตู้เข้าสู่โหมดล็อกเอาต์",
  no_face: "ไม่พบใบหน้า",
  device_connected: "ตู้เชื่อมต่อแล้ว",
  device_disconnected: "ตู้ขาดการเชื่อมต่อ",
}[type] || "เหตุการณ์จากตู้");
const ago = (ts?: number | null) => {
  if (!ts) return "ยังไม่มีการเชื่อมต่อ";
  const seconds = Math.max(0, Math.floor(Date.now() / 1000 - ts));
  if (seconds < 60) return `${seconds} วินาทีที่แล้ว`;
  if (seconds < 3600) return `${Math.floor(seconds / 60)} นาทีที่แล้ว`;
  return `${Math.floor(seconds / 3600)} ชั่วโมงที่แล้ว`;
};

function Icon({ name }: { name: "box" | "lock" | "door" | "refresh" | "activity" | "logout" }) {
  const paths = {
    box: <><path d="M4 8.5 12 4l8 4.5v7L12 20l-8-4.5Z" /><path d="m4 8.5 8 4.5 8-4.5M12 13v7" /></>,
    lock: <><rect x="5" y="10" width="14" height="10" rx="2" /><path d="M8 10V7a4 4 0 0 1 8 0v3M12 14v3" /></>,
    door: <><path d="M5 21V4.5L18 3v18" /><path d="M5 21h15M14 12h.01" /></>,
    refresh: <><path d="M20 11a8 8 0 0 0-14.7-4L3 10" /><path d="M3 5v5h5M4 13a8 8 0 0 0 14.7 4L21 14" /><path d="M21 19v-5h-5" /></>,
    activity: <><path d="M3 12h4l2-6 4 12 2-6h6" /></>,
    logout: <><path d="M10 17l5-5-5-5M15 12H3M21 19V5a2 2 0 0 0-2-2h-6" /></>,
  };
  return <svg className="icon" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="1.8" strokeLinecap="round" strokeLinejoin="round" aria-hidden="true">{paths[name]}</svg>;
}

export default function Dashboard() {
  const [session, setSession] = useState<Session | null>(null);
  const [token, setToken] = useState("");
  const [stats, setStats] = useState<Stats | null>(null);
  const [status, setStatus] = useState<Status | null>(null);
  const [telemetry, setTelemetry] = useState<{ ts: number; payload: Telemetry } | null>(null);
  const [events, setEvents] = useState<EventItem[]>([]);
  const [error, setError] = useState("");
  const [message, setMessage] = useState("");
  const [busy, setBusy] = useState(false);

  const refresh = useCallback(async () => {
    const [statsData, statusData, telemetryData, eventsData] = await Promise.all([api("/admin/stats"), api("/admin/status"), api("/admin/telemetry"), api("/admin/events?limit=8")]);
    setStats(statsData.stats); setStatus(statusData); setTelemetry(telemetryData.latest); setEvents(eventsData.events || []);
  }, []);

  useEffect(() => {
    api("/admin/session").then((data) => { setSession(data); if (data.authenticated) refresh().catch((e) => setError(e.message)); }).catch((e) => setError(e.message));
  }, [refresh]);
  useEffect(() => {
    if (!session?.authenticated) return;
    const timer = window.setInterval(() => refresh().catch(() => undefined), 15000);
    return () => window.clearInterval(timer);
  }, [session, refresh]);

  const login = async (event: FormEvent) => {
    event.preventDefault(); setBusy(true); setError("");
    try { const data = await api("/admin/login", { method: "POST", body: JSON.stringify({ token }) }); setSession({ ...data, authenticated: true }); setToken(""); await refresh(); }
    catch (e) { setError(e instanceof Error ? e.message : "เข้าสู่ระบบไม่สำเร็จ"); }
    finally { setBusy(false); }
  };
  const action = async (path: string, body: object = {}, confirmText?: string) => {
    if (confirmText && !window.confirm(confirmText)) return;
    setBusy(true); setError(""); setMessage("");
    try { const result = await api(path, { method: "POST", body: JSON.stringify(body), headers: { "X-CSRF-Token": session?.csrf || "" } }); if (result.success === false) throw new Error(result.reason || "ดำเนินการไม่สำเร็จ"); setMessage("ดำเนินการสำเร็จ"); await refresh(); }
    catch (e) {
      const reason = e instanceof Error ? e.message : "";
      setError({ BOX_OFFLINE: "ตู้ไม่ออนไลน์", EMERGENCY_DISABLED: "ไม่ได้เปิดใช้การปลดล็อกฉุกเฉิน" }[reason] || "ดำเนินการไม่สำเร็จ");
    }
    finally { setBusy(false); }
  };

  if (!session?.authenticated) return <main className="login"><div className="login-panel"><div className="home-logo"><Icon name="box" /></div><h1>จัดการตู้พัสดุ</h1><p className="muted">เข้าสู่ระบบเพื่อดูสถานะและควบคุมตู้พัสดุ</p><form onSubmit={login}><label>รหัสผู้ดูแล<input type="password" value={token} onChange={(event) => setToken(event.target.value)} autoFocus required /></label><button className="primary" disabled={busy}>{busy ? "กำลังเข้าสู่ระบบ…" : "เข้าสู่ระบบ"}</button></form>{error && <p className="error">{error}</p>}</div></main>;

  const live = status?.status || status?.last_known || telemetry?.payload || {};
  const boxName = status?.box_id || session.box_id || "ตู้พัสดุ";
  const isOnline = Boolean(status?.online);
  const lockState = live.locked_out ? "ล็อกเอาต์" : live.lock_engaged ? "ล็อกอยู่" : live.lock_engaged === false ? "ไม่ได้ล็อก" : "ไม่มีข้อมูล";
  const doorState = live.door_open ? "เปิดอยู่" : live.door_open === false ? "ปิดอยู่" : "ไม่มีข้อมูล";

  return <main className="dashboard-shell">
    <header className="dashboard-header"><div className="brand"><span className="brand-icon"><Icon name="box" /></span><span><small>ตู้พัสดุ</small><strong>{boxName}</strong></span></div><div className="header-actions"><span className={`connection-status ${isOnline ? "online" : "offline"}`}><i />{isOnline ? "ออนไลน์" : "ออฟไลน์"}</span><button className="icon-button" onClick={() => refresh()} aria-label="รีเฟรช" title="รีเฟรช"><Icon name="refresh" /></button><button className="logout-button" onClick={() => api("/admin/logout", { method: "POST", body: "{}", headers: { "X-CSRF-Token": session.csrf || "" } }).finally(() => setSession({ authenticated: false }))}><Icon name="logout" />ออกจากระบบ</button></div></header>
    {!isOnline && <div className="warning"><strong>ตู้พัสดุออฟไลน์</strong><span>คำสั่งควบคุมจะทำงานได้เมื่อตู้กลับมาเชื่อมต่อ</span></div>}
    {error && <div className="notice error">{error}</div>}{message && <div className="notice success">{message}</div>}
    <section className="page-intro"><div><p className="eyebrow">สถานะตู้</p><h1>{boxName}</h1><p className="muted">ข้อมูลล่าสุด {ago(status?.last_seen)}</p></div><button className="refresh-button" onClick={() => refresh()} disabled={busy}><Icon name="refresh" />รีเฟรชข้อมูล</button></section>
    <section className="status-grid">
      <article className="status-card primary-card"><div className="card-label"><Icon name="box" />สถานะการเชื่อมต่อ</div><strong>{isOnline ? "พร้อมใช้งาน" : "ออฟไลน์"}</strong><span>อัปเดตล่าสุด {fmtTime(status?.last_seen)}</span></article>
      <article className="status-card"><div className="card-label"><Icon name="door" />ประตู</div><strong className={live.door_open ? "danger-text" : ""}>{doorState}</strong><span>ข้อมูลจากเซ็นเซอร์ตู้</span></article>
      <article className="status-card"><div className="card-label"><Icon name="lock" />กลอน</div><strong className={live.locked_out ? "danger-text" : ""}>{lockState}</strong><span>{live.pin_active ? "มี PIN ที่ใช้งานอยู่" : live.pin_active === false ? "ไม่มี PIN ที่ใช้งานอยู่" : "ไม่มีข้อมูล PIN"}</span></article>
    </section>
    <section className="main-grid"><article className="panel-card"><div className="panel-heading"><div><p className="eyebrow">การควบคุม</p><h2>จัดการตู้พัสดุ</h2></div><Icon name="lock" /></div><div className="control-list"><button disabled={!isOnline || busy} onClick={() => action("/admin/issue-pin", {}, "สร้าง PIN ใหม่และยกเลิก PIN เดิมหรือไม่?")}><span><b>สร้าง PIN สำหรับส่งของ</b><small>สั่งให้ตู้สร้าง PIN และส่งให้เจ้าของตามขั้นตอนของตู้</small></span><span>›</span></button><button disabled={!isOnline || busy} onClick={() => action("/admin/revoke-pin", {}, "ยกเลิก PIN ปัจจุบันหรือไม่?")}><span><b>ยกเลิก PIN ปัจจุบัน</b><small>ป้องกันการใช้ PIN ที่ออกไว้ก่อนหน้า</small></span><span>›</span></button><button disabled={!isOnline || busy} onClick={() => action("/admin/clear-lockout", {}, "ล้างสถานะล็อกเอาต์หรือไม่?")}><span><b>ล้างสถานะล็อกเอาต์</b><small>ใช้เมื่อกลอนเข้าสู่โหมดล็อกเอาต์</small></span><span>›</span></button><button disabled={!isOnline || busy} onClick={() => action("/admin/face-override", { enabled: true, minutes: 15 }, "เปิดโหมดข้ามการตรวจใบหน้า 15 นาทีหรือไม่?")}><span><b>ข้ามการตรวจใบหน้าชั่วคราว</b><small>เปิดใช้งาน 15 นาทีตามคำสั่งจริงของระบบ</small></span><span>›</span></button>{status?.allow_emergency_open && <button className="danger-action" disabled={!isOnline || busy} onClick={() => action("/admin/emergency-open", { confirm: "OPEN", reason: "Owner console emergency action" }, "ยืนยันปลดล็อกฉุกเฉินหรือไม่?")}><span><b>ปลดล็อกฉุกเฉิน</b><small>ใช้เฉพาะกรณีจำเป็นและจะถูกบันทึกเป็นเหตุการณ์</small></span><span>›</span></button>}</div></article>
      <article className="panel-card"><div className="panel-heading"><div><p className="eyebrow">สรุปการใช้งาน</p><h2>กิจกรรมของตู้</h2></div><Icon name="activity" /></div><div className="stats-list"><div><span>เปิดตู้วันนี้</span><b>{stats?.opens_today ?? "ไม่มีข้อมูล"}</b></div><div><span>เปิดตู้ใน 7 วัน</span><b>{stats?.opens_week ?? "ไม่มีข้อมูล"}</b></div><div><span>การยืนยันไม่สำเร็จใน 7 วัน</span><b>{stats?.failed_7d ?? "ไม่มีข้อมูล"}</b></div><div><span>เปิดตู้ล่าสุด</span><b>{fmtTime(stats?.last_unlock_ts)}</b></div></div></article></section>
    <section className="panel-card activity-panel"><div className="panel-heading"><div><p className="eyebrow">บันทึกเหตุการณ์</p><h2>กิจกรรมล่าสุด</h2></div><Icon name="activity" /></div><div className="activity-list">{events.map((event) => <div className="activity-item" key={`${event.ts}-${event.type}`}><span className="activity-dot" /><span><b>{eventLabel(event.type)}</b><small>{fmtTime(event.ts)}</small></span></div>)}{!events.length && <p className="muted">ยังไม่มีเหตุการณ์จากตู้</p>}</div></section>
  </main>;
}
