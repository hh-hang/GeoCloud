import { GeoCloudClient } from "./GeoCloudClient.js";
import { GeoCloudError, UnsupportedError } from "./errors.js";
import type { GeoCloudEventMap, GeoCloudEventName } from "./events.js";

export type SessionCredentials = { sessionId: string; token: string };
export type SceneSharing = "shared" | "independent";
export type ViewerSession = SessionCredentials & {
  wsPort?: number;
  sceneId?: string;
  sceneSharing?: SceneSharing;
};
export type LeaseCamera = {
  lon: number;
  lat: number;
  rangeM: number;
  heightM?: number;
  headingDeg?: number;
  pitchDeg?: number;
};
export type NetworkDescriptor = {
  protocolVersion?: number;
  iceServers?: RTCIceServer[];
  sceneMode?: string;
  sceneSharing?: SceneSharing;
  runtimeResources?: boolean;
};
export type Lease = SessionCredentials & NetworkDescriptor & {
  wsPort: number;
  sceneId?: string;
  exampleCamera?: LeaseCamera;
  exampleClock?: string;
};
export type SceneResult = { sceneId: string; sceneMode: string; changed?: boolean };
export type ControlResult = Record<string, unknown>;
type Listener = (payload: unknown) => void;

export interface TransportConfig {
  container: HTMLElement | string | null;
  client: GeoCloudClient;
  wsPort?: number;
  wsUrl?: string;
  token?: string;
  sessionId?: string;
  iceServers?: RTCIceServer[];
  videoElement?: HTMLVideoElement | null;
  initialScene?: string;
  hasExplicitGlobeOptions: boolean;
  onCameraPose?: (camera: Record<string, unknown>) => void;
}

/** 负责会话租约、WebSocket 信令、WebRTC 媒体流与 DataChannel 通道传输。 */
export class SessionTransport {
  private readonly client: GeoCloudClient;
  private video: HTMLVideoElement | null;
  private ownedVideo: HTMLVideoElement | null = null;
  private iceServers?: RTCIceServer[];
  private lease: Lease | null = null;
  private leaseTimer: ReturnType<typeof setInterval> | null = null;
  private connection: ViewerSession | null = null;
  private pc: RTCPeerConnection | null = null;
  private ws: WebSocket | null = null;
  private dc: RTCDataChannel | null = null;
  private closed = false;
  private offerSeen = false;
  private lastPresentedFrameId: number | null = null;
  private sessionId = "";
  private token = "";
  private runtimeAbort = new AbortController();
  private requestSequence = 0;
  private pendingRequests = new Map<number, (error?: Error, data?: ControlResult) => void>();
  private pendingCatalogWaiters: Array<(error?: Error, data?: ControlResult) => void> = [];
  private pendingPickWaiters: Array<(error?: Error, data?: ControlResult) => void> = [];
  private heartbeatTimer: ReturnType<typeof setInterval> | null = null;
  private dcOpenWait: { resolve: () => void; reject: (e: Error) => void } | null = null;
  private listeners = new Map<string, Set<Listener>>();

  constructor(private readonly cfg: TransportConfig) {
    this.client = cfg.client;
    this.video = cfg.videoElement ?? null;
  }

  get session(): ViewerSession | null {
    return this.connection && { ...this.connection };
  }

  get canvas(): HTMLElement | null {
    return this.video;
  }

  get isClosed(): boolean {
    return this.closed;
  }

  get isConnected(): boolean {
    return !!this.connection;
  }

  get hasOpenDc(): boolean {
    return !this.closed && !!this.dc && this.dc.readyState === "open";
  }

  get isManaged(): boolean {
    return !!this.lease;
  }

  getPresentedFrameId(): number | null {
    return this.lastPresentedFrameId;
  }

  clearPresentedFrameId(): void {
    this.lastPresentedFrameId = null;
  }

  getStats(): Promise<RTCStatsReport> | undefined {
    return this.pc?.getStats();
  }

  on<K extends GeoCloudEventName>(event: K, fn: (payload: GeoCloudEventMap[K]) => void): void {
    if (!this.listeners.has(event)) this.listeners.set(event, new Set());
    this.listeners.get(event)!.add(fn as Listener);
  }

  off<K extends GeoCloudEventName>(event: K, fn: (payload: GeoCloudEventMap[K]) => void): void {
    this.listeners.get(event)?.delete(fn as Listener);
  }

