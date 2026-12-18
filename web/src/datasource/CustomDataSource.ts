import { GeoCloudError } from "../cloud/errors.js";
import { EntityCollection } from "./EntityCollection.js";

/** 手工实体集合。成员通过 `entities.add` 提交到当前会话，不建立另一套几何对象。 */
export class CustomDataSource {
  readonly name: string;
  readonly entities: EntityCollection;
  private _show = true;
  private destroyed = false;
  private disposal: Promise<void> | null = null;
  private onDispose: (() => Promise<void>) | null = null;

  constructor(name = "CustomDataSource") {
    this.name = name;
    const suffix = Math.random().toString(16).slice(2, 10);
    this.entities = new EntityCollection(`ds-${suffix}`);
  }

  get show(): boolean {
    return this._show;
  }

  set show(value: boolean) {
    void this.setShow(value);
  }

  async setShow(visible: boolean): Promise<void> {
    if (this.destroyed) throw new GeoCloudError("DataSource has been destroyed", "InvalidState");
    await this.entities.setShow(visible);
    this._show = visible;
  }

  isDestroyed(): boolean {
    return this.destroyed;
  }

  /** @internal */
  retire(): void {
    this.destroyed = true;
    this.entities.clearLocal();
  }

  destroy(): Promise<void> {
    if (this.destroyed) return Promise.resolve();
    this.disposal ??= (async () => {
      if (this.onDispose) await this.onDispose();
      this.entities.clearLocal();
      this.destroyed = true;
    })().finally(() => {
      this.disposal = null;
    });
    return this.disposal;
  }

  /** @internal */
  attachDispose(dispose: () => Promise<void>): void {
    this.onDispose = dispose;
  }
}
