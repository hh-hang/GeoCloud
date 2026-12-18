import { GeoCloudError } from "./errors.js";

export type ClientOptions = { httpBase?: string };
export type DatasetKind = "tileset" | "terrain" | "imagery" | "vector";
export type Dataset = {
  id: string;
  kind: DatasetKind;
  name?: string;
  path?: string;
  url?: string;
  assetId?: number;
  credit?: string;
  revision?: number;
};
export type SceneDefinition = {
  id: string;
  name?: string;
  mode: "empty" | "globe";
  camera?: { lon: number; lat: number; rangeM: number; heightM?: number; headingDeg?: number; pitchDeg?: number };
  clock?: string;
  layers: { id: string; datasetId: string; runtime?: boolean }[];
  revision?: number;
};
export type RegisteredDataset = Dataset & { revision: number };
export type RegisteredScene = SceneDefinition & { revision: number };

/** 在创建渲染 Viewer 前管理可复用数据集与已保存场景的 REST 客户端。 */
export class GeoCloudClient {
  constructor(private readonly options: ClientOptions = {}) {}

  readonly datasets = {
    list: async (): Promise<RegisteredDataset[]> =>
      (await this.request<{ datasets: RegisteredDataset[] }>("/api/datasets")).datasets,
    get: async (id: string): Promise<RegisteredDataset> =>
      (await this.request<{ dataset: RegisteredDataset }>("/api/datasets/" + encodeURIComponent(id))).dataset,
    register: async (dataset: Dataset): Promise<RegisteredDataset> =>
      (await this.request<{ dataset: RegisteredDataset }>("/api/datasets", {
        method: "POST", body: JSON.stringify(dataset),
      })).dataset,
    save: async (dataset: RegisteredDataset): Promise<RegisteredDataset> =>
      (await this.request<{ dataset: RegisteredDataset }>("/api/datasets/" + encodeURIComponent(dataset.id), {
        method: "PUT", body: JSON.stringify(dataset),
      })).dataset,
    remove: async (id: string, revision: number): Promise<void> => {
      await this.request("/api/datasets/" + encodeURIComponent(id), {
        method: "DELETE", body: JSON.stringify({ revision }),
      });
    },
  };

  readonly scenes = {
    list: async (): Promise<RegisteredScene[]> =>
      (await this.request<{ scenes: RegisteredScene[] }>("/api/scenes")).scenes,
    get: async (id: string): Promise<RegisteredScene> =>
      (await this.request<{ scene: RegisteredScene }>("/api/scenes/" + encodeURIComponent(id))).scene,
    create: async (scene: SceneDefinition): Promise<RegisteredScene> =>
      (await this.request<{ scene: RegisteredScene }>("/api/scenes", {
        method: "POST", body: JSON.stringify(scene),
      })).scene,
    save: async (scene: RegisteredScene): Promise<RegisteredScene> =>
      (await this.request<{ scene: RegisteredScene }>("/api/scenes/" + encodeURIComponent(scene.id), {
        method: "PUT", body: JSON.stringify(scene),
      })).scene,
    remove: async (id: string, revision: number): Promise<void> => {
      await this.request("/api/scenes/" + encodeURIComponent(id), {
        method: "DELETE", body: JSON.stringify({ revision }),
      });
    },
  };

  /** @internal */
  url(path: string): URL {
    const page = globalThis.location?.href;
    const base = this.options.httpBase ? new URL(this.options.httpBase, page) : page;
    return new URL(path, base);
  }

  /** @internal */
  async request<T>(path: string, options: RequestInit = {}): Promise<T> {
    const response = await fetch(this.url(path), {
      cache: "no-store", redirect: "manual", ...options,
      headers: { ...(options.body ? { "Content-Type": "application/json" } : {}), ...options.headers },
    });
    if (response.type === "opaqueredirect" || response.status === 401) {
      throw new GeoCloudError("访问验证已失效，请刷新网页重新验证", "Unauthorized");
    }
    const result = await response.json().catch(() => null);
    if (!response.ok) {
      const message = result?.error === "No free session slots"
        ? "实时渲染会话已满，请稍后再试"
        : result?.error || response.statusText;
      throw Object.assign(new GeoCloudError(message, "HttpError"), { status: response.status });
    }
    if (result === null) throw new GeoCloudError("渲染服务未返回有效数据", "Unavailable");
    return result as T;
  }
}