  emit<K extends GeoCloudEventName>(event: K, payload: GeoCloudEventMap[K]): void {
    for (const fn of this.listeners.get(event) || []) fn(payload);
  }

  assertOpen(): void {
    if (this.closed) throw new GeoCloudError("viewer destroyed", "InvalidState");
  }

  requireDc(): void {
    if (!this.dc || this.dc.readyState !== "open") {
      throw new GeoCloudError("DataChannel not open", "NotConnected");
    }
  }

  absoluteAssetUrl(url: string): string {
    const page = globalThis.document?.baseURI || globalThis.location?.href || this.client.url("/").href;
    return new URL(url, page).href;
  }

  credentials(): SessionCredentials | undefined {
    return this.lease ? { sessionId: this.lease.sessionId, token: this.lease.token } : undefined;
  }

  async open(managed: boolean): Promise<{
    runtimeDefault: boolean;
    sceneId?: string;
    sceneSharing: SceneSharing;
    sceneMode: string;
    camera?: LeaseCamera;
    clock?: string;
  }> {
    const direct = !managed || this.cfg.token !== undefined;
    let port = this.cfg.wsPort;
    let network: NetworkDescriptor = {};
    let sameOriginSignaling = false;
    if (direct && ((!port && !this.cfg.wsUrl) || !this.cfg.token)) {
      throw new GeoCloudError("direct connect requires wsPort + token, or wsUrl + token", "InvalidArgument");
    }
    if (direct && this.cfg.initialScene !== undefined) {
      throw new GeoCloudError("initialScene requires a managed session", "InvalidArgument");
    }
    this.mountVideo();
    if (managed) {
      const response = await fetch(this.client.url("/api/network"), { cache: "no-store", redirect: "manual" });
      if (response.type === "opaqueredirect" || response.status === 401 || response.status === 403) {
        throw new GeoCloudError("访问验证已失效，请刷新网页重新验证", "Unauthorized");
      }
      if (response.ok) {
        network = await response.json() as NetworkDescriptor;
        if (network.protocolVersion !== undefined && network.protocolVersion !== 1) {
          throw new GeoCloudError("客户端与服务端协议版本不兼容", "UnsupportedProtocol");
        }
        sameOriginSignaling = response.headers.get("X-GeoCloud-Signaling") === "same-origin";
      } else if (!direct) {
        throw new GeoCloudError("无法读取渲染服务配置", "Unavailable");
      }
    }
    this.assertOpen();
    if (!direct && network.runtimeResources !== true && this.cfg.hasExplicitGlobeOptions) {
      throw new UnsupportedError("This service does not support independent Viewer globe options");
    }
    const runtimeDefault = !direct && network.runtimeResources === true && this.cfg.initialScene === undefined;
    let sceneId: string | undefined;
    let sceneSharing: SceneSharing = "shared";
    let camera: LeaseCamera | undefined;
    let clock: string | undefined;
    this.iceServers = this.cfg.iceServers ?? network.iceServers;
    if (direct) {
      this.sessionId = this.cfg.sessionId || `sdk-${port ?? "direct"}`;
      this.token = this.cfg.token!;
    } else {
      const lease = await this.post<Lease>("/api/sessions", {
        wsPort: port,
        initialScene: runtimeDefault ? "empty" : this.cfg.initialScene,
      });
      this.lease = lease;
      this.assertOpen();
      if (this.cfg.initialScene !== undefined && lease.sceneId !== this.cfg.initialScene) {
        throw new GeoCloudError("服务未确认所选初始场景", "Unavailable");
      }
      port = lease.wsPort;
      this.sessionId = lease.sessionId;
      this.token = lease.token;
      this.iceServers = lease.iceServers ?? this.iceServers;
      sceneId = lease.sceneId;
      sceneSharing = lease.sceneSharing ?? "shared";
      camera = lease.exampleCamera;
      clock = lease.exampleClock;
      network.sceneMode = lease.sceneMode ?? network.sceneMode;
      globalThis.window?.addEventListener("pagehide", this.onPageHide);
      this.leaseTimer = setInterval(() => {
        const credentials = this.credentials();
        if (credentials) void this.post("/api/sessions/status", credentials).catch(() => undefined);
      }, 20000);
    }
    const page = this.client.url("");
    const protocol = page.protocol === "https:" ? "wss:" : "ws:";
    const endpoint = sameOriginSignaling ? `${page.host}/ws/${port}` : `${page.hostname}:${port}/`;
    await this.openSocket(this.cfg.wsUrl ?? `${protocol}//${endpoint}`);
    this.assertOpen();
    await this.waitDataChannel(90000);
    this.connection = { sessionId: this.sessionId, token: this.token, wsPort: port, sceneId, sceneSharing };
    return {
      runtimeDefault,
      sceneId,
      sceneSharing,
      sceneMode: network.sceneMode ?? "empty",
      camera,
      clock,
    };
  }

