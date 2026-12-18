#!/usr/bin/env python3
"""GeoCloud 集中式服务：单个 geocloud_server GPU worker，两个可挂载的 WebRTC 会话。"""
import argparse, ipaddress, json, logging, mimetypes, os, secrets, subprocess, threading, time, uuid
from http.server import ThreadingHTTPServer, SimpleHTTPRequestHandler
from pathlib import Path
from logging.handlers import RotatingFileHandler
from urllib.parse import unquote, urlparse
import geocloud_api as api
import geocloud_vector_import as vector_import
from geocloud_turn import SECRET_KEYS, TurnCredentials
from geocloud_assets import load_examples, runtime_tilesets, prepare_tileset, is_remote_tileset
from geocloud_catalog import Catalog, CatalogConflict, CatalogNotFound
from geocloud_runtime import AssetOrigins, SessionResources

EXAMPLE_CATALOG = Path(__file__).resolve().parents[1] / 'examples/config/scenes.json'
EXAMPLE_ENV_KEYS = (
    'GEOCLOUD_CESIUM_ION_ASSET', 'GEOCLOUD_CESIUM_TILESET',
    'GEOCLOUD_TILESET', 'GEOCLOUD_DEFAULT_TILESET', 'GEOCLOUD_FUSE_TILESET',
    'GEOCLOUD_VECTOR', 'GEOCLOUD_VECTOR_PATH', 'GEOCLOUD_VECTOR_LAYER_ID', 'GEOCLOUD_VECTOR_DATASET_ID',
)


def _bundled_examples(content_root):
    datasets_path = EXAMPLE_CATALOG.with_name('datasets.json')
    if not EXAMPLE_CATALOG.is_file() or not datasets_path.is_file():
        return {}, {}
    sources = json.loads(datasets_path.read_text(encoding='utf-8'))
    for item in sources.values():
        rel = item.get('path')
        if rel:
            target = (content_root / rel).resolve()
            if not target.is_relative_to(content_root) or not target.is_file():
                return {}, {}
    return load_examples(EXAMPLE_CATALOG), sources


