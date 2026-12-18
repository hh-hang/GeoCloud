import { GeoCloudError } from "../cloud/errors.js";
import { Cartesian2 } from "../core/Cartesian2.js";

export enum ScreenSpaceEventType {
  LEFT_DOWN = 0,
  LEFT_UP = 1,
  LEFT_CLICK = 2,
  LEFT_DOUBLE_CLICK = 3,
  RIGHT_DOWN = 5,
  RIGHT_UP = 6,
  RIGHT_CLICK = 7,
  MOUSE_MOVE = 15,
  WHEEL = 16,
}

export type ScreenSpacePositionedEvent = { position: Cartesian2 };
export type ScreenSpaceMotionEvent = { startPosition: Cartesian2; endPosition: Cartesian2 };
export type ScreenSpaceAction = (event: ScreenSpacePositionedEvent & Partial<ScreenSpaceMotionEvent>) => void;

/** 画布指针事件管理器（对齐 CesiumJS `ScreenSpaceEventHandler`）。 */
export class ScreenSpaceEventHandler {
  private readonly actions = new Map<ScreenSpaceEventType, ScreenSpaceAction>();
  private readonly listeners: Array<[keyof HTMLElementEventMap, EventListener]> = [];
  private destroyed = false;
  private lastPosition = new Cartesian2(0, 0);
  private downPosition = new Cartesian2(0, 0);

  constructor(private readonly element: HTMLElement | null) {
    if (!element) throw new GeoCloudError("ScreenSpaceEventHandler requires a canvas element", "InvalidArgument");
    this.bind("pointerdown", (ev) => this.onPointerDown(ev as PointerEvent));
    this.bind("pointerup", (ev) => this.onPointerUp(ev as PointerEvent));
    this.bind("dblclick", (ev) => this.onDoubleClick(ev as MouseEvent));
    this.bind("pointermove", (ev) => this.onPointerMove(ev as PointerEvent));
  }

  setInputAction(action: ScreenSpaceAction, type: ScreenSpaceEventType): void {
    if (this.destroyed) throw new GeoCloudError("ScreenSpaceEventHandler has been destroyed", "InvalidState");
    this.actions.set(type, action);
  }

  removeInputAction(type: ScreenSpaceEventType): void {
    this.actions.delete(type);
  }

  getInputAction(type: ScreenSpaceEventType): ScreenSpaceAction | undefined {
    return this.actions.get(type);
  }

  isDestroyed(): boolean {
    return this.destroyed;
  }

  destroy(): void {
    if (this.destroyed || !this.element) return;
    this.destroyed = true;
    for (const [name, fn] of this.listeners) {
      this.element.removeEventListener(name, fn);
    }
    this.listeners.length = 0;
    this.actions.clear();
  }

  private bind(event: keyof HTMLElementEventMap, handler: EventListener): void {
    if (!this.element) return;
    this.element.addEventListener(event, handler);
    this.listeners.push([event, handler]);
  }

  private toCanvasPosition(ev: { clientX: number; clientY: number }): Cartesian2 {
    const rect = this.element!.getBoundingClientRect();
    return new Cartesian2(ev.clientX - rect.left, ev.clientY - rect.top);
  }

  private onPointerDown(ev: PointerEvent): void {
    const pos = this.toCanvasPosition(ev);
    this.downPosition = pos;
    this.lastPosition = pos;
    if (ev.button === 0) this.actions.get(ScreenSpaceEventType.LEFT_DOWN)?.({ position: pos });
    else if (ev.button === 2) this.actions.get(ScreenSpaceEventType.RIGHT_DOWN)?.({ position: pos });
  }

  private onPointerUp(ev: PointerEvent): void {
    const pos = this.toCanvasPosition(ev);
    const moved = Math.hypot(pos.x - this.downPosition.x, pos.y - this.downPosition.y);
    if (ev.button === 0) {
      this.actions.get(ScreenSpaceEventType.LEFT_UP)?.({ position: pos });
      if (moved <= 6) this.actions.get(ScreenSpaceEventType.LEFT_CLICK)?.({ position: pos });
    } else if (ev.button === 2) {
      this.actions.get(ScreenSpaceEventType.RIGHT_UP)?.({ position: pos });
      if (moved <= 6) this.actions.get(ScreenSpaceEventType.RIGHT_CLICK)?.({ position: pos });
    }
    this.lastPosition = pos;
  }

  private onDoubleClick(ev: MouseEvent): void {
    if (ev.button !== 0) return;
    const pos = this.toCanvasPosition(ev);
    this.actions.get(ScreenSpaceEventType.LEFT_DOUBLE_CLICK)?.({ position: pos });
  }

  private onPointerMove(ev: PointerEvent): void {
    const endPosition = this.toCanvasPosition(ev);
    const startPosition = Cartesian2.clone(this.lastPosition);
    this.lastPosition = endPosition;
    this.actions.get(ScreenSpaceEventType.MOUSE_MOVE)?.({
      position: endPosition,
      startPosition,
      endPosition,
    });
  }
}