  async failAndCleanup(): Promise<void> {
    this.closeTransport();
    await this.releaseLease();
  }

  async destroy(): Promise<void> {
    if (this.closed) return;
    this.closed = true;
    this.runtimeAbort.abort();
    this.closeTransport();
    await this.releaseLease();
  }

  updateConnectionScene(sceneId: string): void {
    if (this.connection) this.connection.sceneId = sceneId;
  }

  sendGeo(msg: Record<string, unknown>): void {
    this.requireDc();
    this.dc!.send(JSON.stringify(msg));
  }

  async requestLayerChange(fields: Record<string, unknown>, timeoutMs = 5000): Promise<ControlResult> {
    return this.requestControl<ControlResult>("geo-layer", fields, timeoutMs);
  }

  requestEntity(fields: Record<string, unknown>, timeoutMs = 8000): Promise<ControlResult> {
    return this.requestControl<ControlResult>("geo-entity", fields, timeoutMs);
  }

  requestControl<T>(type: string, fields: Record<string, unknown>, timeoutMs: number): Promise<T> {
    return new Promise((resolve, reject) => {
      const requestId = ++this.requestSequence;
      const finish = (error?: Error, data?: ControlResult) => {
        clearTimeout(timer);
        this.pendingRequests.delete(requestId);
        if (error) reject(error);
        else resolve(data as T);
      };
      const message = type === "geo-scene"
        ? "场景切换超时"
        : type === "geo-pick"
          ? "坐标拾取超时"
          : type === "geo-entity"
            ? "实体操作超时"
            : type === "geo-camera"
              ? "相机操作超时"
              : "图层操作超时";
      const timer = setTimeout(() => finish(new GeoCloudError(message, "Timeout")), timeoutMs);
      this.pendingRequests.set(requestId, finish);
      try {
        this.sendGeo({ type, ...fields, requestId });
      } catch (error) {
        finish(error instanceof Error ? error : new Error(String(error)));
      }
    });
  }

  requestLayerCatalog(timeoutMs = 5000): Promise<ControlResult> {
    return this.awaitChannelReply(
      this.pendingCatalogWaiters,
      "读取图层清单超时",
      () => this.sendGeo({ type: "geo-layer", operation: "list" }),
      timeoutMs,
    );
  }

  requestPick(normalizedScreenX: number, normalizedScreenY: number, timeoutMs = 5000): Promise<ControlResult> {
    const fid = this.lastPresentedFrameId;
    if (fid == null) return Promise.reject(new GeoCloudError("no presentedFrameId yet", "Unavailable"));
    return this.requestControl<ControlResult>(
      "geo-pick",
      {
        presentedFrameId: fid,
        normalizedScreenX,
        normalizedScreenY,
      },
      timeoutMs,
    );
  }

  async createRuntime(kind: string, options: object): Promise<{ id: string; kind: string }> {
    this.assertOpen();
    this.requireDc();
    if (!this.lease || this.connection?.sceneSharing !== "independent") {
      throw new UnsupportedError("Direct resource loading requires a managed independent Viewer");
    }
    const credentials = this.credentials()!;
    const result = await this.client.request<{ resource: { id: string; kind: string } }>("/api/sessions/resources", {
      method: "POST",
      body: JSON.stringify({ ...credentials, kind, options }),
      signal: this.runtimeAbort.signal,
    });
    this.assertOpen();
    if (this.lease?.sessionId !== credentials.sessionId) {
      throw new GeoCloudError("渲染服务已断开", "NotConnected");
    }
    return result.resource;
  }

  async releaseRuntime(id: string): Promise<void> {
    const credentials = this.credentials();
    if (credentials) await this.post("/api/sessions/resources/remove", { ...credentials, id });
  }

  post<T>(path: string, body: object, keepalive = false): Promise<T> {
    return this.client.request<T>(path, { method: "POST", body: JSON.stringify(body), keepalive });
  }