class CentralWorker:
    def __init__(self, exe, work, env, port_a, port_b, logger, warm=300, tileset=None,
                 *, content_root, scene_mode='globe', bind_address='127.0.0.1',
                 udp_base=41000, gpu=0, codec='h265', example_id=None, scene_sharing='shared',
                 catalog_file=None, max_sessions=2, allowed_origins=(), asset_origins=(),
                 startup_example=None, desktop_preview=False):
        self.exe, self.work, self.env = Path(exe).resolve(), Path(work), dict(env)
        self.content_root = Path(content_root).resolve()
        self.turn = TurnCredentials(env)
        if scene_mode != 'globe':
            raise ValueError('Only globe scene mode is supported')
        self.scene_mode = scene_mode
        self.scene_sharing = scene_sharing
        self.bind_address, self.udp_base, self.gpu, self.codec = bind_address, udp_base, gpu, codec
        self.stream_profile = f"{self.env.get('GEOCLOUD_HEIGHT', '720')}p{self.env.get('GEOCLOUD_WORKER_FPS', '30')}"
        self.port_a, self.port_b = port_a, port_b
        self.tileset = tileset
        self.max_sessions = max_sessions
        self.allowed_origins = set(allowed_origins)
        self.asset_origins = tuple(asset_origins)
        AssetOrigins(self.asset_origins)
        self.examples, sources = _bundled_examples(self.content_root) if catalog_file is None else ({}, {})
        self.example_env = None
        if startup_example is not None:
            if startup_example not in self.examples:
                raise ValueError(f'Unknown example: {startup_example}')
            entry = self.examples[startup_example]
            _, self.scene_mode, self.tileset, self.example_env = self._example_runtime(
                entry, tileset=tileset, preserve_imagery=True)
            if tileset is None:
                example_id = startup_example
        if desktop_preview:
            self.env['GEOCLOUD_DESKTOP_PREVIEW'] = '1'
        seeds = []
        seed_scenes = []
        if self.examples:
            seeds = [dict(id=key, **value) for key, value in sources.items()]
            for dataset in seeds:
                if dataset["kind"] == "imagery" and not any(
                        field in dataset for field in ("path", "url", "assetId")):
                    dataset["assetId"] = 2
            seed_scenes = [
                {key: entry[key] for key in ("id", "mode", "camera", "clock", "layers", "globeShow") if key in entry}
                for entry in self.examples.values()]
            for scene in seed_scenes:
                scene["name"] = self.examples[scene["id"]]["title"]
                scene["layers"] = [dict(layer) for layer in scene["layers"]]
                for layer in scene["layers"]:
                    layer.pop("kind", None)
                    layer.pop("heightOffsetM", None)
        self.catalog = Catalog(catalog_file or self.work / "catalog.json", self.content_root, seeds, seed_scenes)
        self.runtime_tilesets = runtime_tilesets(self.examples, self.content_root)
        self.example_id = example_id if example_id in self.examples else None
        if scene_sharing == 'independent' and self.example_id is None:
            self.example_id = next(iter(self.examples), "empty")
        if example_id is not None and scene_sharing == "independent":
            self.catalog.get("scenes", example_id)
            self.example_id = example_id
        self.log = logger
        self.warm = warm
        self.child = None
        self.lock = threading.RLock()
        ctrl = Path(work) / 'control'
        ctrl.mkdir(parents=True, exist_ok=True)
        self.ctrl_a = ctrl / 'slot-A'
        self.ctrl_b = ctrl / 'slot-B'
        self.slots = [
            {'id': 0, 'wsPort': port_a, 'token': self.env.get('GEOCLOUD_TOKEN_A') or secrets.token_urlsafe(24), 'sessionId': None, 'state': 'idle',
             'udp': [udp_base, udp_base + 99], 'ctrl': self.ctrl_a, 'sceneJob': None, 'qualityState': None,
             'label': 'A', 'attachedAt': None, 'lastActivity': None, 'nativeAlive': False, 'nativeStreaming': False},
            {'id': 1, 'wsPort': port_b, 'token': self.env.get('GEOCLOUD_TOKEN_B') or secrets.token_urlsafe(24), 'sessionId': None, 'state': 'idle',
             'udp': [udp_base + 100, udp_base + 199], 'ctrl': self.ctrl_b, 'sceneJob': None, 'qualityState': None,
             'label': 'B', 'attachedAt': None, 'lastActivity': None, 'nativeAlive': False, 'nativeStreaming': False},
        ]
        self.closing = False
        self.wake = threading.Event()
        self._ready_a = False
        self._ready_b = False
        self._restarting = False
        self.generation = 0
        self.browser_stats = {}
        self.vector_imports = {}
        try:
            self.slot_stale_sec = max(0, int(os.environ.get('GEOCLOUD_SLOT_STALE_SEC', '90')))
        except ValueError:
            self.slot_stale_sec = 90

    def _clear_slot(self, s, reason):
        if s['state'] != 'idle' or s['sessionId']:
            self.log.info('[SESSION SLOT RESET] ws=%s label=%s reason=%s', s['wsPort'], s.get('label'), reason)
        resources = s.pop('resources', None)
        if resources:
            resources.close()
        sid = s['sessionId']
        if sid:
            self._cleanup_session_imports(sid)
        s['state'] = 'idle'
        s['sessionId'] = None
        s['sceneJob'] = None
        s['qualityState'] = None
        s['attachedAt'] = None
        s['lastActivity'] = None
        if sid:
            self.browser_stats.pop(sid, None)
        for suffix in ('.scene-request', '.scene-result', '.scene-request.tmp', '.scene-result.tmp',
                       '.ice-config', '.ice-config.tmp', '.runtime-catalog', '.runtime-catalog.tmp'):
            p = Path(str(s['ctrl']) + suffix)
            try:
                p.unlink(missing_ok=True)
            except OSError:
                pass

    def _reset_slots(self, reason):
        for s in self.slots:
            self._clear_slot(s, reason)

    def _free_slot_by_label(self, label, reason, native_dead=False):
        with self.lock:
            for s in self.slots:
                if s.get('label') != label:
                    continue
                if native_dead:
                    s['nativeAlive'] = False
                    s['nativeStreaming'] = False
                if s['state'] != 'idle' or s['sessionId']:
                    self._clear_slot(s, reason)
                    # _clear_slot 会清空活动状态；保留上文设置的 nativeAlive 标志
                    if native_dead:
                        s['nativeAlive'] = False
                    self.log.info('[SESSION DETACH] ws=%s label=%s slot freed (%s) nativeAlive=%s',
                                  s['wsPort'], label, reason, s['nativeAlive'])
                    return True
                if native_dead:
                    self.log.info('[SESSION NATIVE DEAD] ws=%s label=%s reason=%s', s['wsPort'], label, reason)
                    return True
        return False

    def _worker_alive(self):
        return self.child is not None and self.child.poll() is None

    def ensure_worker(self):
        """原生 worker 在双流排空后退出时，重启并释放 HTTP 槽位。"""
        with self.lock:
            if self.closing:
                return
            if self._worker_alive():
                return
            if self._restarting:
                return
            self._restarting = True
            reason = 'worker-missing' if self.child is None else f'worker-exit-{self.child.returncode}'
            self._reset_slots(reason)
        try:
            self.log.info('[CENTRAL WORKER RESTART] %s', reason)
            self.start_worker()
        finally:
            with self.lock:
                self._restarting = False

    def start_worker(self):
        self.work.mkdir(parents=True, exist_ok=True)
        self._ready_a = False
        self._ready_b = False
        self._independent_ready = False
        with self.lock:
            for s in self.slots:
                s['nativeAlive'] = False
                s['nativeStreaming'] = False
        env = dict(self.env)
        for key in SECRET_KEYS:
            env.pop(key, None)
        env.pop('GEOCLOUD_SCENE_PRESETS', None)
        env.pop('GEOCLOUD_SCENE_CATALOG', None)
        env['GEOCLOUD_SESSION_TURN'] = '1' if self.turn.enabled else '0'
        if self.example_env is not None:
            for key in EXAMPLE_ENV_KEYS:
                env.pop(key, None)
            env.update(self.example_env)
        env['GEOCLOUD_RUNTIME_TILESETS'] = json.dumps(self.runtime_tilesets, allow_nan=False)
        stop_path = self.work / 'worker.stop'
        stop_path.unlink(missing_ok=True)
        env.update({
            'GEOCLOUD_STOP_FILE': str(stop_path),
            'GEOCLOUD_SUPERVISOR_PID': str(os.getpid()),
            'GEOCLOUD_KEEP_WARM': '1' if self.warm > 0 else '0',
            'GEOCLOUD_WARM_SECONDS': str(self.warm),
            'GEOCLOUD_TOKEN_A': self.slots[0]['token'],
            'GEOCLOUD_TOKEN_B': self.slots[1]['token'],
            'GEOCLOUD_CTRL_A': str(self.ctrl_a),
            'GEOCLOUD_CTRL_B': str(self.ctrl_b),
            'GEOCLOUD_INTEROP_MODE': 'direct',
            'GEOCLOUD_EXECUTION': 'pipeline',
            'GEOCLOUD_MAX_INFLIGHT': '1',
            'GEOCLOUD_NVENC_MODE': env.get('GEOCLOUD_NVENC_MODE', 'sync'),
            'GEOCLOUD_WORKER_CODEC': 'h265' if self.codec == 'auto' else self.codec,
            'GEOCLOUD_AUTO_CODEC': '1' if self.codec == 'auto' else '0',
            'GEOCLOUD_BIND_ADDRESS': self.bind_address,
            'GEOCLOUD_UDP_BASE': str(self.udp_base),
            'GEOCLOUD_CUDA_DEVICE': str(self.gpu),
            'GEOCLOUD_GPU_DEVICE': str(self.gpu),
            'GEOCLOUD_VIDEO_BACKEND': env.get('GEOCLOUD_VIDEO_BACKEND', 'auto'),
            'GEOCLOUD_OFFER_MODE': 'client',
            'GEOCLOUD_H264_POLICY': 'strict',
            'GEOCLOUD_ADAPTIVE_BITRATE': '0',
            # Phase B：continuous（基线）| hybrid | on-demand
            'GEOCLOUD_RENDER_MODE': env.get('GEOCLOUD_RENDER_MODE', 'continuous'),
            'GEOCLOUD_IDLE_TIMEOUT_MS': env.get('GEOCLOUD_IDLE_TIMEOUT_MS', '500'),
            'GEOCLOUD_IDLE_RENDER_FPS': env.get('GEOCLOUD_IDLE_RENDER_FPS', '3'),
            'GEOCLOUD_IDLE_ENCODE_FPS': env.get('GEOCLOUD_IDLE_ENCODE_FPS', '5'),
            # Phase D-1：相机驱动瓦片刷新（默认关闭）
            'GEOCLOUD_LIVE_TILES': env.get('GEOCLOUD_LIVE_TILES', '0'),
            'GEOCLOUD_TILE_REFRESH_MS': env.get('GEOCLOUD_TILE_REFRESH_MS', '250'),
            'GEOCLOUD_TILE_MOVE_EPS': env.get('GEOCLOUD_TILE_MOVE_EPS', '2'),
            # Phase D-1.1：在分歧瓦片区域间平移相机（可选压测）
            'GEOCLOUD_AUTO_TRAVEL': env.get('GEOCLOUD_AUTO_TRAVEL', '0'),
            # Phase D-2：跨会话优先共享的加载规划
            'GEOCLOUD_DEMAND_MERGE': env.get('GEOCLOUD_DEMAND_MERGE', '0'),
            # Phase D-3：运动 ghost-view 预测预加载（默认关闭）
            'GEOCLOUD_PREDICT_PRELOAD': env.get('GEOCLOUD_PREDICT_PRELOAD', '0'),
            'GEOCLOUD_PREDICT_METERS': env.get('GEOCLOUD_PREDICT_METERS', '60'),
            'GEOCLOUD_PREDICT_BUDGET': env.get('GEOCLOUD_PREDICT_BUDGET', '2'),
            # 运维：瓦片日志限速 + GPU 计时导出
            'GEOCLOUD_TILE_LOG_MS': env.get('GEOCLOUD_TILE_LOG_MS', '2000'),
            'GEOCLOUD_GPU_TIMING': env.get('GEOCLOUD_GPU_TIMING', '1'),
        })
        # 现场漫游需要可用常驻预算；softLimit=2 仅用于 LRU 单元压测。
        if env.get('GEOCLOUD_LIVE_TILES', '0') in ('1', 'true', 'TRUE', 'yes', 'on') and not env.get('GEOCLOUD_TILE_SOFT_LIMIT'):
            env['GEOCLOUD_TILE_SOFT_LIMIT'] = '64'
        self.log.info('[ENGINE FLAGS] LIVE_TILES=%s AUTO_TRAVEL=%s DEMAND_MERGE=%s PREDICT=%s RENDER_MODE=%s staleSec=%s',
                      env.get('GEOCLOUD_LIVE_TILES'), env.get('GEOCLOUD_AUTO_TRAVEL'),
                      env.get('GEOCLOUD_DEMAND_MERGE'), env.get('GEOCLOUD_PREDICT_PRELOAD'),
                      env.get('GEOCLOUD_RENDER_MODE'), self.slot_stale_sec)
        if self.tileset:
            tileset = prepare_tileset(self.tileset, self.work)
            env['GEOCLOUD_TILESET'] = str(tileset)
            self.log.info('[CENTRAL TILESET] %s', tileset)
        independent = self.scene_sharing == 'independent'
        cmd = [str(self.exe), '--globe-live', str(self.port_a), str(self.port_b)]
        if independent:
            for key in EXAMPLE_ENV_KEYS:
                env.pop(key, None)
            env['GEOCLOUD_CESIUM_ION_ASSET'] = '0'
            env['GEOCLOUD_SCENE_PRESETS'] = '{}'
            env['GEOCLOUD_SCENE_CATALOG'] = str(self.catalog.path)
        env['GEOCLOUD_MODEL'] = ''
        self.log.info('[CENTRAL WORKER START] scene=%s %s cwd=%s', self.scene_mode, ' '.join(cmd), self.content_root)
        with self.lock:
            if self.closing:
                raise OSError('Service stopping')
            child = subprocess.Popen(cmd, cwd=str(self.content_root), env=env,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                     text=True, encoding='utf-8', errors='replace', bufsize=1,
                                     creationflags=getattr(subprocess, 'CREATE_NEW_PROCESS_GROUP', 0))
            self.child = child
            self.generation += 1
        threading.Thread(target=self._read, args=(child,), daemon=True).start()
        deadline = time.time() + 120
        while time.time() < deadline and child.poll() is None:
            if self._ready_a and self._ready_b:
                if independent and not self._independent_ready:
                    raise OSError('Independent scenes require a rebuilt geocloud_server executable')
                self.log.info('[GPU ENGINE READY] centralized dual-session worker pid=%s generation=%s',
                              child.pid, self.generation)
                return
            time.sleep(0.2)
        raise OSError('Central worker failed to become ready')

    def _read(self, child):
        assert child and child.stdout
        for line in child.stdout:
            line = line.rstrip()
            self.log.info('%s', line)
            with self.lock:
                if self.child is not child:
                    continue
                if line == '[SCENE SHARING] independent':
                    self._independent_ready = True
                for slot in self.slots:
                    label = slot['label']
                    events = [prefix for prefix in (f'[P0 WEBRTC] {label} ', f'[GLOBE LIVE] {label} ')
                              if line.startswith(prefix)]
                    if not events:
                        continue
                    event = line[len(events[0]):]
                    if event.startswith('waiting connect'):
                        slot['nativeAlive'] = True
                        slot['nativeStreaming'] = False
                        if label == 'A':
                            self._ready_a = True
                        else:
                            self._ready_b = True
                    elif event.startswith('streaming'):
                        slot['nativeStreaming'] = True
                    elif event.startswith(('drained', 'session end', 'warm expired', 'no browser', 'ERROR')):
                        self._free_slot_by_label(label, 'native-session-ended', native_dead=True)
                if line.startswith('[P0 WEBRTC] PASS'):
                    self._reset_slots('native-pass')

    def _reap_stale_slots(self):
        if self.slot_stale_sec <= 0:
            return
        now = time.time()
        with self.lock:
            for s in self.slots:
                if s['state'] == 'idle' or not s['sessionId']:
                    continue
                sid = s['sessionId']
                stats = self.browser_stats.get(sid)
                last = None
                if isinstance(stats, dict) and stats.get('recordedAt') is not None:
                    last = float(stats['recordedAt'])
                elif s.get('lastActivity') is not None:
                    last = float(s['lastActivity'])
                elif s.get('attachedAt') is not None:
                    last = float(s['attachedAt'])
                if last is None:
                    continue
                age = now - last
                if age >= self.slot_stale_sec:
                    self._clear_slot(s, f'stale-{int(age)}s')
                    self.log.info('[SESSION STALE DETACH] ws=%s label=%s ageSec=%s threshold=%s',
                                  s['wsPort'], s.get('label'), int(age), self.slot_stale_sec)

    def watchdog(self):
        while not self.wake.wait(1.0):
            if self.closing:
                return
            try:
                self._reap_stale_slots()
            except Exception as e:
                self.log.error('[SESSION STALE REAP FAILED] %s', e)
            if not self._worker_alive() and not self._restarting:
                try:
                    self.ensure_worker()
                except Exception as e:
                    self.log.error('[CENTRAL WORKER RESTART FAILED] %s', e)

    def pool(self):
        usable = [x for x in self.slots if x['id'] < self.max_sessions and x.get('nativeAlive', True)]
        active = sum(x['state'] != 'idle' or x['nativeStreaming'] for x in usable)
        return {'active': active, 'capacity': len(usable)}

    def public_state(self):
        self.ensure_worker()
        with self.lock:
            p = self.pool()
            # 前端仅在 state === 'idle' 时启用 Connect
            state = 'idle' if p['capacity'] > 0 and p['active'] < p['capacity'] and self._worker_alive() else 'full'
            if not self._worker_alive() or p['capacity'] == 0:
                state = 'full'
            return {'state': state, 'centralized': True, 'pool': p, 'workerAlive': self._worker_alive(),
                    'workerGeneration': self.generation, 'tileset': str(self.tileset) if self.tileset else None,
                    'slots': [{'id': s['id'], 'wsPort': s['wsPort'], 'state': s['state']}
                              for s in self.slots]}

    def attach(self, profile=None, ws_port=None, initial_scene=None):
        if profile is None:
            profile = self.stream_profile
        if initial_scene is not None:
            if not isinstance(initial_scene, str):
                raise ValueError("initialScene must be a registered scene id")
            if self.scene_sharing == "independent":
                self.catalog.get("scenes", initial_scene)
            elif not isinstance(initial_scene, str) or initial_scene not in self.examples:
                raise ValueError('未知初始场景')
        if initial_scene is not None and ws_port not in (None, self.port_a, self.port_b):
            raise ValueError('未知会话端口')
        self.ensure_worker()
        independent = self.scene_sharing == 'independent'
        if initial_scene is not None and not independent:
            self.run_example(initial_scene)
        with self.lock:
            if self.closing:
                raise RuntimeError('Service stopping')
            if self._restarting or not self._worker_alive():
                raise RuntimeError('GPU worker not ready')
            if not independent and initial_scene is not None and initial_scene != self.example_id:
                raise RuntimeError('初始场景已切换，请重试')
            example_id = (initial_scene or self.example_id) if independent else self.example_id
            example = self.catalog.get("scenes", example_id) if independent else self.examples.get(example_id, {})
            for s in self.slots:
                if (s['id'] < self.max_sessions and s['state'] == 'idle' and s['nativeAlive'] and not s['nativeStreaming']
                        and (ws_port is None or ws_port == s['wsPort'])):
                    sid = uuid.uuid4().hex
                    now = time.time()
                    if independent:
                        resources = SessionResources(self.catalog, self.work / 'runtime-sessions' / sid, self.asset_origins)
                        link = Path(str(s['ctrl']) + '.runtime-catalog')
                        temporary = link.with_suffix('.runtime-catalog.tmp')
                        try:
                            temporary.write_text(json.dumps({'path': str(resources.path)}), encoding='utf-8')
                            os.replace(temporary, link)
                        except OSError:
                            resources.close()
                            raise
                        s['resources'] = resources
                    s['sessionId'] = sid
                    s['state'] = 'attached'
                    s['sceneJob'] = None
                    s['attachedAt'] = now
                    s['lastActivity'] = now
                    self.log.info('[SESSION ATTACH] session=%s ws=%s profile=%s', sid, s['wsPort'], profile)
                    break
            else:
                raise RuntimeError('No free session slots')

        ice = None
        if self.turn.enabled:
            try:
                ice = self.turn.issue(sid)
            except (KeyError, OSError, TypeError, ValueError):
                self.log.warning('[TURN] Credentials unavailable; continuing with direct ICE')

        with self.lock:
            if self.closing or self._restarting or not self._worker_alive() or s['sessionId'] != sid:
                if s['sessionId'] == sid:
                    self._clear_slot(s, 'worker-changed-during-attach')
                raise RuntimeError('GPU worker not ready')
            result = {
                'sessionId': sid,
                'token': s['token'],
                'wsPort': s['wsPort'],
                'workerPid': self.child.pid if self.child else None,
                'device': self.gpu,
                'udpRange': s['udp'],
                'state': 'streaming',
                'generation': self.generation,
                'pool': self.pool(),
                'codec': self.codec,
                'sceneMode': example.get('mode', 'globe') if independent else self.scene_mode,
                'sceneSharing': self.scene_sharing,
                'sceneId': example_id,
                'exampleCamera': example.get('camera'),
                'exampleClock': example.get('clock'),
                'centralized': True,
            }
            if ice is not None:
                target = Path(str(s['ctrl']) + '.ice-config')
                temporary = target.with_suffix('.ice-config.tmp')
                try:
                    ice['workerPid'] = self.child.pid
                    temporary.write_text(json.dumps(ice), encoding='utf-8')
                    temporary.replace(target)
                    result['iceServers'] = ice['iceServers']
                except OSError:
                    self.log.warning('[TURN] Could not install session credentials; continuing with direct ICE')
            return result

    def runtime_resource(self, body, remove=False):
        with self.lock:
            owner = self._owner(body.get("sessionId"), body.get("token"))
            if owner is None:
                raise PermissionError("Session credentials are invalid or expired")
            if self.scene_sharing != "independent":
                raise ValueError("Direct resource loading requires an independent scene")
            resources = owner.get("resources")
            if resources is None:
                raise RuntimeError("Session resources are unavailable")
        if remove:
            resources.remove(body.get("id"))
            return {"deleted": body.get("id")}
        return {"resource": resources.create(body.get("kind"), body.get("options", {}))}

    def _cleanup_session_imports(self, session_id):
        doomed = [key for key, item in self.vector_imports.items() if item.get("sessionId") == session_id]
        for key in doomed:
            try:
                self.delete_vector_import(key, session_id=session_id, token=None, force=True)
            except Exception as error:
                self.log.warning("[VECTOR IMPORT] cleanup failed id=%s err=%s", key, error)

    def vector_import_presets(self):
        return {"presets": vector_import.presets(self.env)}

    def vector_import_formats(self):
        return {"formats": vector_import.formats(self.env)}

    def create_vector_import(self, raw_body, content_type, session_id, token):
        with self.lock:
            owner = self._owner(session_id, token)
            if owner is None:
                raise PermissionError("Session credentials are invalid or expired")
        converted = vector_import.convert_multipart(raw_body, content_type, self.env)
        geojson = converted.get("geojson")
        if not isinstance(geojson, str) or not geojson.strip():
            raise RuntimeError("sidecar 未返回 GeoJSON")
        import_id, rel_path, _ = vector_import.write_import_geojson(
            self.content_root, geojson, converted.get("fileName") or "layer.geojson")
        dataset_id = "vi-ds-" + import_id
        scene_id = "vi-" + import_id
        camera = vector_import.camera_from_bounds(converted.get("bounds"))
        sidecar_layer_id = converted.get("layerId")
        try:
            if "cesium-ion-imagery" not in {item["id"] for item in self.catalog.list("datasets")}:
                self.catalog.put("datasets", {"id": "cesium-ion-imagery", "kind": "imagery", "assetId": 2})
            self.catalog.put("datasets", {
                "id": dataset_id, "kind": "vector", "path": rel_path,
                "name": converted.get("fileName") or "imported-vector",
            })
            scene = {
                "id": scene_id, "mode": "globe",
                "name": converted.get("fileName") or "导入矢量",
                "layers": [
                    {"id": "basemap", "datasetId": "cesium-ion-imagery"},
                    {"id": "vector", "datasetId": dataset_id},
                ],
            }
            if camera:
                scene["camera"] = camera
            self.catalog.put("scenes", scene)
        except Exception:
            vector_import.remove_import_files(self.content_root, import_id)
            if sidecar_layer_id:
                vector_import.delete_layer(sidecar_layer_id, self.env)
            raise
        record = {
            "importId": import_id,
            "sceneId": scene_id,
            "datasetId": dataset_id,
            "sidecarLayerId": sidecar_layer_id,
            "sessionId": session_id,
            "fileName": converted.get("fileName"),
            "crs": converted.get("crs"),
            "featureCount": converted.get("featureCount"),
            "bounds": converted.get("bounds"),
            "camera": camera,
            "path": rel_path,
            "datasetRevision": self.catalog.get("datasets", dataset_id)["revision"],
            "sceneRevision": self.catalog.get("scenes", scene_id)["revision"],
        }
        with self.lock:
            self.vector_imports[import_id] = record
        return {
            "importId": import_id,
            "sceneId": scene_id,
            "featureCount": record["featureCount"],
            "crs": record["crs"],
            "bounds": record["bounds"],
            "camera": camera,
            "fileName": record["fileName"],
        }

    def export_vector_import(self, import_id, driver=None, ext=None, session_id=None, token=None):
        with self.lock:
            record = self.vector_imports.get(import_id)
            if record is None:
                raise CatalogNotFound("Unknown vector import")
            if session_id is not None and token is not None:
                owner = self._owner(session_id, token)
                if owner is None or record.get("sessionId") != session_id:
                    raise PermissionError("Session credentials are invalid or expired")
            layer_id = record.get("sidecarLayerId")
        if not layer_id:
            raise RuntimeError("该导入没有可导出的 sidecar 图层")
        return vector_import.export_layer(layer_id, driver=driver, ext=ext, env=self.env)

    def delete_vector_import(self, import_id, session_id=None, token=None, force=False):
        with self.lock:
            record = self.vector_imports.get(import_id)
            if record is None:
                if force:
                    return {"deleted": import_id}
                raise CatalogNotFound("Unknown vector import")
            if not force:
                owner = self._owner(session_id, token)
                if owner is None or record.get("sessionId") != session_id:
                    raise PermissionError("Session credentials are invalid or expired")
            self.vector_imports.pop(import_id, None)
        try:
            scene = self.catalog.get("scenes", record["sceneId"])
            self.catalog.delete("scenes", record["sceneId"], scene["revision"])
        except (CatalogNotFound, CatalogConflict, ValueError):
            pass
        try:
            dataset = self.catalog.get("datasets", record["datasetId"])
            self.catalog.delete("datasets", record["datasetId"], dataset["revision"])
        except (CatalogNotFound, CatalogConflict, ValueError):
            pass
        vector_import.remove_import_files(self.content_root, import_id)
        if record.get("sidecarLayerId"):
            vector_import.delete_layer(record["sidecarLayerId"], self.env)
        return {"deleted": import_id}

    def _owner(self, sid, token):
        if not isinstance(sid, str) or not sid or not isinstance(token, str):
            return None
        for s in self.slots:
            if s['sessionId'] == sid and s['token'] == token:
                return s
        return None

    def example_state(self):
        with self.lock:
            return {'examples': list(self.examples.values()), 'activeId': self.example_id,
                    'sceneMode': self.scene_mode, 'loading': self._restarting,
                    'generation': self.generation}

    def _example_runtime(self, entry, *, tileset=None, preserve_imagery=False):
        paths = {}
        uses_runtime_tileset = any(layer['kind'] == 'tileset' and layer.get('runtime') is True
                                   for layer in entry.get('layers', []))
        for field in ('asset', 'tileset', 'vector'):
            if field not in entry:
                continue
            if field == 'tileset' and (uses_runtime_tileset or tileset is not None):
                continue
            if field == 'tileset' and is_remote_tileset(entry[field]):
                paths[field] = entry[field]
                continue
            path = (self.content_root / entry[field]).resolve()
            if self.content_root not in path.parents or not path.is_file():
                raise FileNotFoundError(f'Example asset missing: {entry[field]}')
            paths[field] = path
        env = {'GEOCLOUD_CESIUM_ION_ASSET': str(entry.get('terrainAssetId', 0))}
        if entry['id'] == 'globe' and not preserve_imagery:
            env.update(GEOCLOUD_CESIUM_IMAGERY='', GEOCLOUD_IMAGERY_TEMPLATE='')
        if 'vector' in paths:
            env.update(GEOCLOUD_VECTOR='1', GEOCLOUD_VECTOR_PATH=str(paths['vector']))
            vector = next((layer for layer in entry.get('layers', []) if layer['kind'] == 'vector'), None)
            if vector:
                env.update(GEOCLOUD_VECTOR_LAYER_ID=vector['id'], GEOCLOUD_VECTOR_DATASET_ID=vector['datasetId'])
        return entry['id'], entry['mode'], tileset or paths.get('tileset'), env

    def run_example(self, example_id, sid=None, token=None):
        if self.scene_sharing == 'independent':
            raise RuntimeError('独立场景请通过已连接的 Viewer 切换')
        if not isinstance(example_id, str) or example_id not in self.examples:
            raise ValueError('未知示例')
        candidate = self._example_runtime(self.examples[example_id])
        with self.lock:
            if self.closing or self._restarting:
                raise RuntimeError('渲染服务正在切换，请稍后重试')
            owner = self._owner(sid, token)
            if (sid is not None or token is not None) and owner is None:
                raise PermissionError('会话已失效，请重新连接')
            if (owner is not None and self.scene_mode == 'globe' and self._worker_alive() and
                    any(layer['kind'] == 'tileset' and layer.get('runtime') is True
                        for layer in self.examples[example_id].get('layers', []))):
                return {**self.example_state(), 'activeId': example_id, 'changed': False, 'sessionOnly': True}
            if example_id == self.example_id and self._worker_alive():
                return {**self.example_state(), 'changed': False}
            if any(slot is not owner and (slot['state'] != 'idle' or slot['nativeStreaming'])
                   for slot in self.slots):
                raise RuntimeError('有其他会话正在使用当前场景，请在其他会话断开后切换')
            previous = self.example_id, self.scene_mode, self.tileset, self.example_env
            self._restarting = True
        try:
            self._stop_worker()
            with self.lock:
                self._reset_slots('example-switch')
                self.example_id, self.scene_mode, self.tileset, self.example_env = candidate
            self.start_worker()
        except OSError as error:
            self.log.exception('Could not load example %s', example_id)
            self._stop_worker()
            with self.lock:
                self.example_id, self.scene_mode, self.tileset, self.example_env = previous
            try:
                if not self.closing:
                    self.start_worker()
            except OSError:
                self.log.exception('Could not restore the previous scene')
                raise OSError('示例加载失败，渲染服务正在恢复') from error
            raise OSError('示例加载失败，已恢复原场景') from error
        finally:
            with self.lock:
                self._restarting = False
        return {**self.example_state(), 'changed': True}

    def status(self, body):
        self.ensure_worker()
        with self.lock:
            sid, token = body.get('sessionId'), body.get('token')
            s = self._owner(sid, token)
            if not s:
                return {'state': 'idle', 'sessionId': None, 'pool': self.pool()}
            s['lastActivity'] = time.time()
            # 前端仅在 state === 'streaming' 时启用画质控件
            return {'state': 'streaming', 'sessionId': sid, 'token': s['token'], 'wsPort': s['wsPort'],
                    'generation': self.generation, 'workerPid': self.child.pid if self.child else None,
                    'pool': self.pool(), 'sceneJob': s.get('sceneJob'), 'qualityState': s.get('qualityState'),
                    'browserStats': self.browser_stats.get(sid)}

    def stop_session(self, sid, token):
        with self.lock:
            s = self._owner(sid, token)
            if not s:
                return {'state': 'idle', 'pool': self.pool()}
            self._clear_slot(s, 'api-stop')
            self.log.info('[SESSION DETACH] ws=%s slot freed', s['wsPort'])
            return {'state': 'idle', 'pool': self.pool()}

    def record_browser_stats(self, body):
        with self.lock:
            sid, token = body.get('sessionId'), body.get('token')
            s = self._owner(sid, token)
            if not s:
                raise RuntimeError('Session unavailable')
            stats = body.get('stats')
            if not isinstance(stats, dict):
                raise ValueError('Invalid browser stats payload')
            stats = dict(stats)
            now = time.time()
            stats['sessionId'] = sid
            stats['wsPort'] = s['wsPort']
            stats['recordedAt'] = now
            s['lastActivity'] = now
            self.browser_stats[sid] = stats
            self.log.info('[BROWSER STATS] %s', json.dumps(stats, ensure_ascii=False, allow_nan=False))
            return {'ok': True}

    def submit_scene(self, body):
        self.ensure_worker()
        with self.lock:
            s = self._owner(body.get('sessionId'), body.get('token'))
            if not s:
                raise RuntimeError('Session unavailable')
            if not self._worker_alive():
                raise RuntimeError('GPU worker not ready')
            if s.get('sceneJob') and s['sceneJob'].get('state') in ('queued', 'reading', 'compiling'):
                raise RuntimeError('Scene operation already running')
            op = body.get('operation')
            job = {'jobId': uuid.uuid4().hex, 'operation': op, 'generation': 0}
            if op == 'quality-set':
                q = body.get('quality')
                # 共享设备 P0：同分辨率 720p30 码率阶梯（原生层拒绝改分辨率）。
                allowed = {'medium-max', 'medium-high', 'medium', 'medium-low', 'balanced'}
                if not isinstance(q, str) or q not in allowed:
                    raise ValueError('P0: use medium-max|medium-high|medium|medium-low (same 720p; no 540p rebuild)')
                job['quality'] = q
            elif op == 'quality-bitrate':
                k = body.get('kbps')
                if type(k) is not int or not 500 <= k <= 5000:
                    raise ValueError('Bitrate must be 500..5000 kbps')
                job['kbps'] = k
            elif op == 'quality-auto':
                v = body.get('enabled')
                if type(v) is not bool:
                    raise ValueError('Invalid automatic mode')
                job['enabled'] = v
            elif op in ('camera-get', 'camera-reset'):
                pass
            else:
                raise ValueError('Unsupported operation for centralized P0')
            req = Path(str(s['ctrl']) + '.scene-request')
            res = Path(str(s['ctrl']) + '.scene-result')
            try:
                res.unlink(missing_ok=True)
            except OSError:
                pass
            tmp = Path(str(req) + '.tmp')
            tmp.write_text(json.dumps(job, ensure_ascii=True, allow_nan=False), encoding='ascii')
            os.replace(tmp, req)
            s['sceneJob'] = {'jobId': job['jobId'], 'operation': op, 'state': 'queued', 'started': time.monotonic()}
            self.log.info('[SCENE JOB QUEUED] session=%s op=%s job=%s', s['sessionId'], op, job['jobId'])
        # 短暂等待原生结果，以便 UI 尽量在一轮往返内拿到 qualityState。
        deadline = time.time() + 8
        while time.time() < deadline:
            res = Path(str(s['ctrl']) + '.scene-result')
            if res.is_file():
                try:
                    data = json.loads(res.read_text(encoding='utf-8'))
                except Exception:
                    time.sleep(0.05)
                    continue
                with self.lock:
                    s['sceneJob'] = data
                    if isinstance(data.get('qualityState'), dict):
                        s['qualityState'] = data['qualityState']
                try:
                    res.unlink(missing_ok=True)
                except OSError:
                    pass
                return data
            time.sleep(0.05)
        return {'jobId': job['jobId'], 'state': 'queued', 'operation': op}

    def _stop_worker(self):
        child = self.child
        if child and child.poll() is None:
            try:
                (self.work / 'worker.stop').touch()
                child.wait(timeout=10)
            except (OSError, subprocess.TimeoutExpired):
                child.kill()
                child.wait(timeout=5)
        with self.lock:
            if self.child is child:
                self.child = None

    def close(self):
        with self.lock:
            self.closing = True
            self._reset_slots("service-stopping")
        self.wake.set()
        self._stop_worker()

