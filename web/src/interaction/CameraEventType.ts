/** 相机交互输入事件类型（对齐 CesiumJS `CameraEventType`）。 */
export enum CameraEventType {
  LEFT_DRAG = 0,
  RIGHT_DRAG = 1,
  MIDDLE_DRAG = 2,
  WHEEL = 3,
  PINCH = 4,
}

/** 相机交互修饰键（对齐 CesiumJS `KeyboardEventModifier`）。 */
export enum KeyboardEventModifier {
  SHIFT = 0,
  CTRL = 1,
  ALT = 2,
}

/** 单个相机事件绑定项（可单独传事件类型或附加修饰键）。 */
export type CameraEventBinding =
  | CameraEventType
  | {
      eventType: CameraEventType;
      modifier?: KeyboardEventModifier;
    };

/** 支持传入单个绑定或绑定数组。 */
export type CameraEventBindingInput =
  | CameraEventBinding
  | CameraEventBinding[]
  | undefined;