  private awaitChannelReply(
    queue: Array<(error?: Error, data?: ControlResult) => void>,
    timeoutMessage: string,
    send: () => void,
    timeoutMs: number,
  ): Promise<ControlResult> {
    return new Promise((resolve, reject) => {
      let settled = false;
      const finish = (error?: Error, data?: ControlResult) => {
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        const idx = queue.indexOf(finish);
        if (idx >= 0) queue.splice(idx, 1);
        if (error) reject(error);
        else resolve(data ?? {});
      };
      const timer = setTimeout(() => finish(new GeoCloudError(timeoutMessage, "Timeout")), timeoutMs);
      queue.push(finish);
      try {
        send();
      } catch (error) {
        finish(error instanceof Error ? error : new Error(String(error)));
      }
    });
  }

  private mountVideo(): void {
    if (this.video || this.cfg.container === null) return;
    const container = typeof this.cfg.container === "string"
      ? document.getElementById(this.cfg.container)
      : this.cfg.container;
    if (!container) throw new GeoCloudError("viewer container not found", "InvalidArgument");
    const video = container.ownerDocument.createElement("video");
    video.autoplay = true;
    video.muted = true;
    video.playsInline = true;
    Object.assign(video.style, { display: "block", width: "100%", height: "100%", objectFit: "contain" });
    container.append(video);
    this.video = this.ownedVideo = video;
  }

  private onPageHide = () => { void this.releaseLease(true); };

  private async releaseLease(keepalive = false): Promise<void> {
    const credentials = this.credentials();
    this.lease = null;
    if (this.leaseTimer) clearInterval(this.leaseTimer);
    this.leaseTimer = null;
    globalThis.window?.removeEventListener("pagehide", this.onPageHide);
    if (credentials) await this.post("/api/sessions/stop", credentials, keepalive).catch(() => undefined);
  }

  private closeTransport(): void {
    if (this.heartbeatTimer) clearInterval(this.heartbeatTimer);
    this.heartbeatTimer = null;
    this.dcOpenWait?.reject(new GeoCloudError("渲染服务已断开", "NotConnected"));
    this.failPendingRequests();
    const { dc, pc, ws } = this;
    this.dc = this.pc = this.ws = null;
    this.connection = null;
    this.offerSeen = false;
    this.lastPresentedFrameId = null;
    dc?.close();
    pc?.close();
    ws?.close();
    if (this.video) this.video.srcObject = null;
    if (this.ownedVideo) {
      this.ownedVideo.remove();
      this.ownedVideo = this.video = null;
    }
  }

  private failPendingRequests(): void {
    const error = new GeoCloudError("渲染服务已断开", "NotConnected");
    for (const finish of this.pendingRequests.values()) finish(error);
    this.pendingRequests.clear();
    for (const waiter of [...this.pendingCatalogWaiters]) waiter(error);
    for (const waiter of [...this.pendingPickWaiters]) waiter(error);
  }