def make_handler(worker, web_root, client_root):
    resolved_web = Path(web_root).resolve() if web_root is not None else None
    resolved_client = Path(client_root).resolve() if client_root is not None else None
    class H(SimpleHTTPRequestHandler):
        def __init__(self, *a, **k):
            super().__init__(*a, directory=str(resolved_web or resolved_client or worker.content_root), **k)
        def end_headers(self):
            self.send_header('Cache-Control', 'no-store')
            origin = self.headers.get('Origin')
            if origin in worker.allowed_origins:
                self.send_header('Access-Control-Allow-Origin', origin)
                self.send_header('Access-Control-Expose-Headers', 'X-GeoCloud-Signaling')
                self.send_header('Vary', 'Origin')
            super().end_headers()
        def _serve_under(self, root: Path, url_path: str):
            rel = unquote(url_path.split('?', 1)[0]).lstrip('/')
            base = root.resolve()
            target = (base / rel).resolve()
            try:
                target.relative_to(base)
            except ValueError:
                return self.send_error(403)
            if not target.is_file():
                return self.send_error(404)
            ctype = 'text/javascript' if target.suffix in ('.js', '.mjs') else (mimetypes.guess_type(target.name)[0] or 'application/octet-stream')
            data = target.read_bytes()
            self.send_response(200)
            self.send_header('Content-Type', ctype)
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        def _json(self, code, obj):
            body = json.dumps(obj).encode()
            self.send_response(code)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def _bytes(self, code, data, content_type, filename=None):
            self.send_response(code)
            self.send_header('Content-Type', content_type)
            self.send_header('Content-Length', str(len(data)))
            if filename:
                self.send_header('Content-Disposition', f'attachment; filename="{filename}"')
            self.end_headers()
            self.wfile.write(data)

        def do_OPTIONS(self):
            if self.headers.get('Origin') not in worker.allowed_origins:
                return self._json(403, {'error': 'Origin is not allowed'})
            self.send_response(204)
            self.send_header('Access-Control-Allow-Methods', 'GET, POST, PUT, DELETE, OPTIONS')
            self.send_header('Access-Control-Allow-Headers', 'Content-Type')
            self.end_headers()

        def do_HEAD(self):
            if resolved_web is None and (resolved_client is None or not urlparse(self.path).path.startswith('/web/')):
                return self.send_error(404)
            return super().do_HEAD()

        def do_GET(self):
            parsed = urlparse(self.path)
            path = parsed.path
            if path.startswith('/web/') and resolved_client is not None and resolved_client.is_dir():
                return self._serve_under(resolved_client, path[len('/web/'):])
            if path.startswith('/api/vector-import/') and path.endswith('/export'):
                import_id = path[len('/api/vector-import/'):-len('/export')].strip('/')
                from urllib.parse import parse_qs
                query = parse_qs(parsed.query)
                try:
                    data, ctype, filename = worker.export_vector_import(
                        import_id,
                        driver=(query.get('driver') or [None])[0],
                        ext=(query.get('ext') or [None])[0],
                        session_id=(query.get('sessionId') or [None])[0],
                        token=(query.get('token') or [None])[0],
                    )
                    return self._bytes(200, data, ctype, filename)
                except CatalogNotFound as error:
                    return self._json(404, {'error': str(error)})
                except PermissionError as error:
                    return self._json(403, {'error': str(error)})
                except ValueError as error:
                    return self._json(400, {'error': str(error)})
                except RuntimeError as error:
                    message = str(error)
                    code = 503 if 'sidecar' in message.lower() else 400
                    return self._json(code, {'error': message})
            try:
                hit = api.route_get(path, worker)
                if hit is not None:
                    return self._json(*hit)
            except CatalogNotFound as error:
                return self._json(404, {'error': str(error)})
            except ValueError as error:
                return self._json(400, {'error': str(error)})
            except RuntimeError as error:
                return self._json(503, {'error': str(error)})
            if resolved_web is None:
                if path == '/':
                    payload = {'service': 'GeoCloud', 'webRoot': None, 'openapi': '/api/openapi.json'}
                    if resolved_client is not None:
                        if (resolved_client / 'dist/geocloud.bundle.js').is_file():
                            payload['sdk'] = '/web/dist/geocloud.bundle.js'
                        elif (resolved_client / 'dist/index.js').is_file():
                            payload['sdk'] = '/web/dist/index.js'
                    return self._json(200, payload)
                return self._json(404, {'error': 'Not found'})
            return super().do_GET()

        def do_POST(self):
            path = urlparse(self.path).path
            content_type = self.headers.get('Content-Type', '')
            try:
                n = int(self.headers.get('Content-Length', '0'))
            except ValueError:
                return self._json(400, {'error': 'Invalid Content-Length'})
            if path == '/api/vector-import' and self.command == 'POST':
                if not 0 < n <= 100 * 1024 * 1024:
                    return self._json(413, {'error': 'Upload exceeds 100 MiB'})
                if 'multipart/form-data' not in content_type.lower():
                    return self._json(400, {'error': 'Expected multipart/form-data'})
                raw = self.rfile.read(n)
                from urllib.parse import parse_qs
                # Credentials travel as query string so the multipart body stays file-oriented.
                query = parse_qs(urlparse(self.path).query)
                session_id = (query.get('sessionId') or [None])[0]
                token = (query.get('token') or [None])[0]
                try:
                    result = worker.create_vector_import(raw, content_type, session_id, token)
                    return self._json(201, result)
                except CatalogNotFound as e:
                    return self._json(404, {'error': str(e)})
                except CatalogConflict as e:
                    return self._json(409, {'error': str(e)})
                except PermissionError as e:
                    return self._json(403, {'error': str(e)})
                except ValueError as e:
                    return self._json(400, {'error': str(e)})
                except RuntimeError as e:
                    return self._json(503, {'error': str(e)})
                except OSError as e:
                    return self._json(503, {'error': str(e)})
            if not 0 <= n <= 1024 * 1024:
                return self._json(413, {'error': 'JSON body exceeds 1 MiB'})
            raw = self.rfile.read(n) if n else b'{}'
            try:
                body = json.loads(raw.decode() or '{}')
            except Exception:
                return self._json(400, {'error': 'Invalid JSON'})
            if not isinstance(body, dict):
                return self._json(400, {'error': 'Expected a JSON object'})
            try:
                if path.startswith('/api/vector-import/') and self.command == 'DELETE':
                    import_id = path[len('/api/vector-import/'):].strip('/')
                    return self._json(200, worker.delete_vector_import(
                        import_id, session_id=body.get('sessionId'), token=body.get('token')))
                hit = api.route_post(path, body, worker, method=self.command)
                if hit is not None:
                    return self._json(*hit)
                return self._json(404, {'error': 'Not found'})
            except CatalogNotFound as e:
                return self._json(404, {'error': str(e)})
            except CatalogConflict as e:
                return self._json(409, {'error': str(e)})
            except ValueError as e:
                return self._json(400, {'error': str(e)})
            except PermissionError as e:
                return self._json(403, {'error': str(e)})
            except RuntimeError as e:
                return self._json(409, {'error': str(e)})
            except OSError as e:
                return self._json(503, {'error': str(e)})
        def do_PUT(self):
            self.do_POST()

        def do_DELETE(self):
            self.do_POST()

        def log_message(self, fmt, *args):
            if self.path not in ('/api/session/status', '/api/status'):
                logging.getLogger('geocloud').info('%s', fmt % args)
    return H