  private waitDataChannel(ms: number): Promise<void> {
    if (this.dc?.readyState === "open") return Promise.resolve();
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.dcOpenWait = null;
        reject(new GeoCloudError("DataChannel open timeout", "Timeout"));
      }, ms);
      this.dcOpenWait = {
        resolve: () => {
          clearTimeout(timer);
          this.dcOpenWait = null;
          resolve();
        },
        reject: (e) => {
          clearTimeout(timer);
          this.dcOpenWait = null;
          reject(e);
        },
      };
    });
  }

  private async openSocket(url: string): Promise<void> {
    const ws = new WebSocket(url);
    this.ws = ws;
    await new Promise<void>((resolve, reject) => {
      const t = setTimeout(() => reject(new Error("ws timeout")), 15000);
      ws.onopen = () => {
        clearTimeout(t);
        resolve();
      };
      ws.onerror = () => {
        clearTimeout(t);
        reject(new Error("ws error"));
      };
      ws.onclose = () => {
        clearTimeout(t);
        reject(new Error("signaling closed"));
      };
    });

    if (this.ws !== ws) throw new GeoCloudError("signaling closed", "NotConnected");
    this.heartbeatTimer = setInterval(() => {
      if (this.ws?.readyState === WebSocket.OPEN) {
        this.ws.send(JSON.stringify({ type: "heartbeat" }));
      }
    }, 2000);

    ws.onmessage = async (ev) => {
      if (this.ws !== ws) return;
      try {
        const j = JSON.parse(String(ev.data));
        if (j.type === "session-hello") {
          ws.send(JSON.stringify({ type: "hello", token: this.token }));
          if (j.offerMode === "client") await this.startClientOffer(j);
          return;
        }
        if (j.type === "server-answer") {
          if (!this.pc) throw new GeoCloudError("Unexpected server-answer", "Signal");
          await this.pc.setRemoteDescription({ type: "answer", sdp: j.sdp });
          return;
        }
        if (j.type === "offer") {
          await this.onServerOffer(j);
          return;
        }
        if (j.type === "negotiation-failed") {
          const err = new GeoCloudError(String(j.reason || "negotiation-failed"), "Negotiation");
          this.dcOpenWait?.reject(err);
          this.emit("error", { error: err });
          return;
        }
        if (j.type === "error") {
          this.emit("error", {
            error: new GeoCloudError(String(j.message || j.error || "signal"), "Signal"),
          });
        }
      } catch (e) {
        if (this.ws !== ws) return;
        const err = e instanceof Error ? e : new Error(String(e));
        this.dcOpenWait?.reject(err);
        this.emit("error", { error: err });
      }
    };

    ws.onclose = () => {
      if (this.ws !== ws) return;
      this.closeTransport();
      void this.releaseLease();
      this.emit("disconnected", { reason: "ws-close" });
    };
  }

  private makePeer(clientCreatesDc: boolean): RTCPeerConnection {
    const iceServers: RTCIceServer[] = [];
    for (const { urls, username, credential } of this.iceServers ?? []) {
      const candidates = Array.isArray(urls) ? urls : [urls];
      const stun = candidates.filter((url) => /^stuns?:/i.test(url));
      const turn = candidates.filter((url) => /^turns?:/i.test(url));
      if (stun.length) iceServers.push({ urls: stun });
      if (turn.length && username && credential) iceServers.push({ urls: turn, username, credential });
    }
    const pc = new RTCPeerConnection({ iceServers, iceTransportPolicy: "all" });
    this.pc = pc;
    pc.onconnectionstatechange = () => {
      if (this.pc === pc && (pc.connectionState === "failed" || pc.connectionState === "closed")) {
        this.dcOpenWait?.reject(new Error(`WebRTC ${pc.connectionState}`));
      }
    };
    pc.ondatachannel = (ev) => {
      if (this.pc === pc && ev.channel.label === "camera") this.attachDc(ev.channel);
    };
    if (clientCreatesDc) {
      pc.addTransceiver("video", { direction: "recvonly" });
      this.attachDc(pc.createDataChannel("camera"));
    }
    pc.ontrack = (ev) => {
      const el = this.pc === pc ? this.video : null;
      if (el) {
        el.srcObject = new MediaStream([ev.track]);
        void el.play().catch(() => undefined);
      }
    };
    return pc;
  }

  private async startClientOffer(hello: {
    profile?: string;
    width?: number;
    height?: number;
    fps?: number;
    codec?: string;
  }): Promise<void> {
    if (this.offerSeen) throw new GeoCloudError("Duplicate negotiation", "Signal");
    this.offerSeen = true;
    const pc = this.makePeer(true);
    await pc.setLocalDescription(await pc.createOffer());
    await this.waitIce(pc);
    if (this.pc !== pc) return;
    this.ws?.send(JSON.stringify({ type: "client-offer", sdp: pc.localDescription?.sdp }));
    void hello;
  }

  private async onServerOffer(j: {
    sdp: string;
    codec?: string;
    profile?: string;
    width?: number;
    height?: number;
    fps?: number;
  }): Promise<void> {
    if (this.offerSeen) throw new GeoCloudError("Duplicate offer", "Signal");
    this.offerSeen = true;
    const pc = this.makePeer(false);
    await pc.setRemoteDescription({ type: "offer", sdp: j.sdp });
    const answer = await pc.createAnswer();
    await pc.setLocalDescription(answer);
    await this.waitIce(pc);
    if (this.pc !== pc) return;
    this.ws?.send(
      JSON.stringify({
        type: "answer",
        sdp: pc.localDescription?.sdp,
        probe: {
          supported: true,
          smooth: true,
          profile: j.profile,
          width: j.width,
          height: j.height,
          fps: j.fps,
          bitrate: 5000000,
        },
      }),
    );
  }

  private attachDc(dc: RTCDataChannel): void {
    this.dc = dc;
    const markOpen = () => {
      if (this.dc === dc && dc.readyState === "open") this.dcOpenWait?.resolve();
    };
    dc.onopen = markOpen;
    dc.addEventListener("close", () => {
      if (this.dc === dc) this.failPendingRequests();
    });
    if (dc.readyState === "open") markOpen();
    dc.onmessage = (ev) => {
      if (this.dc !== dc) return;
      try {
        const j = JSON.parse(typeof ev.data === "string" ? ev.data : new TextDecoder().decode(ev.data));
        if (j.type === "presented-frame" && Number.isFinite(j.presentedFrameId)) {
          this.lastPresentedFrameId = j.presentedFrameId;
          if (j.camera && typeof j.camera === "object") {
            this.cfg.onCameraPose?.(j.camera as Record<string, unknown>);
          }
          this.emit("framePresented", { presentedFrameId: j.presentedFrameId });
        } else if (j.type === "geo-pick-result") {
          const finish = typeof j.requestId === "number" ? this.pendingRequests.get(j.requestId) : undefined;
          if (finish) finish(undefined, j);
          else this.pendingPickWaiters.shift()?.(undefined, j);
          this.emit("picked", j);
        } else if (j.type === "geo-entity-result") {
          const finish = this.pendingRequests.get(j.requestId);
          const reason = String(j.error || "operation-failed");
          const delivered = j.ok === true || Array.isArray(j.results);
          finish?.(delivered ? undefined : new GeoCloudError(reason, reason), j);
        } else if (j.type === "geo-camera-result") {
          const finish = typeof j.requestId === "number" ? this.pendingRequests.get(j.requestId) : undefined;
          const reason = String(j.error || "operation-failed");
          finish?.(j.ok === true ? undefined : new GeoCloudError(reason, reason), j);
        } else if (j.type === "geo-layer-result" || j.type === "geo-scene-result") {
          const finish = this.pendingRequests.get(j.requestId);
          const reason = String(j.error || "operation-failed");
          finish?.(j.ok === true ? undefined : new GeoCloudError(reason, reason), j);
          if (j.type === "geo-layer-result") this.emit("layerChanged", j);
        } else if (j.type === "geo-layer-catalog") {
          const waiter = this.pendingCatalogWaiters.shift();
          waiter?.(undefined, j);
          this.emit("layerChanged", j);
        } else if (j.type === "quality-state") {
          this.emit("qualityChanged", j);
        } else if (j.type === "geo-imagery-credit") {
          this.emit("imageryCredit", j);
        } else if (j.type === "render-stats") {
          this.emit("performanceUpdated", j);
        }
      } catch (e) {
        this.emit("error", { error: e instanceof Error ? e : new Error(String(e)) });
      }
    };
  }

  private waitIce(pc: RTCPeerConnection): Promise<void> {
    return new Promise((resolve, reject) => {
      if (pc.iceGatheringState === "complete") return resolve();
      const hasTurn = Boolean(this.iceServers?.some((entry) => Boolean(entry.credential)));
      let done = false;
      let gotAny = false;
      let settleTimer: ReturnType<typeof setTimeout> | null = null;

      const finish = (error?: Error) => {
        if (done) return;
        done = true;
        clearTimeout(hardTimer);
        clearTimeout(fallbackTimer);
        if (settleTimer) clearTimeout(settleTimer);
        pc.removeEventListener("icegatheringstatechange", onState);
        pc.removeEventListener("icecandidate", onCandidate);
        if (error) reject(error);
        else resolve();
      };

      const scheduleSettle = (ms: number) => {
        if (!settleTimer) settleTimer = setTimeout(() => finish(), ms);
      };

      const onState = () => {
        if (pc.iceGatheringState === "complete") finish();
      };

      const onCandidate = (ev: RTCPeerConnectionIceEvent) => {
        if (!ev.candidate || !ev.candidate.candidate) {
          finish();
          return;
        }
        gotAny = true;
        const text = ev.candidate.candidate;
        const isRelay = ev.candidate.type === "relay" || text.includes(" typ relay");
        if (hasTurn) {
          if (isRelay) scheduleSettle(800);
        } else {
          scheduleSettle(600);
        }
      };

      // Avoid waiting 45s for unreachable TURN ports once we already have usable candidates.
      const fallbackTimer = setTimeout(() => {
        if (gotAny || pc.localDescription?.sdp?.includes("a=candidate:")) finish();
      }, hasTurn ? 6000 : 3000);
      const hardTimer = setTimeout(() => finish(new Error("ICE timeout")), 20000);

      pc.addEventListener("icegatheringstatechange", onState);
      pc.addEventListener("icecandidate", onCandidate);
      onState();
    });
  }
}