def startup_summary_lines(*, host, http_port, ws_port, ws_b, udp_base, worker, web_root):
    """Build concise, human-readable deployment status lines printed once the server is ready."""
    mode = '示例工作台' if worker.examples and web_root else (
        f'业务站点 ({web_root})' if web_root else '纯后端渲染 API 服务'
    )
    origins = ', '.join(sorted(worker.allowed_origins)) or '仅同源'
    assets = ', '.join(worker.asset_origins) or '仅本地 ContentRoot'
    ion = '已配置' if worker.env.get('GEOCLOUD_CESIUM_ION_TOKEN') else '未配置（白色地表）'
    turn = '已配置' if worker.turn.enabled else '未配置（仅直连 ICE）'
    return [
        f'[部署摘要] 模式: {mode} | 地址: http://{host}:{http_port}/ | 数据目录: {worker.content_root}',
        f'[部署摘要] 需放行端口: TCP {http_port}, {ws_port}, {ws_b} | UDP {udp_base}-{udp_base + 199} | 规格上限: {worker.stream_profile} ({worker.codec})',
        f'[部署摘要] 跨域 AllowedOrigin: {origins} | 远程资产 AllowedAssetOrigin: {assets}',
        f'[部署摘要] Cesium ion: {ion} | TURN 中继: {turn}',
    ]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--exe', required=True, type=Path)
    p.add_argument('--web-root', type=Path)
    p.add_argument('--client-root', type=Path)
    p.add_argument('--content-root', type=Path, default=Path(__file__).resolve().parents[1])
    p.add_argument('--work-dir', required=True, type=Path)
    p.add_argument('--http-port', type=int, default=8080)
    p.add_argument('--ws-port', type=int, default=18081)
    p.add_argument('--ws-port-b', type=int)
    p.add_argument('--udp-base', type=int, default=41000)
    p.add_argument('--bind-address', type=ipaddress.IPv4Address, default='127.0.0.1')
    p.add_argument('--scene-mode', choices=('globe',), default='globe')
    p.add_argument('--scene-sharing', choices=('shared', 'independent'))
    example = p.add_mutually_exclusive_group()
    example.add_argument('--example-id')
    example.add_argument('--example', help='Resolve a bundled example for startup')
    p.add_argument('--desktop-preview', action='store_true')
    p.add_argument('--catalog-file', type=Path)
    p.add_argument('--max-sessions', type=int, choices=(1, 2), default=2)
    p.add_argument('--allowed-origin', action='append', default=[])
    p.add_argument('--asset-origin', action='append', default=[])
    p.add_argument('--codec', choices=('auto', 'h264', 'h265'), default='auto')
    p.add_argument('--gpu', type=int, default=0)
    p.add_argument('--warm-seconds', type=int, default=300)
    p.add_argument('--tileset', help='3D Tiles entry file or HTTPS URL')
    p.add_argument('--live-tiles', action='store_true', help='启用 GEOCLOUD_LIVE_TILES=1')
    p.add_argument('--auto-travel', action='store_true', help='启用 GEOCLOUD_AUTO_TRAVEL 平移压测')
    p.add_argument('--demand-merge', action='store_true', help='启用 GEOCLOUD_DEMAND_MERGE 优先共享加载')
    p.add_argument('--predict-preload', action='store_true', help='启用 GEOCLOUD_PREDICT_PRELOAD ghost-view 预加载')
    a = p.parse_args()
    ws_b = a.ws_port + 1 if a.ws_port_b is None else a.ws_port_b
    ports = (a.http_port, a.ws_port, ws_b)
    if len(set(ports)) != 3 or any(not 1 <= port <= 65535 for port in ports):
        p.error('HTTP and both WebSocket ports must be distinct and between 1 and 65535.')
    if not 1024 <= a.udp_base <= 65336 or a.gpu < 0 or a.warm_seconds < 0:
        p.error('Invalid UDP base, GPU index or warm timeout.')
    for origin in a.allowed_origin:
        parsed = urlparse(origin)
        if parsed.scheme not in ('http', 'https') or not parsed.netloc or parsed.path or parsed.query or parsed.fragment:
            p.error('Allowed origin must be an HTTP(S) origin without a path')
    content_root = a.content_root.resolve()
    candidate_client = (a.client_root or content_root / 'web').resolve()
    client_root = candidate_client if (candidate_client / 'dist/index.js').is_file() else None
    required = [a.exe]
    if a.web_root is not None:
        required.append(a.web_root / 'index.html')
    for item in required:
        if not item.is_file():
            p.error(f'Required file not found: {item}')
    if a.tileset and not is_remote_tileset(a.tileset):
        a.tileset = Path(a.tileset).resolve()
        if not a.tileset.is_file():
            p.error(f'3D Tiles entry not found: {a.tileset}')
    work = a.work_dir.resolve(); work.mkdir(parents=True, exist_ok=True)
    logger = logging.getLogger('geocloud'); logger.setLevel(logging.INFO)
    logger.handlers.clear()
    for hd in (logging.StreamHandler(), RotatingFileHandler(work/'geocloud_service.log', maxBytes=2*1024*1024, backupCount=3, encoding='utf-8')):
        hd.setFormatter(logging.Formatter('%(asctime)s %(message)s')); logger.addHandler(hd)
    env = os.environ.copy()
    if a.live_tiles: env['GEOCLOUD_LIVE_TILES'] = '1'
    if a.auto_travel: env['GEOCLOUD_AUTO_TRAVEL'] = '1'
    if a.demand_merge: env['GEOCLOUD_DEMAND_MERGE'] = '1'
    if a.predict_preload: env['GEOCLOUD_PREDICT_PRELOAD'] = '1'
    scene_sharing = a.scene_sharing or ('shared' if a.tileset else 'independent')
    host = str(a.bind_address)
    try:
        worker = CentralWorker(a.exe, work, env, a.ws_port, ws_b, logger, a.warm_seconds, a.tileset,
                               content_root=content_root, scene_mode=a.scene_mode, bind_address=host,
                               udp_base=a.udp_base, gpu=a.gpu, codec=a.codec, example_id=a.example_id,
                               scene_sharing=scene_sharing, catalog_file=a.catalog_file, max_sessions=a.max_sessions,
                               allowed_origins=a.allowed_origin, asset_origins=a.asset_origin,
                               startup_example=a.example, desktop_preview=a.desktop_preview)
    except (ValueError, CatalogNotFound, FileNotFoundError) as error:
        p.error(str(error))
    class GeoCloudHTTPServer(ThreadingHTTPServer):
        request_queue_size = 128

    server = GeoCloudHTTPServer((host, a.http_port), make_handler(worker, a.web_root.resolve() if a.web_root else None, client_root))
    try:
        worker.start_worker()
        threading.Thread(target=worker.watchdog, daemon=True).start()
        logger.info('[SERVICE READY] http://%s:%s/ centralized dual-session', host, a.http_port)
        for line in startup_summary_lines(host=host, http_port=a.http_port, ws_port=a.ws_port,
                                          ws_b=ws_b, udp_base=a.udp_base, worker=worker, web_root=a.web_root):
            logger.info('%s', line)
        server.serve_forever(poll_interval=0.2)
    except KeyboardInterrupt:
        logger.info('Shutdown requested')
    finally:
        server.server_close(); worker.close(); logger.info('[SERVICE EXIT]')

if __name__ == '__main__':
    main()
